#pragma once

#include <string>

class BookMetadataCache {
 public:
  struct BookMetadata {
    std::string title, language, coverItemHref;
  };
  explicit BookMetadataCache(const std::string&) {}
  bool beginWrite() { return true; }
  bool beginContentOpfPass() { return true; }
  void createSpineEntry(const std::string&) {}
  bool endContentOpfPass() { return true; }
  bool beginTocPass() { return true; }
  void createTocEntry(const std::string&, const std::string&, const std::string&, uint8_t) {}
  bool endTocPass() { return true; }
  bool endWrite() { return true; }
  bool buildBookBin(const std::string&, const BookMetadata&) { return true; }
  bool cleanupTmpFiles() const { return true; }
  bool load() { return true; }
};
