#pragma once

#include "BookModuleSupport.h"

#if CROSSPOINT_BOOK_MODULES

#include <HalStorage.h>
#include <Print.h>

#include <memory>
#include <string>
#include <string_view>

#include "BookModuleAbi.h"

// Parser code for one book format, loaded from the SD card into PSRAM and run there.
// One instance serves one open book, one call at a time. Calls block and run on a short-lived worker
// task with its own PSRAM stack, because parsers need more than callers have.
// After an error the instance is of no more use: open the book again.
class BookModule {
 public:
  enum class Error : uint8_t { None, Missing, Incompatible, OutOfMemory, Protected, Unsupported, Damaged, ReadError };

  // The module that reads this file type, or null when the firmware reads it itself.
  static const char* nameFor(std::string_view bookPath);
  // Path of the installed module file; empty when it is not on the card.
  static std::string findFile(const char* name);
  // Name and version of the installed module, stored with each cached book. False when there is no usable module.
  static bool readSignature(const char* name, std::string& signature);

  static std::unique_ptr<BookModule> open(const std::string& bookPath, const std::string& cachePath, Error& error);
  ~BookModule();
  BookModule(const BookModule&) = delete;
  BookModule& operator=(const BookModule&) = delete;

  Error describe(const CpmBookSink& sink);
  // found is false when the book has no such item. A short write ends the item early and is not an error.
  Error readItem(const char* href, Print& out, bool& found, bool& stopped);
  Error pageCount(uint32_t& count);
  Error pageInfo(uint32_t page, CpmPageInfo& info);
  Error renderPage(const CpmPageRequest& request);
  // Page that a link leads to. The point is in page points from the top left corner. False when there is no link.
  Error findLink(uint32_t page, float x, float y, uint32_t& target, bool& found);

 private:
  explicit BookModule(std::string cachePath);
  Error loadImage(const std::string& modulePath);
  Error openBook(const std::string& bookPath);

  // The reader cannot react during a call, so a file that keeps a module busy for longer is given up.
  static constexpr uint32_t CALL_LIMIT_MS = 60 * 1000;
  // Opening reads the whole file the first time, to index it.
  static constexpr uint32_t OPEN_LIMIT_MS = 5 * 60 * 1000;

  using Call = CpmStatus (*)(BookModule& module, void* args);
  Error run(Call call, void* args, uint32_t limitMs = CALL_LIMIT_MS);

  std::string cachePath;
  HalFile book;
  HalFile index;
  CpmSource source{};
  std::string title;
  void* image = nullptr;
  CpmEntry entry = nullptr;
  const CpmModule* module = nullptr;
  CpmHost host;
  uint32_t callStart = 0;
  uint32_t callLimit = 0;
};

#endif
