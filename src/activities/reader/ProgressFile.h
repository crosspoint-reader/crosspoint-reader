#pragma once

#include <HalStorage.h>
#include <Logging.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace ProgressFile {

// A surviving backup is the last committed file under the SDK replacement policy.
inline bool openForRead(const char* module, const std::string& cachePath, HalFile& file) {
  std::string path = cachePath + "/progress.bin.bak";
  if (Storage.exists(path.c_str())) {
    if (Storage.openFileForRead(module, path, file)) return true;
    if (Storage.exists(path.c_str())) return false;
  }
  path.resize(path.size() - 4);
  return Storage.openFileForRead(module, path, file);
}

// Writes `len` bytes of reader progress to `<cachePath>/progress.bin` without
// ever leaving the canonical file half-written.
//
// The bytes go to a temporary `progress.bin.tmp` first; only once that is fully
// written and closed is it renamed over progress.bin. An interrupted write
// (power loss or a crash mid-SPI) therefore damages only the throwaway temp file.
// Previously a truncate-in-place write that was cut short left progress.bin with
// a broken FAT cluster chain that the firmware could neither rewrite nor clear,
// stranding the book on an old page (issue #2275).
//
// Replacement keeps the previous file as a backup while the new one is installed.
// The filesystem cannot guarantee recovery from physical card failure.
//
// Note: this prevents corruption on a healthy card going forward. It cannot
// repair an already-corrupted progress.bin -- removing the stale file may itself
// fail at the FAT level, in which case recovery still requires fsck on a host.
//
// Returns true only if the new progress.bin is fully in place.
inline bool writeAtomic(const std::string& cachePath, const uint8_t* data, size_t len) {
  const std::string finalPath = cachePath + "/progress.bin";
  const std::string tmpPath = cachePath + "/progress.bin.tmp";

  {
    HalFile f;
    if (!Storage.openFileForWrite("PRG", tmpPath, f)) {
      LOG_ERR("PRG", "Could not open temp progress file for write: %s", tmpPath.c_str());
      return false;
    }
    const size_t written = f.write(data, len);
    if (written != len) {
      LOG_ERR("PRG", "Short write saving progress to %s: %u/%u bytes", tmpPath.c_str(), (unsigned)written,
              (unsigned)len);
      return false;
    }
    // close() syncs the file and reports failure; flush() cannot report it.
    if (!f.close()) {
      LOG_ERR("PRG", "Could not close temp progress file: %s", tmpPath.c_str());
      return false;
    }
  }

  if (!Storage.replaceFile(tmpPath.c_str(), finalPath.c_str())) {
    LOG_ERR("PRG", "Failed to replace progress file: %s", finalPath.c_str());
    return false;
  }
  return true;
}

}  // namespace ProgressFile
