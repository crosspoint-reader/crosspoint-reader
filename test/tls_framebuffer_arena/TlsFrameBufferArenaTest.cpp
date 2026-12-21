#include <BuildScratch.h>
#include <freertos/task.h>
#include <gtest/gtest.h>
#include <multi_heap.h>
#include <wolfssl/ssl.h>

#include <cstdint>
#include <cstring>
#include <memory>

#include "TlsFrameBufferArena.h"

namespace {

constexpr size_t FRAME_SIZE = 48000;  // 800 x 480 / 8, as on an X4
alignas(4) uint8_t frameStorage[FRAME_SIZE + 4];

const TaskHandle_t BORROWER = reinterpret_cast<TaskHandle_t>(1);
const TaskHandle_t OTHER_TASK = reinterpret_cast<TaskHandle_t>(2);

bool inFrame(const void* p, const uint8_t* frame = frameStorage, const size_t size = FRAME_SIZE) {
  const auto* b = static_cast<const uint8_t*>(p);
  return b >= frame && b < frame + size;
}

// An arena lent by BORROWER. The test body then runs as another task, so that
// gtest's own allocations stay on the system heap: memory left in the arena
// would be freed later as pixels.
class LentArena {
 public:
  explicit LentArena(uint8_t* frame = frameStorage, const size_t size = FRAME_SIZE) : renderer(frame, size) {
    testCurrentTask = BORROWER;
    arena = std::make_unique<TlsFrameBufferArena>(renderer);
    testCurrentTask = OTHER_TASK;
  }
  ~LentArena() {
    testCurrentTask = BORROWER;
    arena.reset();
  }
  bool active() const { return arena->active(); }

 private:
  GfxRenderer renderer;
  std::unique_ptr<TlsFrameBufferArena> arena;
};

size_t blocksInArena() {
  multi_heap_info_t info{};
  multi_heap_get_info(&testHeap, &info);
  return info.allocated_blocks;
}

class TlsFrameBufferArenaTest : public ::testing::Test {
 protected:
  void TearDown() override { testCurrentTask = BORROWER; }
};

TEST_F(TlsFrameBufferArenaTest, WolfSslAllocatesFromTheFramebufferWhileLent) {
  LentArena lent;
  ASSERT_TRUE(lent.active());
  ASSERT_NE(testWolfMalloc, nullptr);
  void* p = testWolfMalloc(1024);
  EXPECT_TRUE(inFrame(p));
  EXPECT_EQ(blocksInArena(), 1u);
  testWolfFree(p);
  EXPECT_EQ(blocksInArena(), 0u);
}

TEST_F(TlsFrameBufferArenaTest, PoolIsWordAlignedInsideAnOddFramebuffer) {
  uint8_t* const odd = frameStorage + 1;
  LentArena lent(odd, FRAME_SIZE);
  ASSERT_TRUE(lent.active());
  EXPECT_EQ(testRegisteredAddress % 4, 0u);
  EXPECT_EQ(testRegisteredSize % 4, 0u);
  EXPECT_GE(testRegisteredAddress, reinterpret_cast<uintptr_t>(odd));
  EXPECT_LE(testRegisteredAddress + testRegisteredSize, reinterpret_cast<uintptr_t>(odd + FRAME_SIZE));
}

TEST_F(TlsFrameBufferArenaTest, WhatDoesNotFitGoesToTheSystemHeap) {
  LentArena lent;
  ASSERT_TRUE(lent.active());
  void* big = testWolfMalloc(FRAME_SIZE * 2);
  ASSERT_NE(big, nullptr);
  EXPECT_FALSE(inFrame(big));
  EXPECT_EQ(blocksInArena(), 0u);
  testWolfFree(big);  // goes to free(), not to the arena
}

TEST_F(TlsFrameBufferArenaTest, ReallocMovesAFullArenaBlockToTheSystemHeapWithItsBytes) {
  LentArena lent;
  ASSERT_TRUE(lent.active());
  auto* p = static_cast<uint8_t*>(testWolfMalloc(64));
  ASSERT_TRUE(inFrame(p));
  for (int i = 0; i < 64; i++) p[i] = static_cast<uint8_t>(i);
  auto* grown = static_cast<uint8_t*>(testWolfRealloc(p, FRAME_SIZE * 2));
  ASSERT_NE(grown, nullptr);
  EXPECT_FALSE(inFrame(grown));
  for (int i = 0; i < 64; i++) EXPECT_EQ(grown[i], i);
  EXPECT_EQ(blocksInArena(), 0u);  // the old block was given back
  testWolfFree(grown);
}

TEST_F(TlsFrameBufferArenaTest, ReallocGrowsInsideTheArenaWhenItFits) {
  LentArena lent;
  ASSERT_TRUE(lent.active());
  auto* p = static_cast<uint8_t*>(testWolfMalloc(16));
  memset(p, 0xA5, 16);
  auto* grown = static_cast<uint8_t*>(testWolfRealloc(p, 4096));
  ASSERT_TRUE(inFrame(grown));
  for (int i = 0; i < 16; i++) EXPECT_EQ(grown[i], 0xA5);
  EXPECT_EQ(blocksInArena(), 1u);
  testWolfFree(grown);
}

TEST_F(TlsFrameBufferArenaTest, ReallocOfASystemHeapBlockStaysOnTheSystemHeap) {
  void* p = malloc(32);
  LentArena lent;
  ASSERT_TRUE(lent.active());
  void* grown = testWolfRealloc(p, 64);
  ASSERT_NE(grown, nullptr);
  EXPECT_FALSE(inFrame(grown));
  EXPECT_EQ(blocksInArena(), 0u);
  testWolfFree(grown);
}

TEST_F(TlsFrameBufferArenaTest, ReallocOfNullAllocatesAndToZeroFreesInTheArena) {
  LentArena lent;
  ASSERT_TRUE(lent.active());
  void* p = testWolfRealloc(nullptr, 128);
  EXPECT_TRUE(inFrame(p));
  EXPECT_EQ(testWolfRealloc(p, 0), nullptr);
  EXPECT_EQ(blocksInArena(), 0u);
}

TEST_F(TlsFrameBufferArenaTest, OperatorNewUsesTheArenaOnlyForTheBorrowingTask) {
  LentArena lent;
  ASSERT_TRUE(lent.active());

  // Called directly: a new-expression whose memory is never used may be
  // left out by the compiler, and the allocator with it.
  testCurrentTask = BORROWER;
  void* mine = ::operator new(64);
  testCurrentTask = OTHER_TASK;
  void* theirs = ::operator new(64);

  EXPECT_TRUE(inFrame(mine));
  EXPECT_FALSE(inFrame(theirs));
  EXPECT_EQ(blocksInArena(), 1u);
  ::operator delete(mine);  // finds the arena from any task
  ::operator delete(theirs);
  EXPECT_EQ(blocksInArena(), 0u);
}

TEST_F(TlsFrameBufferArenaTest, WithoutAnArenaEverythingIsOnTheSystemHeap) {
  {
    LentArena lent;  // installs the hooks
  }
  testCurrentTask = BORROWER;
  void* p = testWolfMalloc(256);
  void* q = ::operator new(256);
  EXPECT_FALSE(inFrame(p));
  EXPECT_FALSE(inFrame(q));
  testWolfFree(p);
  ::operator delete(q);
}

TEST_F(TlsFrameBufferArenaTest, NoArenaWhenTheFramebufferIsAlreadyClaimed) {
  GfxRenderer renderer(frameStorage, FRAME_SIZE);
  GfxRenderer::FrameBufferLoan loan(renderer);
  uint8_t* const taken = buildscratch::claim(1);
  ASSERT_NE(taken, nullptr);
  {
    // A second loan of the same block is ignored by buildscratch, and the
    // block is claimed: the arena must stand aside.
    GfxRenderer other(frameStorage, FRAME_SIZE);
    TlsFrameBufferArena arena(other);
    EXPECT_FALSE(arena.active());
    void* p = testWolfMalloc(64);
    EXPECT_FALSE(inFrame(p));
    testWolfFree(p);
  }
  buildscratch::release(taken);
}

TEST_F(TlsFrameBufferArenaTest, TheFramebufferIsGivenBackForTheNextLoan) {
  {
    LentArena lent;
    ASSERT_TRUE(lent.active());
  }
  {
    LentArena again;
    EXPECT_TRUE(again.active());
  }
  GfxRenderer renderer(frameStorage, FRAME_SIZE);
  GfxRenderer::FrameBufferLoan loan(renderer);
  uint8_t* const block = buildscratch::claim(1);
  EXPECT_EQ(block, frameStorage);
  buildscratch::release(block);
}

TEST_F(TlsFrameBufferArenaTest, WolfSslIsSetUpOnceAcrossArenas) {
  {
    LentArena first;
  }
  {
    LentArena second;
  }
  EXPECT_EQ(testWolfInitCalls, 1);
}

}  // namespace
