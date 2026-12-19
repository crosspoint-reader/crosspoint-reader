#pragma once

#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

// In-memory HalFile/HalStorage with the subset XtcSeries.cpp uses, so the
// real load() runs on host against a fake card.
class HalFile {
  friend class HalStorage;

 public:
  HalFile() = default;
  HalFile(HalFile&& other) noexcept
      : mode_(other.mode_),
        content_(other.content_),
        pos_(other.pos_),
        entries_(std::move(other.entries_)),
        name_(std::move(other.name_)) {
    other.mode_ = Mode::None;
    other.content_ = nullptr;
  }
  HalFile& operator=(HalFile&& other) noexcept {
    if (this != &other) {
      mode_ = other.mode_;
      content_ = other.content_;
      pos_ = other.pos_;
      entries_ = std::move(other.entries_);
      name_ = std::move(other.name_);
      other.mode_ = Mode::None;
      other.content_ = nullptr;
    }
    return *this;
  }
  HalFile(const HalFile&) = delete;
  HalFile& operator=(const HalFile&) = delete;

  int read(void* buf, size_t count) {
    if (mode_ != Mode::Read || !content_) return -1;
    if (pos_ >= content_->size()) return 0;
    const size_t n = count < content_->size() - pos_ ? count : content_->size() - pos_;
    memcpy(buf, content_->data() + pos_, n);
    pos_ += n;
    return static_cast<int>(n);
  }
  size_t write(const void* buf, size_t count) {
    if (mode_ != Mode::Write || !content_) return 0;
    if (pos_ + count > content_->size()) content_->resize(pos_ + count);
    memcpy(content_->data() + pos_, buf, count);
    pos_ += count;
    return count;
  }
  bool seek(size_t offset) {
    if (!content_ || offset > content_->size()) return false;
    pos_ = offset;
    return true;
  }
  size_t getName(char* name, size_t len) {
    if (len == 0) return 0;
    const size_t n = name_.size() < len - 1 ? name_.size() : len - 1;
    memcpy(name, name_.data(), n);
    name[n] = '\0';
    return n;
  }
  bool isDirectory() const { return mode_ == Mode::Dir; }
  void rewindDirectory() { cursor_ = 0; }
  HalFile openNextFile() {
    HalFile file;
    if (mode_ != Mode::Dir || cursor_ >= entries_.size()) return file;
    file.mode_ = Mode::Entry;
    file.name_ = entries_[cursor_++];
    return file;
  }
  bool close() {
    mode_ = Mode::None;
    content_ = nullptr;
    pos_ = 0;
    return true;
  }
  bool isOpen() const { return mode_ != Mode::None; }
  explicit operator bool() const { return isOpen(); }

 private:
  enum class Mode : uint8_t { None, Read, Write, Dir, Entry };
  Mode mode_ = Mode::None;
  std::string* content_ = nullptr;
  size_t pos_ = 0;
  std::vector<std::string> entries_;
  size_t cursor_ = 0;
  std::string name_;
};

class HalStorage {
 public:
  static HalStorage& getInstance() {
    static HalStorage instance;
    return instance;
  }

  void putFile(const std::string& path, std::string content) { files_[path] = std::move(content); }
  void clear() {
    files_.clear();
    dirs_.clear();
  }

  bool exists(const char* path) { return files_.count(path) != 0 || dirs_.count(path) != 0; }
  bool mkdir(const char* path, const bool = true) {
    dirs_.insert(path);
    return true;
  }
  HalFile open(const char* path) {
    HalFile file;
    const std::string dir(path);
    if (!isDirectory(dir)) return file;
    file.mode_ = HalFile::Mode::Dir;
    file.entries_.reserve(files_.size());
    for (const auto& [candidate, content] : files_) {
      (void)content;
      const size_t slash = candidate.find_last_of('/');
      if (slash != std::string::npos && candidate.substr(0, slash) == dir) {
        file.entries_.push_back(candidate.substr(slash + 1));
      }
    }
    return file;
  }
  bool openFileForRead(const char*, const std::string& path, HalFile& file) {
    auto it = files_.find(path);
    if (it == files_.end()) return false;
    file.mode_ = HalFile::Mode::Read;
    file.content_ = &it->second;
    file.pos_ = 0;
    return true;
  }
  bool openFileForRead(const char* moduleName, const char* path, HalFile& file) {
    return openFileForRead(moduleName, std::string(path), file);
  }
  bool openFileForWrite(const char*, const std::string& path, HalFile& file) {
    std::string& content = files_[path];
    content.clear();
    file.mode_ = HalFile::Mode::Write;
    file.content_ = &content;
    file.pos_ = 0;
    return true;
  }

 private:
  bool isDirectory(const std::string& path) const {
    if (path == "/" || dirs_.count(path) != 0) return true;
    const std::string prefix = path + "/";
    for (const auto& [candidate, content] : files_) {
      (void)content;
      if (candidate.rfind(prefix, 0) == 0) return true;
    }
    return false;
  }

  std::map<std::string, std::string> files_;
  std::set<std::string> dirs_;
};

#define Storage HalStorage::getInstance()
