#include "PiccoTailnet.h"

#include "PiccoTailnetStorage.h"

#ifdef CROSSPOINT_PICCO_TAILNET

#include <Arduino.h>
#include <HalMemory.h>
#include <Logging.h>
#include <PiccoPublicRoots.h>
#include <SecureHttpClient.h>
#include <TrustedTime.h>
#include <WiFi.h>
#include <freertos/FreeRTOS.h>
#include <http_parser.h>
#include <lwip/dns.h>
#include <lwip/sockets.h>
#include <lwip/tcpip.h>
#include <tailtiny.h>

#include <array>
#include <cerrno>
#include <cstring>
#include <utility>

namespace piccoTailnet {
namespace {

constexpr uint32_t registrationTimeoutMs = 25000;
constexpr uint32_t timeSyncTimeoutMs = 5000;
constexpr uint32_t connectionTimeoutMs = 8000;
constexpr uint32_t writeTimeoutMs = 3000;
std::array<char, 128> enrollmentKey{};
tailtiny_t* session = nullptr;
bool stopPending = false;
bool sleepBudgetActive = false;
uint32_t sleepBudgetStartedAt = 0;

uint32_t remainingSleepBudget() {
  if (!sleepBudgetActive) return UINT32_MAX;
  const uint32_t elapsed = millis() - sleepBudgetStartedAt;
  return elapsed < registrationTimeoutMs ? registrationTimeoutMs - elapsed : 0;
}

uint32_t boundedTimeout(uint32_t timeout) {
  const uint32_t remaining = remainingSleepBudget();
  return remaining < timeout ? remaining : timeout;
}

enum class StartPhase { Idle, Resolving, Connecting };
enum class DnsStatus { Pending, Resolved, Failed };
StartPhase startPhase = StartPhase::Idle;
uint32_t startTime = 0;
std::string startHost;
uint16_t startPort = 0;
portMUX_TYPE dnsLock = portMUX_INITIALIZER_UNLOCKED;
uint32_t dnsGeneration = 0;
DnsStatus dnsStatus = DnsStatus::Pending;
uint32_t dnsAddress = 0;

void dnsFound(const char*, const ip_addr_t* address, void* arg) {
  const auto generation = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg));
  portENTER_CRITICAL(&dnsLock);
  if (generation == dnsGeneration) {
    dnsAddress = address && IP_IS_V4(address) ? ntohl(ip4_addr_get_u32(ip_2_ip4(address))) : 0;
    dnsStatus = dnsAddress ? DnsStatus::Resolved : DnsStatus::Failed;
  }
  portEXIT_CRITICAL(&dnsLock);
}

void invalidateDns() {
  portENTER_CRITICAL(&dnsLock);
  ++dnsGeneration;
  dnsStatus = DnsStatus::Pending;
  dnsAddress = 0;
  portEXIT_CRITICAL(&dnsLock);
}
std::array<char, 256> loginUrl{};
portMUX_TYPE loginUrlLock = portMUX_INITIALIZER_UNLOCKED;

void publishLoginUrl(const char* url, void*) {
  constexpr char origin[] = "https://login.tailscale.com/";
  if (!url || std::strncmp(url, origin, sizeof(origin) - 1) != 0) return;
  const size_t length = strnlen(url, loginUrl.size());
  if (length >= loginUrl.size()) return;

  portENTER_CRITICAL(&loginUrlLock);
  std::memcpy(loginUrl.data(), url, length + 1);
  portEXIT_CRITICAL(&loginUrlLock);
}

void clearLoginUrl() {
  portENTER_CRITICAL(&loginUrlLock);
  loginUrl.fill(0);
  portEXIT_CRITICAL(&loginUrlLock);
}

void logMemory(const char* phase) {
  const auto internal = HalMemory::getInternalHeap();
  const auto psram = HalMemory::getPsramHeap();
  LOG_DBG("TAILNET", "%s internal=%u largest=%u min=%u psram=%u largest=%u stack_free=%u", phase,
          static_cast<unsigned>(internal.freeBytes), static_cast<unsigned>(internal.largestBlockBytes),
          static_cast<unsigned>(internal.minFreeBytes), static_cast<unsigned>(psram.freeBytes),
          static_cast<unsigned>(psram.largestBlockBytes), static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
}

bool hasPeer(const uint32_t address) {
  for (int index = 0, count = tailtiny_get_peer_count(session); index < count; ++index) {
    tailtiny_peer_info_t peer{};
    if (tailtiny_get_peer_info(session, index, &peer) == ESP_OK && peer.vpn_ip == address) return true;
  }
  return false;
}

class TunnelClient final : public Client {
 public:
  void setPeer(std::string host, uint16_t port, uint32_t address) {
    peerHost = std::move(host);
    peerPort = port;
    peerAddress = address;
  }

  void clearPeer() {
    stop();
    peerHost.clear();
    peerAddress = 0;
  }

  int connect(IPAddress ip, uint16_t port) override {
    if (ip.type() != IPv4) return 0;
    const uint32_t address = (uint32_t{ip[0]} << 24) | (uint32_t{ip[1]} << 16) | (uint32_t{ip[2]} << 8) | ip[3];
    return address == peerAddress ? connectPeer(port) : 0;
  }

  int connect(const char* host, uint16_t port) override { return host == peerHost ? connectPeer(port) : 0; }

  size_t write(uint8_t value) override { return write(&value, 1); }

  size_t write(const uint8_t* buffer, size_t length) override {
    const int fd = tailtiny_tcp_fd(socket);
    if (fd < 0) return 0;
    const uint32_t startedAt = millis();
    const uint32_t timeoutMs = boundedTimeout(writeTimeoutMs);
    if (!timeoutMs) return 0;
    while (true) {
      const int sent = ::send(fd, buffer, length, MSG_DONTWAIT);
      if (sent >= 0) return static_cast<size_t>(sent);
      if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
        stop();
        return 0;
      }
      const uint32_t elapsed = millis() - startedAt;
      if (elapsed >= timeoutMs) return 0;
      const uint32_t remaining = timeoutMs - elapsed;
      timeval timeout{static_cast<time_t>(remaining / 1000), static_cast<suseconds_t>((remaining % 1000) * 1000)};
      fd_set writable;
      FD_ZERO(&writable);
      FD_SET(fd, &writable);
      const int ready = select(fd + 1, nullptr, &writable, nullptr, &timeout);
      if (ready == 0 || (ready < 0 && errno != EINTR)) return 0;
    }
  }

  int available() override {
    const int fd = tailtiny_tcp_fd(socket);
    int bytes = 0;
    return fd >= 0 && lwip_ioctl(fd, FIONREAD, &bytes) == 0 ? bytes : 0;
  }

  int read() override {
    uint8_t value = 0;
    return read(&value, 1) == 1 ? value : -1;
  }

  int read(uint8_t* buffer, size_t length) override { return receive(buffer, length, MSG_DONTWAIT); }

  int peek() override {
    uint8_t value = 0;
    return receive(&value, 1, MSG_DONTWAIT | MSG_PEEK) == 1 ? value : -1;
  }

  void flush() override {}

  void stop() override {
    tailtiny_tcp_close(socket);
    socket = nullptr;
  }

  uint8_t connected() override {
    if (!socket) return false;
    if (available() == 0) peek();
    return socket != nullptr;
  }

  operator bool() override { return connected(); }

 private:
  int connectPeer(uint16_t port) {
    stop();
    if (!peerAddress || port != peerPort || !session || !tailtiny_is_connected(session) || !hasPeer(peerAddress)) {
      return 0;
    }
    const uint32_t timeoutMs = boundedTimeout(connectionTimeoutMs);
    if (!timeoutMs) return 0;
    socket = tailtiny_tcp_connect(session, peerAddress, port, timeoutMs);
    return socket != nullptr;
  }

  int receive(uint8_t* buffer, const size_t length, const int flags) {
    const int fd = tailtiny_tcp_fd(socket);
    if (fd < 0 || !length) return -1;
    const int received = ::recv(fd, buffer, length, flags);
    if (received == 0 || (received < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) stop();
    return received > 0 ? received : -1;
  }

  std::string peerHost;
  uint32_t peerAddress = 0;
  uint16_t peerPort = 0;
  tailtiny_tcp_socket_t* socket = nullptr;
};

TunnelClient transport;

bool beginNode(const char* authKey, uint32_t syncPeer, void (*loginCallback)(const char*, void*) = nullptr) {
  if (stopPending && !stop()) return false;
  if (session || WiFi.status() != WL_CONNECTED) return false;
  if (trustedtime::trustedNow() == 0) {
    const uint32_t timeoutMs = boundedTimeout(5000);
    if (!timeoutMs || !trustedtime::syncNow(timeoutMs)) return false;
  }

  tailtiny_config_t config{};
  config.auth_key = authKey;
  config.disable_config_httpd = true;
  config.derp_target_peer_ip = syncPeer;
  config.priority_peer_ip = syncPeer;
  config.login_url_cb = loginCallback;
  config.enable_derp = true;
  config.enable_stun = true;
  config.enable_disco = true;
  logMemory("before join");
  session = tailtiny_init(&config);
  if (session && tailtiny_start(session) == ESP_OK) return true;
  stop();
  return false;
}

bool connectNode(const char* authKey, uint32_t syncPeer = 0) {
  if (!beginNode(authKey, syncPeer)) return false;
  const uint32_t startedAt = millis();
  while (millis() - startedAt < registrationTimeoutMs && remainingSleepBudget()) {
    if (tailtiny_is_connected(session)) {
      logMemory("joined");
      return true;
    }
    if (tailtiny_get_state(session) == ML_STATE_ERROR || WiFi.status() != WL_CONNECTED) break;
    delay(50);
  }
  stop();
  return false;
}

}  // namespace

bool forget() { return stop() && forgetStoredIdentity(); }

bool beginQrJoin() {
  if (!completeForget() || isEnrolled()) return false;
  clearLoginUrl();
  return beginNode("", 0, publishLoginUrl);
}

JoinStatus pollQrJoin(std::string& url) {
  url.clear();
  if (!session || stopPending || WiFi.status() != WL_CONNECTED) return JoinStatus::Failed;
  const auto state = tailtiny_get_state(session);
  if (state == ML_STATE_ERROR) return JoinStatus::Failed;
  if (state == ML_STATE_CONNECTED) {
    logMemory("joined");
    return saveEnrollment() ? JoinStatus::Joined : JoinStatus::Failed;
  }

  std::array<char, 256> snapshot{};
  portENTER_CRITICAL(&loginUrlLock);
  snapshot = loginUrl;
  portEXIT_CRITICAL(&loginUrlLock);
  if (snapshot.front() == '\0') return JoinStatus::Waiting;
  url.assign(snapshot.data());
  return JoinStatus::NeedsApproval;
}

bool enroll(const std::string& authKey) {
  if (stopPending && !stop()) return false;
  if (session || !completeForget() || isEnrolled() || !authKey.starts_with("tskey-auth-") ||
      authKey.size() >= enrollmentKey.size()) {
    return false;
  }
  std::memcpy(enrollmentKey.data(), authKey.c_str(), authKey.size() + 1);
  const bool joined = connectNode(enrollmentKey.data());
  stop();
  return joined && !session && saveEnrollment();
}

void beginSleepBudget() {
  sleepBudgetStartedAt = millis();
  sleepBudgetActive = true;
}

void endSleepBudget() { sleepBudgetActive = false; }

bool sleepBudgetExpired() { return remainingSleepBudget() == 0; }

bool beginStart(const std::string& serverUrl) {
  if (sleepBudgetExpired() || startPhase != StartPhase::Idle || session || stopPending || !isEnrolled() ||
      WiFi.status() != WL_CONNECTED || !serverUrl.starts_with("https://") || serverUrl.size() > UINT16_MAX) {
    return false;
  }

  http_parser_url parsed{};
  if (http_parser_parse_url(serverUrl.c_str(), serverUrl.size(), 0, &parsed) != 0 ||
      !(parsed.field_set & (1 << UF_HOST))) {
    return false;
  }
  const auto& hostField = parsed.field_data[UF_HOST];
  const uint16_t port = (parsed.field_set & (1 << UF_PORT)) ? parsed.port : 443;
  if (!port || !hostField.len || hostField.len >= DNS_MAX_NAME_LENGTH) return false;

  startHost = serverUrl.substr(hostField.off, hostField.len);
  startPort = port;
  startTime = millis();
  startPhase = StartPhase::Resolving;
  if (trustedtime::trustedNow() == 0) trustedtime::startSync();

  invalidateDns();
  uint32_t generation;
  portENTER_CRITICAL(&dnsLock);
  generation = dnsGeneration;
  portEXIT_CRITICAL(&dnsLock);
  ip_addr_t address{};
  LOCK_TCPIP_CORE();
  const err_t result =
      dns_gethostbyname_addrtype(startHost.c_str(), &address, dnsFound,
                                 reinterpret_cast<void*>(static_cast<uintptr_t>(generation)), LWIP_DNS_ADDRTYPE_IPV4);
  UNLOCK_TCPIP_CORE();
  if (result == ERR_OK) {
    dnsFound(nullptr, &address, reinterpret_cast<void*>(static_cast<uintptr_t>(generation)));
  } else if (result != ERR_INPROGRESS) {
    dnsFound(nullptr, nullptr, reinterpret_cast<void*>(static_cast<uintptr_t>(generation)));
  }
  return true;
}

StartStatus pollStart() {
  const uint32_t elapsed = millis() - startTime;
  if (startPhase == StartPhase::Idle || stopPending || WiFi.status() != WL_CONNECTED ||
      elapsed >= registrationTimeoutMs || sleepBudgetExpired()) {
    return StartStatus::Failed;
  }
  if (startPhase == StartPhase::Resolving) {
    DnsStatus status;
    uint32_t address;
    portENTER_CRITICAL(&dnsLock);
    status = dnsStatus;
    address = dnsAddress;
    portEXIT_CRITICAL(&dnsLock);
    if (status == DnsStatus::Failed) return StartStatus::Failed;
    const bool timeReady = trustedtime::trustedNow() != 0;
    if (!timeReady && elapsed >= timeSyncTimeoutMs) return StartStatus::Failed;
    if (status == DnsStatus::Pending || !timeReady) return StartStatus::Waiting;
    if (!beginNode("", address)) return StartStatus::Failed;
    transport.setPeer(std::move(startHost), startPort, address);
    startPhase = StartPhase::Connecting;
  }
  if (!session || tailtiny_get_state(session) == ML_STATE_ERROR) return StartStatus::Failed;
  if (!tailtiny_is_connected(session)) return StartStatus::Waiting;
  logMemory("joined");
  return StartStatus::Connected;
}

bool start(const std::string& serverUrl) {
  if (!beginStart(serverUrl)) return false;
  StartStatus status;
  while ((status = pollStart()) == StartStatus::Waiting) delay(50);
  if (status == StartStatus::Connected) return true;
  stop();
  return false;
}

bool stop() {
  invalidateDns();
  startPhase = StartPhase::Idle;
  startHost.clear();
  transport.clearPeer();
  const bool hadSession = session != nullptr;
  if (session) {
    const uint32_t startedAt = millis();
    if (tailtiny_stop(session) != ESP_OK) {
      stopPending = true;
      LOG_ERR("TAILNET", "TailTiny did not stop");
      return false;
    }
    tailtiny_destroy(session);
    session = nullptr;
    LOG_DBG("TAILNET", "Cleanup ms=%u", static_cast<unsigned>(millis() - startedAt));
  }
  stopPending = false;
  clearLoginUrl();
  for (volatile char& byte : enrollmentKey) byte = 0;
  if (hadSession) logMemory("stopped");
  return true;
}

bool configureHttp(freeink::SecureHttpClient& http, const std::string& url, bool useTailscale) {
  if (!useTailscale) {
    http.setTransport(nullptr);
    http.setInsecure();
    return true;
  }
  const uint32_t remaining = remainingSleepBudget();
  if (!remaining || !session || !tailtiny_is_connected(session) || !url.starts_with("https://")) return false;
  if (sleepBudgetActive) http.setTimeout(remaining);
  http.setTransport(&transport);
  http.setCACert(piccoPublicRoots);
  return true;
}

}  // namespace piccoTailnet

#endif
