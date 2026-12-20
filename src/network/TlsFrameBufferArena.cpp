#include "TlsFrameBufferArena.h"

#ifdef BOARD_HAS_PSRAM

TlsFrameBufferArena::TlsFrameBufferArena(GfxRenderer&) {}
TlsFrameBufferArena::~TlsFrameBufferArena() = default;

#else

#include <BuildScratch.h>
#include <Logging.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <multi_heap.h>
#include <wolfssl/ssl.h>
#include <wolfssl/wolfcrypt/memory.h>

#include <cstdlib>
#include <cstring>
#include <new>

namespace {
// The arena wolfSSL's allocator uses, null while none is lent. One at a time:
// the framebuffer is lent under the RenderLock.
multi_heap_handle_t arena = nullptr;
const uint8_t* arenaBegin = nullptr;
const uint8_t* arenaEnd = nullptr;
TaskHandle_t arenaTask = nullptr;  // who borrowed it

bool inArena(const void* p) { return p && arena && p >= arenaBegin && p < arenaEnd; }

void* tlsMalloc(const size_t size) {
  if (arena) {
    if (void* p = multi_heap_malloc(arena, size)) return p;
  }
  return malloc(size);
}

void tlsFree(void* p) {
  if (inArena(p)) {
    multi_heap_free(arena, p);
  } else {
    free(p);
  }
}

void* tlsRealloc(void* p, const size_t size) {
  if (!p) return tlsMalloc(size);
  if (!inArena(p)) return realloc(p, size);
  void* grown = multi_heap_realloc(arena, p, size);
  if (grown || size == 0) return grown;
  // The arena is full: move the block to the system heap.
  grown = malloc(size);
  if (grown) {
    const size_t oldSize = multi_heap_get_allocated_size(arena, p);
    memcpy(grown, p, oldSize < size ? oldSize : size);
    multi_heap_free(arena, p);
  }
  return grown;
}

// Once, before the first arena. wolfSSL's process-wide state is set up here so
// that it lives on the system heap and not in a framebuffer about to be drawn
// on. The hooks then stay: without an arena they are malloc and free.
bool installHooks() {
  static const bool installed =
      wolfSSL_Init() == WOLFSSL_SUCCESS && wolfSSL_SetAllocators(tlsMalloc, tlsFree, tlsRealloc) == 0;
  return installed;
}
}  // namespace

// The borrowing task's C++ allocations use the arena too. Wi-Fi's receive
// buffers (about 2.4 KB each) need what is left of the system heap: when the HTTP
// client's headers and strings shared it, a lost packet left no room to receive
// it again, and the connection hung until lwIP gave up the packets after it. And
// with the heap that low a growing std::string aborts. Wi-Fi copes with a failed
// allocation, the string does not.
//
// These two are the whole set: new[], nothrow new and sized delete call them.
// Without an arena they are the stock ones.
void* operator new(const size_t size) {
  const size_t bytes = size ? size : 1;
  if (arena && xTaskGetCurrentTaskHandle() == arenaTask) {
    if (void* p = multi_heap_malloc(arena, bytes)) return p;
  }
  if (void* p = malloc(bytes)) return p;
  std::__throw_bad_alloc();
}

void operator delete(void* p) noexcept { tlsFree(p); }

TlsFrameBufferArena::TlsFrameBufferArena(GfxRenderer& renderer) : loan(renderer) {
  if (!installHooks()) {
    LOG_ERR("TLSA", "wolfSSL allocator hooks failed");
    return;
  }
  size_t size = 0;
  uint8_t* const scratch = buildscratch::claim(1, &size);
  if (!scratch) return;
  // multi_heap wants a word-aligned pool.
  const size_t skip = -reinterpret_cast<uintptr_t>(scratch) & 3u;
  const size_t usable = size > skip ? (size - skip) & ~size_t{3} : 0;
  arena = usable ? multi_heap_register(scratch + skip, usable) : nullptr;
  if (!arena) {
    LOG_ERR("TLSA", "No arena in %u bytes", static_cast<unsigned>(size));
    buildscratch::release(scratch);
    return;
  }
  arenaBegin = scratch + skip;
  arenaEnd = arenaBegin + usable;
  arenaTask = xTaskGetCurrentTaskHandle();
  block = scratch;
}

TlsFrameBufferArena::~TlsFrameBufferArena() {
  if (!block) return;
  multi_heap_info_t info{};
  multi_heap_get_info(arena, &info);
  LOG_DBG("TLSA", "Arena low point: %u free", static_cast<unsigned>(info.minimum_free_bytes));
  // A session or object that outlives the arena would later free pixels.
  if (info.allocated_blocks) {
    LOG_ERR("TLSA", "%u blocks left in the arena", static_cast<unsigned>(info.allocated_blocks));
  }
  arena = nullptr;
  arenaBegin = arenaEnd = nullptr;
  arenaTask = nullptr;
  buildscratch::release(block);
}

#endif  // BOARD_HAS_PSRAM
