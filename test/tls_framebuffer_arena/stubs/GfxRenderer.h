#pragma once

#include <BuildScratch.h>

#include <cstddef>
#include <cstdint>
#include <memory>

// Only the loan: lends a test-owned "framebuffer" through buildscratch, as the
// real GfxRenderer does.
class GfxRenderer {
 public:
  GfxRenderer(uint8_t* frame, const size_t size) : frame_(frame), size_(size) {}

  class FrameBufferLoan {
   public:
    explicit FrameBufferLoan(GfxRenderer& renderer) : renderer_(renderer) {
      buildscratch::lend(renderer_.frame_, renderer_.size_);
    }
    ~FrameBufferLoan() { buildscratch::reclaim(); }
    FrameBufferLoan(const FrameBufferLoan&) = delete;
    FrameBufferLoan& operator=(const FrameBufferLoan&) = delete;

   private:
    GfxRenderer& renderer_;
  };

 private:
  uint8_t* frame_;
  size_t size_;
};
