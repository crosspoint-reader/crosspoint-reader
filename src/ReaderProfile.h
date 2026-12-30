#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

// The active ID is fixed until reboot, including during pending sync callbacks.
class ReaderProfile {
 public:
  static constexpr size_t NAME_BYTES = 24;
  using Name = char[NAME_BYTES + 1];

  // Keep the active store paths stable without allocating on reader or sync callbacks.
  static constexpr size_t ROOT_BYTES = sizeof("/.crosspoint/profiles/4294967295");
  struct SeedPaths {
    char settings[ROOT_BYTES + sizeof("/settings.json")];
    char sync[ROOT_BYTES + sizeof("/koreader.json")];
  };
  struct Paths : SeedPaths {
    char root[ROOT_BYTES];
    char opds[ROOT_BYTES + sizeof("/opds.json")];
    char state[ROOT_BYTES + sizeof("/state.json")];
    char recent[ROOT_BYTES + sizeof("/recent.json")];
    char bookmarks[ROOT_BYTES + sizeof("/bookmarks/")];
    char clippings[ROOT_BYTES + sizeof("/clippings")];
    char clippingExport[ROOT_BYTES + sizeof("/My Clippings.txt")];
    char sessions[ROOT_BYTES + sizeof("/reading_sessions.jsonl")];
    char sessionCursor[ROOT_BYTES + sizeof("/reading_sessions_sync.json")];
    char frame[ROOT_BYTES + sizeof("/sleep_frame.bin")];
    char wifi[ROOT_BYTES + sizeof("/wifi.json")];
    char tokens[ROOT_BYTES + sizeof("/opds_tokens.json")];
    char passphrases[ROOT_BYTES + sizeof("/lcp_passphrases.json")];
  };

  static bool loadAtBoot(void (*service)() = nullptr);
  struct NetworkPaths {
    char wifi[sizeof(Paths::wifi)];
    char opds[sizeof(Paths::opds)];
    char tokens[sizeof(Paths::tokens)];
  };
  static NetworkPaths networkPaths(bool deviceWifi, bool deviceOpds);
  static void bindNetwork(const NetworkPaths& paths);
  static bool setInitialName(std::string_view label);
  static bool selectOnRestart(uint32_t id);
  static bool addOnRestart(std::string_view name, bool (*seed)(const SeedPaths&), void (*service)() = nullptr);
  static bool renameActive(std::string_view name, void (*service)() = nullptr);
  static bool renameInactive(uint32_t id, std::string_view expectedName, std::string_view name,
                             void (*service)() = nullptr);
  enum class Removal { Failed, Incomplete, Removed };
  static Removal removeInactive(uint32_t id, std::string_view expectedName, void (*service)() = nullptr);
  static uint32_t idLimit() { return nextId; }
  static bool contains(uint32_t id);
  static uint32_t active() { return currentId; }
  static uint32_t count() { return profileCount; }
  static bool readName(uint32_t id, Name& out);
  static const char* name() { return username; }
  static bool sharedDevice() { return count() > 1; }
  static const Paths& paths() { return bound; }
  static const char* root() { return bound.root; }

 private:
  static inline uint32_t currentId = 0;
  static inline uint32_t nextId = 1;
  static inline uint32_t profileCount = 1;
  static inline Name username{};
  static inline Paths bound{};
  static void bindPaths();
  static bool validName(std::string_view text, uint32_t except, void (*service)());
};
