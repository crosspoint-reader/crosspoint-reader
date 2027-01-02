#pragma once

#include <GfxRenderer.h>

#include <cstddef>
#include <cstdint>

// Lends the framebuffer to wolfSSL and the HTTP client for one blocking
// network call.
//
// A TLS session (session object, record buffers, certificate and bignum
// temporaries) needs tens of KB. On a board without PSRAM a screen that holds a
// large block of its own cannot spare that, while the framebuffer sits idle:
// the panel keeps its image without it. This registers a heap over the
// framebuffer and routes wolfSSL's allocations and the calling task's operator
// new there, so the system heap is left to Wi-Fi and lwIP. What does not fit
// falls back to the system heap.
//
// The caller holds the RenderLock for the object's whole life and draws
// nothing in it. Every TLS session and every C++ object allocated inside it must
// also end inside it: memory left in the arena becomes pixels. Afterwards the
// framebuffer is white, so the caller redraws the full screen or puts its own
// copy back.
//
// Boards with PSRAM have room for TLS: there this does nothing and leaves the
// framebuffer alone.
class TlsFrameBufferArena {
 public:
  explicit TlsFrameBufferArena(GfxRenderer& renderer);
  ~TlsFrameBufferArena();
  TlsFrameBufferArena(const TlsFrameBufferArena&) = delete;
  TlsFrameBufferArena& operator=(const TlsFrameBufferArena&) = delete;

  // False when wolfSSL is on the system heap as usual.
  bool active() const { return block != nullptr; }

 private:
#ifndef BOARD_HAS_PSRAM
  GfxRenderer::FrameBufferLoan loan;
#endif
  uint8_t* block = nullptr;
};
