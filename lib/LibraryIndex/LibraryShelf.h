#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace library {

// Membership survives index rebuilds. Only a scan or mutation holds the sorted
// complete-path fingerprints in memory. An empty shelf matches no books.
class LibraryShelf {
 public:
  bool load(const char* root, bool reserveOne = false);
  bool beginScan(const char* root);
  bool matchForScan(std::string_view path);
  bool pruneMissing(const char* root);
  bool seed(const char* root, bool importExisting, void (*service)());
  bool contains(std::string_view path) const;
  bool update(const char* root, std::string_view path, bool include);
  bool renameBook(const char* root, std::string_view from, std::string_view to);

 private:
  std::unique_ptr<uint64_t[]> keys;
  std::unique_ptr<uint8_t[]> seen;
  uint16_t count = 0;
  bool allocate(uint16_t capacity);
  bool save(const char* root) const;
};

// Resolve FAT spelling for every component before assigning a path to a profile.
bool resolveDownloadPath(std::string& path);
enum class DownloadInstall { Added, Reused, Conflict, Failed };
// A matching destination stays in place, preserving FAT timestamps and reading positions.
DownloadInstall installDownload(const char* staged, const char* destination, void (*service)());

// Uses the same path rules and recursion bound as the CLX builder.
bool collectBookHashes(uint64_t* hashes, uint16_t& count, void (*service)());
}  // namespace library
