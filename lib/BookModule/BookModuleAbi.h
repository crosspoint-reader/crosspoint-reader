#pragma once

// Contract between the firmware and a book-format module (docs/book-modules.md).
// Plain C, shared by both sides. Any incompatible change must bump CPM_ABI_VERSION.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CPM_FILE_MAGIC 0x464D5043u  // "CPMF"
#define CPM_ABI_VERSION 2u
#define CPM_ARCH_ESP32S3 1u
#define CPM_ARCH_ESP32S31 2u
#define CPM_IMAGE_ALIGNMENT 4096u      // RISC-V code splits an address into its upper 20 and its lower 12 bits
#define CPM_MAX_MEMORY_BYTES 3145728u  // of a loaded module, without its allocations

// Start of a .cpm file. The image follows, then relocCount image offsets (uint32_t).
// Each offset names a word that holds a link-time address, or an instruction with the upper bits of one, which
// need not be aligned to 4 bytes. The loader adds the load delta, a multiple of CPM_IMAGE_ALIGNMENT, to it.
typedef struct CpmFileHeader {
  uint32_t magic;
  uint16_t abiVersion;
  uint16_t arch;
  uint32_t linkBase;     // data-bus address the image was linked at
  uint32_t imageBytes;   // bytes stored in the file
  uint32_t memoryBytes;  // imageBytes plus zero-filled data
  uint32_t entryOffset;
  uint32_t relocCount;
  uint32_t crc32;    // of the image and the relocation list
  char name[16];     // zero-terminated
  char version[16];  // zero-terminated; a change invalidates cached books
} CpmFileHeader;

typedef enum CpmStatus {
  CPM_OK = 0,
  CPM_UNSUPPORTED,  // valid file, but it uses something the module cannot read
  CPM_DAMAGED,
  CPM_PROTECTED,  // DRM or a password
  CPM_NO_MEMORY,
  CPM_IO_ERROR,
  CPM_NOT_FOUND,
  CPM_STOPPED,  // shouldStop() ended the call
} CpmStatus;

typedef struct CpmHost {
  uint32_t abiVersion;
  void* (*alloc)(size_t bytes);  // null when PSRAM is exhausted
  void (*release)(void* block);
  void (*log)(const char* message);
  // Asked regularly during long work. After true the module ends the call with CPM_STOPPED.
  bool (*shouldStop)(void* ctx);
  void* ctx;
} CpmHost;

typedef struct CpmSource {
  void* ctx;
  const char* title;  // file name without extension
  uint32_t size;
  // Bytes read, 0 at the end, negative on an I/O error.
  int32_t (*readAt)(void* ctx, uint32_t offset, void* out, uint32_t bytes);
} CpmSource;

// False from write() stops the item early; the call still succeeds.
typedef struct CpmWriter {
  void* ctx;
  bool (*write)(void* ctx, const void* data, uint32_t bytes);
} CpmWriter;

// One private blob per book, so a module does not index the source again on every open.
typedef struct CpmStore {
  void* ctx;
  uint32_t (*load)(void* ctx, uint32_t offset, void* out, uint32_t bytes);  // bytes read
  bool (*save)(void* ctx, const void* data, uint32_t bytes);
} CpmStore;

// CPM_STYLESHEET_HREF may be reported more than once.
typedef enum CpmMetadata { CPM_TITLE, CPM_AUTHOR, CPM_LANGUAGE, CPM_COVER_HREF, CPM_STYLESHEET_HREF } CpmMetadata;

// All spine items must be reported before the first table-of-contents entry.
typedef struct CpmBookSink {
  void* ctx;
  void (*metadata)(void* ctx, CpmMetadata key, const char* value);
  void (*spine)(void* ctx, const char* href, uint32_t bytes);
  void (*toc)(void* ctx, const char* title, const char* href, const char* anchor, uint8_t level);
} CpmBookSink;

typedef struct CpmPageInfo {
  float width;  // points, after the page's own rotation
  float height;
  // Bounds of the visible marks, for cropping blank margins.
  float contentX, contentY, contentWidth, contentHeight;
  uint32_t hasLinks;  // 1 when findLink() can find something
} CpmPageInfo;

// Renders the page area starting at (x, y), in pixels of the scaled page, into an 8-bit gray buffer.
typedef struct CpmPageRequest {
  uint32_t page;
  float scale;  // pixels per point
  int32_t x, y;
  uint32_t width, height;
  uint8_t* gray;  // width * height bytes, 0 = black
} CpmPageRequest;

// A loaded module serves one book. Calls that a format does not provide return CPM_UNSUPPORTED.
typedef struct CpmModule {
  uint32_t abiVersion;
  CpmStatus (*open)(const CpmSource* source, const CpmStore* store);
  CpmStatus (*describe)(const CpmBookSink* sink);
  CpmStatus (*readItem)(const char* href, const CpmWriter* out);  // XHTML or an image file
  CpmStatus (*pageCount)(uint32_t* count);
  CpmStatus (*pageInfo)(uint32_t page, CpmPageInfo* info);
  CpmStatus (*renderPage)(const CpmPageRequest* request);
  // Page that a link at this point leads to, in points from the top left corner. CPM_NOT_FOUND without such a link.
  CpmStatus (*findLink)(uint32_t page, float x, float y, uint32_t* target);
  void (*shutdown)(void);  // releases every allocation; needs little stack
} CpmModule;

typedef const CpmModule* (*CpmEntry)(const CpmHost* host);

#ifdef __cplusplus
}
#endif
