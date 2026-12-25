#include "Runtime.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>

namespace {

// Small allocations come from pools, because a book parser makes many thousands of them.
// Each is preceded by its size in 8-byte words; a large one by its Block, which ends in 0 instead.
struct Block {
  Block* previous;
  Block* next;
  size_t bytes;
  size_t zero;
};
static_assert(sizeof(Block) % 8 == 0);
constexpr size_t MAX_SMALL = 256;
constexpr size_t POOL_BYTES = 8192;

const CpmHost* host = nullptr;
CpmSource bookSource{};
CpmStore bookStore{};
bool hasStore = false;
Block* blocks = nullptr;
size_t* freeSmall[MAX_SMALL / 8 + 2];  // by size in 8-byte words
jmp_buf callExit;
bool inCall = false;
bool broken = false;
CpmStatus exitStatus = CPM_OK;
const CpmWriter* writer = nullptr;
char outBuffer[4096];
size_t outSize = 0;
bool outStopped = false;

[[noreturn]] void leave(CpmStatus status) {
  exitStatus = status;
  if (!inCall) {
    while (true) {
    }
  }
  longjmp(callExit, 1);
}

void flushOutput() {
  const size_t bytes = outSize;
  outSize = 0;
  if (bytes && !outStopped) outStopped = !writer->write(writer->ctx, outBuffer, bytes);
}

#ifdef CPM_OWN_HEAP
uint8_t* pool = nullptr;
size_t poolLeft = 0;

void* allocateLarge(size_t bytes) {
  if (bytes > SIZE_MAX - sizeof(Block)) cpm::fail(CPM_NO_MEMORY, "allocation size");
  auto* block = static_cast<Block*>(host->alloc(sizeof(Block) + bytes));
  if (!block) {
    cpm::logf("out of memory for %u bytes", static_cast<unsigned>(bytes));
    leave(CPM_NO_MEMORY);
  }
  *block = {nullptr, blocks, bytes, 0};
  if (blocks) blocks->previous = block;
  blocks = block;
  return block + 1;
}

void* allocate(size_t bytes) {
  if (bytes > MAX_SMALL) return allocateLarge(bytes);
  if (bytes < sizeof(size_t*)) bytes = sizeof(size_t*);  // room for the link in the free list
  const size_t slot = (bytes + sizeof(size_t) + 7) / 8;
  if (size_t* item = freeSmall[slot]) {
    freeSmall[slot] = *reinterpret_cast<size_t**>(item);
    return item;
  }
  if (poolLeft < slot * 8) {
    pool = static_cast<uint8_t*>(allocateLarge(POOL_BYTES)) + 8 - sizeof(size_t);  // results aligned like large ones
    poolLeft = POOL_BYTES - 8;
  }
  auto* item = reinterpret_cast<size_t*>(pool);
  pool += slot * 8;
  poolLeft -= slot * 8;
  *item = slot;
  return item + 1;
}

// How much fits into an allocation.
size_t allocatedBytes(const void* pointer) {
  const size_t slot = static_cast<const size_t*>(pointer)[-1];
  return slot ? slot * 8 - sizeof(size_t) : (static_cast<const Block*>(pointer) - 1)->bytes;
}
#endif

void release(void* pointer) {
  if (!pointer) return;
  if (const size_t slot = static_cast<size_t*>(pointer)[-1]) {
    *static_cast<size_t**>(pointer) = freeSmall[slot];
    freeSmall[slot] = static_cast<size_t*>(pointer);
    return;
  }
  Block* block = static_cast<Block*>(pointer) - 1;
  if (block->previous) {
    block->previous->next = block->next;
  } else {
    blocks = block->next;
  }
  if (block->next) block->next->previous = block->previous;
  host->release(block);
}

// A failed call can leave the format's state half updated, so the book stays closed after one.
template <typename Call>
CpmStatus guarded(Call&& call) {
  if (broken) return CPM_DAMAGED;
  exitStatus = CPM_OK;
  inCall = true;
  if (setjmp(callExit) == 0) {
    exitStatus = call();
  } else {
    broken = true;
  }
  inCall = false;
  return exitStatus;
}

CpmStatus moduleOpen(const CpmSource* source, const CpmStore* store) {
  bookSource = *source;
  hasStore = store != nullptr;
  if (store) bookStore = *store;
  return guarded([] { return cpmFormat.open(); });
}

CpmStatus moduleDescribe(const CpmBookSink* sink) {
  if (!cpmFormat.describe) return CPM_UNSUPPORTED;
  return guarded([sink] { return cpmFormat.describe(*sink); });
}

CpmStatus moduleReadItem(const char* href, const CpmWriter* out) {
  if (!cpmFormat.readItem) return CPM_UNSUPPORTED;
  writer = out;
  outSize = 0;
  outStopped = false;
  return guarded([href] {
    const CpmStatus status = cpmFormat.readItem(href);
    if (status == CPM_OK) flushOutput();
    return status;
  });
}

CpmStatus modulePageCount(uint32_t* count) {
  if (!cpmFormat.pageCount) return CPM_UNSUPPORTED;
  return guarded([count] { return cpmFormat.pageCount(*count); });
}

CpmStatus modulePageInfo(uint32_t page, CpmPageInfo* info) {
  if (!cpmFormat.pageInfo) return CPM_UNSUPPORTED;
  return guarded([page, info] { return cpmFormat.pageInfo(page, *info); });
}

CpmStatus moduleRenderPage(const CpmPageRequest* request) {
  if (!cpmFormat.renderPage) return CPM_UNSUPPORTED;
  return guarded([request] { return cpmFormat.renderPage(*request); });
}

void moduleShutdown() {
  while (blocks) release(blocks + 1);
}

const CpmModule moduleTable = {CPM_ABI_VERSION, moduleOpen,     moduleDescribe,   moduleReadItem,
                               modulePageCount, modulePageInfo, moduleRenderPage, moduleShutdown};

}  // namespace

namespace cpm {

const CpmSource& source() { return bookSource; }
const CpmStore* store() { return hasStore ? &bookStore : nullptr; }

void fail(CpmStatus status, const char* reason) {
  host->log(reason);
  leave(status);
}

void poll() {
  if (host->shouldStop(host->ctx)) fail(CPM_STOPPED, "stopped by the firmware");
}

bool stopped() { return outStopped; }

void readSource(uint32_t offset, void* out, uint32_t bytes) {
  poll();
  if (offset > bookSource.size || bytes > bookSource.size - offset) fail(CPM_DAMAGED, "read past the end of the file");
  auto* target = static_cast<uint8_t*>(out);
  while (bytes) {
    const int32_t got = bookSource.readAt(bookSource.ctx, offset, target, bytes);
    if (got <= 0) fail(CPM_IO_ERROR, "read error");
    offset += got;
    target += got;
    bytes -= got;
  }
}

void put(const char* data, size_t bytes) {
  while (bytes) {
    const size_t part = bytes < sizeof(outBuffer) - outSize ? bytes : sizeof(outBuffer) - outSize;
    memcpy(outBuffer + outSize, data, part);
    outSize += part;
    data += part;
    bytes -= part;
    if (outSize == sizeof(outBuffer)) flushOutput();
  }
}

void putEscaped(const char* text, size_t bytes) {
  for (size_t i = 0; i < bytes; i++) {
    switch (text[i]) {
      case '&':
        put("&amp;");
        break;
      case '<':
        put("&lt;");
        break;
      case '>':
        put("&gt;");
        break;
      case '"':
        put("&quot;");
        break;
      default:
        put(text + i, 1);
    }
  }
}

void logf(const char* format, ...) {
  char message[160];
  va_list args;
  va_start(args, format);
  vsnprintf(message, sizeof(message), format, args);
  va_end(args);
  host->log(message);
}

void Text::addNumber(uint32_t value) {
  char digits[12];
  snprintf(digits, sizeof(digits), "%lu", static_cast<unsigned long>(value));
  add(digits);
}

void Text::addUtf8(uint32_t cp) {
  const bool allowed = cp == '\t' || cp == '\n' || cp == '\r' || (cp >= 0x20 && cp < 0xD800) ||
                       (cp >= 0xE000 && cp < 0xFFFE) || (cp >= 0x10000 && cp <= 0x10FFFF);
  if (!allowed) cp = 0xFFFD;
  if (cp < 0x80) {
    add(static_cast<char>(cp));
  } else if (cp < 0x800) {
    add(static_cast<char>(0xC0 | cp >> 6));
    add(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    add(static_cast<char>(0xE0 | cp >> 12));
    add(static_cast<char>(0x80 | (cp >> 6 & 0x3F)));
    add(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    add(static_cast<char>(0xF0 | cp >> 18));
    add(static_cast<char>(0x80 | (cp >> 12 & 0x3F)));
    add(static_cast<char>(0x80 | (cp >> 6 & 0x3F)));
    add(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

void cleanUtf8(const char* text, size_t bytes, Text& out) {
  out.reserve(out.size + bytes + 1);
  const auto* at = reinterpret_cast<const uint8_t*>(text);
  const auto* end = at + bytes;
  if (bytes >= 3 && at[0] == 0xEF && at[1] == 0xBB && at[2] == 0xBF) at += 3;
  while (at < end) {
    const uint8_t lead = *at++;
    if (lead < 0x80) {
      out.add(static_cast<char>(lead < 0x20 && lead != '\t' && lead != '\n' && lead != '\r' ? ' ' : lead));
      continue;
    }
    const int extra = lead >= 0xF0 && lead < 0xF5 ? 3 : lead >= 0xE0 && lead < 0xF0 ? 2 : lead >= 0xC2 && lead < 0xE0;
    uint32_t cp = lead & (0x3F >> extra);
    int got = 0;
    while (got < extra && at + got < end && (at[got] & 0xC0) == 0x80) cp = cp << 6 | (at[got++] & 0x3F);
    const bool valid = extra > 0 && got == extra && cp >= (extra == 1 ? 0x80u : extra == 2 ? 0x800u : 0x10000u);
    out.addUtf8(valid ? cp : 0xFFFD);
    at += got;
  }
}

char* copyText(const char* text, size_t bytes) {
  auto* copy = static_cast<char*>(malloc(bytes + 1));
  memcpy(copy, text, bytes);
  copy[bytes] = '\0';
  return copy;
}

}  // namespace cpm

extern "C" {

#ifdef CPM_OWN_HEAP
// The module's own C library allocates through these.
void* malloc(size_t bytes) { return allocate(bytes); }
void free(void* pointer) { release(pointer); }
void* calloc(size_t count, size_t bytes) {
  size_t total;
  if (__builtin_mul_overflow(count, bytes, &total)) cpm::fail(CPM_NO_MEMORY, "allocation size");
  return memset(allocate(total), 0, total);
}
void* realloc(void* pointer, size_t bytes) {
  if (!pointer) return allocate(bytes);
  const size_t old = allocatedBytes(pointer);
  if (bytes <= old && bytes >= old / 2) return pointer;
  void* moved = allocate(bytes);
  memcpy(moved, pointer, old < bytes ? old : bytes);
  release(pointer);
  return moved;
}
void abort(void) { cpm::fail(CPM_DAMAGED, "aborted"); }
#endif

#ifdef CPM_DEVICE
extern void (*__init_array_start[])(void);
extern void (*__init_array_end[])(void);
#endif

__attribute__((used, visibility("default"), section(".text.cpmEntry")))
const CpmModule* cpmEntry(const CpmHost* hostApi) {
  if (hostApi->abiVersion != CPM_ABI_VERSION) return nullptr;
  host = hostApi;
#ifdef CPM_DEVICE
  for (auto init = __init_array_start; init != __init_array_end; ++init) (*init)();
#endif
  return &moduleTable;
}
}
