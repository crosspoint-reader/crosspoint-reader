#pragma once

#include "BookModuleSupport.h"

#if CROSSPOINT_BOOK_MODULES

#include <HalMemory.h>

#include <string>

#include "BookModuleAbi.h"

// A .cpm file from the SD card, loaded into PSRAM and ready to run. Does not know what the module does: the caller
// names the interface version it expects, calls the entry function, and shuts the module down before the image goes
// away. One load() per instance.
class ModuleImage {
 public:
  enum class Error : uint8_t { None, Incompatible, OutOfMemory, ReadError };

  // Path of the installed module file; empty when it is not on the card.
  static std::string findFile(const char* name);
  // False when the file cannot be read, has the wrong size, or is for another interface version or chip.
  // Only load() checks the CRC.
  static bool readHeader(const std::string& path, uint16_t abiVersion, CpmFileHeader& header);
  // What a module gets from the firmware. The result must live as long as the module.
  static CpmHost makeHost(uint16_t abiVersion, bool (*shouldStop)(void* ctx), void* ctx);

  Error load(const std::string& path, uint16_t abiVersion);
  // The module's entry function, to be cast to the type of its interface. Null before a successful load().
  void* entryPoint() const { return entry; }

 private:
  HalMemory::PsramBuffer image;
  void* entry = nullptr;
};

#endif
