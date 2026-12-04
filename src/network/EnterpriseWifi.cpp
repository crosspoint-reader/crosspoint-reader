#include "network/EnterpriseWifi.h"

#include <ArduinoJson.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Preferences.h>
#include <WiFi.h>
#include <sdkconfig.h>

#if defined(CONFIG_ESP_WIFI_ENTERPRISE_SUPPORT) && CONFIG_ESP_WIFI_ENTERPRISE_SUPPORT
#include <esp_eap_client.h>
#include <esp_wifi.h>
#endif

#include <cstring>
#include <ctime>

namespace enterprise {

namespace {

#if defined(CONFIG_ESP_WIFI_ENTERPRISE_SUPPORT) && CONFIG_ESP_WIFI_ENTERPRISE_SUPPORT
bool gConfigured = false;
// esp_eap_client_set_ca_cert() retains the pointer without copying; keep the PEM buffer
// alive until leave() disables enterprise mode.
std::string gCaCertPem;

const unsigned char* asBytes(const std::string& s) { return reinterpret_cast<const unsigned char*>(s.c_str()); }

esp_eap_ttls_phase2_types toIdfPhase2(const TtlsPhase2 p2) {
  switch (p2) {
    case TtlsPhase2::Pap:
      return ESP_EAP_TTLS_PHASE2_PAP;
    case TtlsPhase2::Mschap:
      return ESP_EAP_TTLS_PHASE2_MSCHAP;
    case TtlsPhase2::Chap:
      return ESP_EAP_TTLS_PHASE2_CHAP;
    case TtlsPhase2::Mschapv2:
    default:
      return ESP_EAP_TTLS_PHASE2_MSCHAPV2;
  }
}
#endif

bool matchesEntrySsid(const JsonObjectConst entry, const std::string& ssid) {
  const char* single = entry["ssid"] | "";
  if (single[0] != '\0' && ssid == single) {
    return true;
  }
  const JsonArrayConst list = entry["ssids"].as<JsonArrayConst>();
  for (const JsonVariantConst item : list) {
    const char* candidate = item.as<const char*>();
    if (candidate != nullptr && ssid == candidate) {
      return true;
    }
  }
  return false;
}

ProfileStatus findProfileInFile(const std::string& ssid, Profile& out) {
  if (ssid.empty() || !Storage.exists(kProfileFilePath)) {
    return ProfileStatus::NotFound;
  }
  std::string raw;
  if (!Storage.readFileToString("EAP", kProfileFilePath, kMaxProfileBytes, raw)) {
    LOG_ERR("EAP", "Failed to read %s", kProfileFilePath);
    return ProfileStatus::Error;
  }
  JsonDocument doc;
  const DeserializationError err = deserializeJson(doc, raw);
  if (err) {
    LOG_ERR("EAP", "Failed to parse %s: %s", kProfileFilePath, err.c_str());
    return ProfileStatus::Error;
  }
  auto readOptString = [](const JsonObjectConst obj, const char* key, std::string& dst) -> bool {
    const JsonVariantConst val = obj[key];
    if (val.isUnbound() || val.isNull()) {
      dst.clear();
      return true;
    }
    if (!val.is<const char*>()) {
      return false;
    }
    dst = val.as<const char*>();
    return true;
  };

  const JsonArrayConst networks = doc["networks"].as<JsonArrayConst>();
  for (const JsonObjectConst entry : networks) {
    if (!matchesEntrySsid(entry, ssid)) continue;
    std::string methodStr;
    std::string phase2Str;
    std::string identityStr;
    std::string caCertStr;
    std::string domainStr;
    if (!readOptString(entry, "method", methodStr) || !readOptString(entry, "phase2", phase2Str) ||
        !readOptString(entry, "identity", identityStr) || !readOptString(entry, "ca_cert", caCertStr) ||
        !readOptString(entry, "domain", domainStr)) {
      LOG_ERR("EAP", "Invalid non-string field in %s for %s", kProfileFilePath, ssid.c_str());
      return ProfileStatus::Error;
    }
    const JsonVariantConst dtc = entry["disable_time_check"];
    if (!dtc.isUnbound() && !dtc.isNull() && !dtc.is<bool>()) {
      LOG_ERR("EAP", "Invalid disable_time_check in %s for %s", kProfileFilePath, ssid.c_str());
      return ProfileStatus::Error;
    }
    out = Profile{};
    out.ssid = ssid;
    out.method = parseMethod(methodStr.empty() ? "peap" : methodStr.c_str());
    out.phase2 = parsePhase2(phase2Str.empty() ? "mschapv2" : phase2Str.c_str());
    out.outerIdentity = std::move(identityStr);
    out.caCertPath = std::move(caCertStr);
    out.domainName = std::move(domainStr);
    out.disableTimeCheck = dtc.is<bool>() ? dtc.as<bool>() : false;
    return ProfileStatus::Loaded;
  }
  return ProfileStatus::NotFound;
}

}  // namespace

bool isSupported() {
#if defined(CONFIG_ESP_WIFI_ENTERPRISE_SUPPORT) && CONFIG_ESP_WIFI_ENTERPRISE_SUPPORT
  return true;
#else
  return false;
#endif
}

bool hasProfile(const std::string& ssid) {
  Profile unused;
  return findProfileInFile(ssid, unused) == ProfileStatus::Loaded;
}

ProfileStatus loadProfile(const std::string& ssid, Profile& out) {
  out = Profile{};
  out.ssid = ssid;
  return findProfileInFile(ssid, out);
}

bool recall(const std::string& ssid, Login& login) {
  login = {};
  if (ssid.empty() || ssid.size() > 32) return false;
  Preferences db;
  if (!db.begin("cp-eap", true)) return false;
  const std::string key = nvsKeyForSsid(ssid);
  const String raw = db.getString(key.c_str(), "");
  db.end();
  const std::string record(raw.c_str(), raw.length());
  const size_t pos = record.find('\n');
  if (pos == std::string::npos) return false;
  login.user = record.substr(0, pos);
  login.password = record.substr(pos + 1);
  return isValidLogin(login);
}

bool remember(const std::string& ssid, const Login& login) {
  if (ssid.empty() || ssid.size() > 32 || !isValidLogin(login)) return false;
  Preferences db;
  if (!db.begin("cp-eap", false)) return false;
  const std::string key = nvsKeyForSsid(ssid);
  const std::string value = login.user + "\n" + login.password;
  const size_t written = db.putString(key.c_str(), value.c_str());
  db.end();
  return written == value.size();
}

void forget(const std::string& ssid) {
  if (ssid.empty() || ssid.size() > 32) return;
  Preferences db;
  if (!db.begin("cp-eap", false)) return;
  db.remove(nvsKeyForSsid(ssid).c_str());
  db.end();
}

bool leave() {
#if defined(CONFIG_ESP_WIFI_ENTERPRISE_SUPPORT) && CONFIG_ESP_WIFI_ENTERPRISE_SUPPORT
  if (!gConfigured) return true;
  if (!WiFi.STA.begin(false)) return false;
  const esp_err_t err = esp_wifi_sta_enterprise_disable();
  gCaCertPem.clear();
  gCaCertPem.shrink_to_fit();
  if (err != ESP_OK) return false;
  gConfigured = false;
  return true;
#else
  return true;
#endif
}

std::string connect(const std::string& ssid, const Login& login) {
#if defined(CONFIG_ESP_WIFI_ENTERPRISE_SUPPORT) && CONFIG_ESP_WIFI_ENTERPRISE_SUPPORT
  if (ssid.empty() || ssid.size() > 32) return "Invalid enterprise SSID";
  if (!isValidLogin(login)) return "Check username and password";

  Profile profile;
  if (loadProfile(ssid, profile) == ProfileStatus::Error) {
    return "Invalid enterprise.json";
  }

  std::string pemData;
  if (!profile.caCertPath.empty()) {
    if (!isSafeCertPath(profile.caCertPath) || !Storage.exists(profile.caCertPath.c_str())) {
      return "CA certificate not found";
    }
    if (!Storage.readFileToString("EAP", profile.caCertPath, kMaxCaCertBytes, pemData) || pemData.empty()) {
      return "Failed to read CA certificate";
    }
    if (!profile.disableTimeCheck && time(nullptr) < kMinValidEpoch) {
      return "Set device clock first";
    }
  }

  WiFi.persistent(false);
  if (!WiFi.STA.begin(false) || !leave()) {
    return "Failed to initialize Wi-Fi";
  }

  gConfigured = true;  // Ensure cleanup even on partial configuration failure.
  gCaCertPem = std::move(pemData);

  wifi_config_t config{};
  memcpy(config.sta.ssid, ssid.c_str(), ssid.size());
  config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
  config.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
  config.sta.threshold.authmode = WIFI_AUTH_WPA2_ENTERPRISE;
  config.sta.pmf_cfg.capable = true;

  const std::string outer = profile.outerIdentity.empty() ? login.user : profile.outerIdentity;
  const esp_eap_method_t method = (profile.method == EapMethod::Ttls) ? ESP_EAP_TYPE_TTLS : ESP_EAP_TYPE_PEAP;

  bool ok = esp_wifi_set_config(WIFI_IF_STA, &config) == ESP_OK && esp_eap_client_set_eap_methods(method) == ESP_OK;
  if (ok && !gCaCertPem.empty()) {
    ok = esp_eap_client_set_ca_cert(asBytes(gCaCertPem), static_cast<int>(gCaCertPem.size() + 1)) == ESP_OK &&
         esp_eap_client_set_disable_time_check(profile.disableTimeCheck) == ESP_OK;
    if (ok && !profile.domainName.empty()) {
      ok = esp_eap_client_set_domain_name(profile.domainName.c_str()) == ESP_OK;
    }
  } else if (ok) {
    ok = esp_eap_client_set_disable_time_check(true) == ESP_OK;
  }
  if (ok && profile.method == EapMethod::Ttls) {
    ok = esp_eap_client_set_ttls_phase2_method(toIdfPhase2(profile.phase2)) == ESP_OK;
  }
  if (ok) {
    ok = esp_eap_client_set_identity(asBytes(outer), static_cast<int>(outer.size())) == ESP_OK &&
         esp_eap_client_set_username(asBytes(login.user), static_cast<int>(login.user.size())) == ESP_OK &&
         esp_eap_client_set_password(asBytes(login.password), static_cast<int>(login.password.size())) == ESP_OK &&
         esp_wifi_sta_enterprise_enable() == ESP_OK && esp_wifi_connect() == ESP_OK;
  }
  if (!ok) {
    LOG_ERR("EAP", "Enterprise connect failed for %s", ssid.c_str());
    leave();
    return "EAP setup failed";
  }
  return {};
#else
  (void)ssid;
  (void)login;
  return "WPA2-Enterprise not enabled";
#endif
}

}  // namespace enterprise
