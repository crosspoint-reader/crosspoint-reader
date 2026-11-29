#pragma once

#include <Print.h>
#include <common/FsApiConstants.h>  // for oflag_t
#include <freertos/semphr.h>

#include <memory>
#include <string>
#include <vector>

class HalFile;

enum class UsbDriveState : uint8_t {
  Unsupported,
  WaitingForHost,
  Connected,
  Ejected,
  Disconnected,
  IoError,
};

class HalStorage {
 public:
  HalStorage();
  bool begin();
  // Stop the SD card for deep sleep: unmount, stop the SDMMC host, and release
  // the bus pads (no-op on SPI boards). Call only after all file users have
  // stopped; open HalFiles become invalid. A deep-sleep wake resets the MCU and
  // mounts storage again through begin().
  void prepareForDeepSleep();
  // USB Drive exclusively owns the SD card while active. Callers must stop
  // all filesystem work before beginUsbDrive(), then reboot after endUsbDrive().
  bool beginUsbDrive();
  bool disconnectUsbDriveHost();
  void endUsbDrive();
  UsbDriveState usbDriveState() const;
  bool usbDriveHostSuspended() const;
  // Card capacity and used space (the first used-space call scans the FAT; the SDK caches it ~20 s).
  uint64_t sdTotalBytes();
  // False means unavailable, including a failed scan; zero can also be a valid result.
  bool sdUsedBytes(uint64_t& usedBytes);
  // Read the entire file at `path` into a String. Returns empty string on failure.
  String readFile(const char* path);
  // Read up to `bufferSize-1` bytes into `buffer`, null-terminating it. Returns bytes read.
  size_t readFileToBuffer(const char* path, char* buffer, size_t bufferSize, size_t maxBytes = 0);
  // Low-memory helpers:
  // Stream the file contents to a `Print` (e.g. `Serial`, or any `Print`-derived object).
  // Returns true on success, false on failure.
  bool readFileToStream(const char* path, Print& out, size_t chunkSize = 256);
  // Read the whole file at `path` into `out`. Fails (without allocating) on
  // missing, directory, empty, above-`cap`, or short-read files.
  bool readFileToString(const char* moduleName, const std::string& path, size_t cap, std::string& out);
  // Write a string to `path` on the SD card. Overwrites existing file.
  // Returns true on success.
  bool writeFile(const char* path, const String& content);
  // Ensure a directory exists, creating it if necessary. Returns true on success.
  bool ensureDirectoryExists(const char* path);

  // Paths inside a .matcha volume ("vol.matcha/page_0001.jpg", see MatchaContainer.h) work only
  // with exists() and openFileForRead(); every other call sees the real SD card.
  HalFile open(const char* path, const oflag_t oflag = O_RDONLY);
  bool mkdir(const char* path, const bool pFlag = true);
  bool exists(const char* path);
  bool remove(const char* path);
  bool rename(const char* oldPath, const char* newPath);
  // Move a fully written temp file over `path`, replacing any existing file. The old file is kept
  // as `path`.bak until the new one is in place.
  bool replaceFile(const char* tmpPath, const char* path);
  // Puts back `path`.bak left by a replaceFile() a power cut interrupted. True when there was
  // nothing to recover.
  bool recoverWrittenFile(const char* path);
  bool rmdir(const char* path);

  bool openFileForRead(const char* moduleName, const char* path, HalFile& file);
  bool openFileForRead(const char* moduleName, const std::string& path, HalFile& file);
  bool openFileForWrite(const char* moduleName, const char* path, HalFile& file);
  bool openFileForWrite(const char* moduleName, const std::string& path, HalFile& file);
  bool openFileForWrite(const char* moduleName, const String& path, HalFile& file);
  // Opens for writing at the end, creating the file if absent. openFileForWrite() truncates, so a
  // log that is only ever extended (the sentence-mining export) must come through here.
  bool openFileForAppend(const char* moduleName, const char* path, HalFile& file);
  bool removeDir(const char* path);

  static HalStorage& getInstance() { return instance; }

  class StorageLock;  // private class, used internally

 private:
  static HalStorage instance;

  SemaphoreHandle_t storageMutex = nullptr;
};

#define Storage HalStorage::getInstance()

class HalFile : public Print {
  friend class HalStorage;
  class Impl;
  std::unique_ptr<Impl> impl;
  explicit HalFile(std::unique_ptr<Impl> impl);

 public:
  HalFile();
  ~HalFile();
  HalFile(HalFile&&);
  HalFile& operator=(HalFile&&);
  HalFile(const HalFile&) = delete;
  HalFile& operator=(const HalFile&) = delete;

  void flush();
  size_t getName(char* name, size_t len);
  size_t size();
  // Last-modified stamp packed as (FAT date << 16 | FAT time), 0 when unavailable. Used as a
  // change signal for the Library index so unchanged books are not re-examined.
  uint32_t modifiedStamp();
  size_t fileSize();
  uint64_t fileSize64();
  uint32_t modificationTime();
  bool seek(size_t pos);
  bool seek64(uint64_t pos);
  bool seekCur(int64_t offset);
  bool seekSet(size_t offset);
  bool truncate(uint64_t length);
  int available() const;
  size_t position() const;
  int read(void* buf, size_t count);
  int read();  // read a single byte
  size_t write(const uint8_t* buf, size_t count) override;
  size_t write(const void* buf, size_t count);
  size_t write(uint8_t b) override;
  bool rename(const char* newPath);
  bool isDirectory() const;
  void rewindDirectory();
  bool close();
  HalFile openNextFile();
  bool isOpen() const;
  operator bool() const;

 private:
  // Narrows a read-only file to [offset, offset + length): an entry inside a .matcha container
  // (see MatchaContainer.h). Positions, sizes and reads are then relative to the entry.
  bool setWindow(uint32_t offset, uint32_t length);
};

// Downstream code must use Storage instead of SdMan
#ifdef SdMan
#undef SdMan
#endif
