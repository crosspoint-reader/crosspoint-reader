#pragma once

#include <strings.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace enterprise {

enum class EapMethod : uint8_t {
  Peap = 0,
  Ttls = 1,
};

enum class TtlsPhase2 : uint8_t {
  Mschapv2 = 0,
  Pap = 1,
  Mschap = 2,
  Chap = 3,
};

struct Login {
  std::string user;
  std::string password;
};

struct Profile {
  std::string ssid;
  EapMethod method = EapMethod::Peap;
  TtlsPhase2 phase2 = TtlsPhase2::Mschapv2;
  std::string outerIdentity;
  std::string caCertPath;
  std::string domainName;
  bool disableTimeCheck = false;
};

inline constexpr const char* kProfileFilePath = "/.crosspoint/enterprise.json";
inline constexpr const char* kMarkerPassword = "__enterprise__";
inline constexpr size_t kMaxLoginFieldLength = 127;
inline constexpr size_t kMaxProfileBytes = 4096;
inline constexpr size_t kMaxCaCertBytes = 16384;
inline constexpr long kMinValidEpoch = 1704067200L;  // 2024-01-01T00:00:00Z

inline bool isMarkerPassword(const std::string& password) { return password == kMarkerPassword; }

inline bool isValidLogin(const Login& login) {
  return !login.user.empty() && login.user.size() <= kMaxLoginFieldLength &&
         login.user.find_first_of("\r\n") == std::string::npos && !login.password.empty() &&
         login.password.size() <= kMaxLoginFieldLength;
}

// Deterministic 13-char NVS key (ESP32 Preferences keys are capped at 15 chars).
inline std::string nvsKeyForSsid(const std::string& ssid) {
  uint64_t hash = 14695981039346656037ULL;
  for (const unsigned char c : ssid) {
    hash ^= static_cast<uint64_t>(c);
    hash *= 1099511628211ULL;
  }
  char key[16];
  snprintf(key, sizeof(key), "e%012llx", static_cast<unsigned long long>(hash & 0xFFFFFFFFFFFFULL));
  return std::string(key);
}

inline EapMethod parseMethod(const char* value) {
  if (value != nullptr && strcasecmp(value, "ttls") == 0) {
    return EapMethod::Ttls;
  }
  return EapMethod::Peap;
}

inline TtlsPhase2 parsePhase2(const char* value) {
  if (value == nullptr) return TtlsPhase2::Mschapv2;
  if (strcasecmp(value, "pap") == 0) return TtlsPhase2::Pap;
  if (strcasecmp(value, "mschap") == 0) return TtlsPhase2::Mschap;
  if (strcasecmp(value, "chap") == 0) return TtlsPhase2::Chap;
  return TtlsPhase2::Mschapv2;
}

// Validates that an SD-card CA certificate path is absolute, has no parent traversal,
// and carries a .pem or .crt extension.
inline bool isSafeCertPath(const std::string& path) {
  if (path.size() < 6 || path[0] != '/') return false;
  if (path.find("..") != std::string::npos || path.find('\0') != std::string::npos) return false;
  const size_t dot = path.rfind('.');
  if (dot == std::string::npos || dot <= path.rfind('/')) return false;
  const char* ext = path.c_str() + dot;
  return strcasecmp(ext, ".pem") == 0 || strcasecmp(ext, ".crt") == 0;
}

}  // namespace enterprise
