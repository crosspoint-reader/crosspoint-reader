#include "PiccoTailnet.h"

#ifdef CROSSPOINT_PICCO_TAILNET

#include <Arduino.h>
#include <HalMemory.h>
#include <Logging.h>
#include <PiccoPublicRoots.h>
#include <Preferences.h>
#include <SecureHttpClient.h>
#include <TrustedTime.h>
#include <WiFi.h>
#include <freertos/FreeRTOS.h>
#include <http_parser.h>
#include <lwip/netdb.h>
#include <lwip/sockets.h>
#include <tailtiny.h>

#include <array>
#include <cerrno>
#include <cstring>
#include <utility>

namespace piccoTailnet {
namespace {

constexpr char identityNamespace[] = "picco_tailnet";
constexpr char enrolledKey[] = "enrolled";
constexpr uint32_t registrationTimeoutMs = 25000;
constexpr uint32_t connectionTimeoutMs = 8000;
constexpr uint32_t writeTimeoutMs = 3000;
std::array<char, 128> enrollmentKey{};
tailtiny_t* session = nullptr;
bool stopPending = false;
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
  LOG_DBG("TAILNET", "%s internal=%u largest=%u psram=%u largest=%u", phase, static_cast<unsigned>(internal.freeBytes),
          static_cast<unsigned>(internal.largestBlockBytes), static_cast<unsigned>(psram.freeBytes),
          static_cast<unsigned>(psram.largestBlockBytes));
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
    while (true) {
      const int sent = ::send(fd, buffer, length, MSG_DONTWAIT);
      if (sent >= 0) return static_cast<size_t>(sent);
      if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
        stop();
        return 0;
      }
      const uint32_t elapsed = millis() - startedAt;
      if (elapsed >= writeTimeoutMs) return 0;
      const uint32_t remaining = writeTimeoutMs - elapsed;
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
    socket = tailtiny_tcp_connect(session, peerAddress, port, connectionTimeoutMs);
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
  if (trustedtime::trustedNow() == 0 && !trustedtime::syncNow(5000)) return false;

  tailtiny_config_t config{};
  config.auth_key = authKey;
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
  while (millis() - startedAt < registrationTimeoutMs) {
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

bool hasStoredIdentity() {
  Preferences identity;
  return identity.begin("microlink", true) && identity.getBytesLength("machine_pri") == 32 &&
         identity.getBytesLength("wg_private") == 32 && identity.getBytesLength("disco_pri") == 32;
}

bool saveEnrollment() {
  if (!hasStoredIdentity()) return false;
  Preferences preferences;
  return preferences.begin(identityNamespace) && preferences.putBool(enrolledKey, true) == 1;
}

}  // namespace

bool isEnrolled() {
  Preferences preferences;
  return preferences.begin(identityNamespace, true) && preferences.getBool(enrolledKey) && hasStoredIdentity();
}

bool beginQrJoin() {
  if (isEnrolled()) return false;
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
  if (session || isEnrolled() || !authKey.starts_with("tskey-auth-") || authKey.size() >= enrollmentKey.size()) {
    return false;
  }
  std::memcpy(enrollmentKey.data(), authKey.c_str(), authKey.size() + 1);
  const bool joined = connectNode(enrollmentKey.data());
  stop();
  return joined && !session && saveEnrollment();
}

bool start(const std::string& serverUrl) {
  if (!isEnrolled() || WiFi.status() != WL_CONNECTED || !serverUrl.starts_with("https://") ||
      serverUrl.size() > UINT16_MAX) {
    return false;
  }

  http_parser_url parsed{};
  if (http_parser_parse_url(serverUrl.c_str(), serverUrl.size(), 0, &parsed) != 0 ||
      !(parsed.field_set & (1 << UF_HOST))) {
    return false;
  }
  const auto& hostField = parsed.field_data[UF_HOST];
  auto host = serverUrl.substr(hostField.off, hostField.len);
  const uint16_t port = (parsed.field_set & (1 << UF_PORT)) ? parsed.port : 443;
  if (!port) return false;

  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* answers = nullptr;
  if (lwip_getaddrinfo(host.c_str(), nullptr, &hints, &answers) != 0 || !answers) return false;
  const uint32_t address = ntohl(reinterpret_cast<sockaddr_in*>(answers->ai_addr)->sin_addr.s_addr);
  lwip_freeaddrinfo(answers);

  if (!address || !connectNode("", address)) return false;
  transport.setPeer(std::move(host), port, address);
  return true;
}

bool stop() {
  transport.clearPeer();
  const bool hadSession = session != nullptr;
  if (session) {
    if (tailtiny_stop(session) != ESP_OK) {
      stopPending = true;
      LOG_ERR("TAILNET", "TailTiny did not stop");
      return false;
    }
    tailtiny_destroy(session);
    session = nullptr;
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
  if (!session || !tailtiny_is_connected(session) || !url.starts_with("https://")) return false;
  http.setTransport(&transport);
  http.setCACert(piccoPublicRoots);
  return true;
}

}  // namespace piccoTailnet

#endif
