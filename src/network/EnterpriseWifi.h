#pragma once

#include <string>

#include "network/EnterpriseWifiConfig.h"

namespace enterprise {

// Returns true when the firmware was compiled with ESP-IDF WPA2-Enterprise support.
bool isSupported();

// Returns true if /.crosspoint/enterprise.json explicitly defines a profile for `ssid`.
bool hasProfile(const std::string& ssid);

// Loads the profile for `ssid` from /.crosspoint/enterprise.json when present.
// Returns ProfileStatus::Error if the file exists but cannot be read or parsed.
ProfileStatus loadProfile(const std::string& ssid, Profile& out);

// Atomic NVS storage for enterprise (username, password) credentials.
bool recall(const std::string& ssid, Login& login);
bool remember(const std::string& ssid, const Login& login);
void forget(const std::string& ssid);

// Starts an asynchronous WPA2-Enterprise join. Returns an empty string on success,
// or a concise error message if setup fails.
std::string connect(const std::string& ssid, const Login& login);

// Disables WPA2-Enterprise mode and releases any retained CA certificate buffer
// before joining a standard WPA2-PSK or open network.
bool leave();

}  // namespace enterprise
