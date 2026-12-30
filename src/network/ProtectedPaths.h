#pragma once

#include <HiddenItems.h>
#include <string.h>
#include <strings.h>

#include <string>
#include <string_view>

// Credential stores no web request (file manager, plugin endpoints) or plugin
// manifest may read or write: their passwords are obfuscated with a device
// key, so the files must stay on the device. Mirrors the getFilePath() of
// WifiCredentialStore, OpdsServerStore and KOReaderCredentialStore. Prefix
// match, so the stores' temp/backup siblings are covered too.
namespace protectedpaths {

inline constexpr const char* SENSITIVE_FILES[] = {"/.crosspoint/wifi.json",           "/.crosspoint/opds.json",
                                                  "/.crosspoint/koreader.json",       "/.crosspoint/profiles",
                                                  "/.crosspoint/profile.name",        "/.crosspoint/opds_tokens.json",
                                                  "/.crosspoint/lcp_passphrases.json"};

// The name SdFat opens for a path segment: it skips leading spaces and drops
// trailing dots and spaces.
inline std::string_view openedName(const std::string_view segment) {
  const size_t first = segment.find_first_not_of(' ');
  const size_t last = segment.find_last_not_of(". ");
  return last == std::string_view::npos ? std::string_view{} : segment.substr(first, last - first + 1);
}

// SdFat also opens a name by its generated 8.3 alias (".crosspoint" is
// CROSSP~1), which no spelling check can map back to the long name.
inline bool isShortAlias(const char* first, const char* last) {
  const char* tilde = static_cast<const char*>(memchr(first, '~', static_cast<size_t>(last - first)));
  if (!tilde || tilde + 1 >= last || tilde[1] < '0' || tilde[1] > '9') return false;
  const char* dot = static_cast<const char*>(memchr(first, '.', static_cast<size_t>(last - first)));
  const size_t base = static_cast<size_t>((dot ? dot : last) - first);
  const size_t ext = dot ? static_cast<size_t>(last - dot - 1) : 0;
  return base <= 8 && ext <= 3;
}

inline bool isSensitivePath(const char* path) {
  // Canonicalise first ("//", "/./" and ".." would otherwise dodge the prefix
  // match while still opening the same file).
  std::string canon;
  canon.reserve(strlen(path) + 1);
  int depth = 0;
  for (const char* seg = path; *seg;) {
    while (*seg == '/') seg++;
    const char* end = strchr(seg, '/');
    const size_t len = end ? static_cast<size_t>(end - seg) : strlen(seg);
    if (len == 2 && seg[0] == '.' && seg[1] == '.') {
      const size_t slash = canon.rfind('/');
      canon.erase(slash == std::string::npos ? 0 : slash);
      if (depth > 0) depth--;
    } else {
      const std::string_view name = openedName({seg, len});
      if (!name.empty()) {
        // The stores sit two levels deep; an alias further down cannot reach one.
        if (depth < 2 && isShortAlias(name.data(), name.data() + name.size())) return true;
        canon += '/';
        canon.append(name);
        depth++;
      }
    }
    seg += len;
  }
  for (const char* file : SENSITIVE_FILES) {
    // FAT names are case-insensitive.
    if (strncasecmp(canon.c_str(), file, strlen(file)) == 0) return true;
  }
  return false;
}

// A dotfile or a system folder, by the name SdFat would open. Plugin routes and the
// file manager's upload and delete permit dotfiles, so they do not use this.
inline bool isProtectedName(const std::string_view name) {
  const size_t first = name.find_first_not_of(' ');
  return (first != std::string_view::npos && name[first] == '.') || FsHelpers::isHiddenItem(openedName(name));
}

// A credential store, or any path with a protected name in it.
inline bool isProtectedPath(const char* path) {
  if (isSensitivePath(path)) return true;
  for (const char* seg = path; *seg;) {
    const size_t len = strcspn(seg, "/");
    if (isProtectedName({seg, len})) return true;
    seg += len;
    if (*seg == '/') seg++;
  }
  return false;
}

// A plugin-supplied path (web request or device.json): absolute, no parent
// refs, not a credential store.
inline bool isPluginPath(const std::string& p) {
  return p.size() > 1 && p[0] == '/' && p.find("..") == std::string::npos && !isSensitivePath(p.c_str());
}

}  // namespace protectedpaths
