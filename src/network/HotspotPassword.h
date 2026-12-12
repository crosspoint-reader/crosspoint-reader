#pragma once

#include <string>

// WPA2 password for Create Hotspot, as xxxx-xxxx-xxxx. Random, made on first
// use and kept obfuscated on the SD card like the other credentials, so it
// survives reflashing. A missing or undecodable one (another device's card) is
// replaced. If the card cannot be written, the password lasts for this session
// only; the hotspot is never open.
namespace hotspotpassword {

inline constexpr const char* FILE_PATH = "/.crosspoint/hotspot.json";

// Call with Wi-Fi on: a new password needs the RF entropy source.
std::string get();

// Forgets the stored password, so the next hotspot gets a new one. False if
// the file cannot be deleted.
bool renew();

}  // namespace hotspotpassword
