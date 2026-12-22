#pragma once
#include <functional>
#include <string>

struct Xtc {
  std::string path;
  Xtc(const std::string& book, const std::string& cacheDir)
      : path(cacheDir + "/xtc_" + std::to_string(std::hash<std::string>{}(book))) {}
  const std::string& getCachePath() const { return path; }
};
