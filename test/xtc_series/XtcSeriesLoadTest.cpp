#include <gtest/gtest.h>

#include <cstdlib>
#include <cstring>

#include "XtcSeries.h"

// The linker wraps malloc/free for this binary (--wrap in CMakeLists.txt).
// While tracking, malloc allocations of at least 16 KiB are counted (the
// buildIndex scratch is the only one; operator new[] pools are not), and a second
// concurrent large request is rejected and counted, so holding two index
// tables at once fails loudly instead of merely peaking. A fixed array
// tracks pointers because the wrappers must not allocate.
extern "C" {
void* __real_malloc(size_t);
void __real_free(void*);
}

namespace {

constexpr size_t LARGE_ALLOCATION = 16 * 1024;
struct AllocationSlot {
  void* ptr = nullptr;
  size_t bytes = 0;
};
AllocationSlot g_slots[64];
bool g_tracking = false;
int g_liveLarge = 0;
int g_peakLiveLarge = 0;
int g_rejectedLarge = 0;

void trackAllocation(void* ptr, const size_t bytes) {
  if (!ptr || bytes < LARGE_ALLOCATION) return;
  for (auto& slot : g_slots) {
    if (!slot.ptr) {
      slot.ptr = ptr;
      slot.bytes = bytes;
      ++g_liveLarge;
      if (g_liveLarge > g_peakLiveLarge) g_peakLiveLarge = g_liveLarge;
      return;
    }
  }
}

void trackRelease(void* ptr) {
  if (!ptr) return;
  for (auto& slot : g_slots) {
    if (slot.ptr == ptr) {
      slot = AllocationSlot{};
      --g_liveLarge;
      return;
    }
  }
}

// Restores the unwrapped allocator on every exit path, failed ASSERTs included.
struct LargeAllocationTracking {
  LargeAllocationTracking() {
    memset(g_slots, 0, sizeof(g_slots));
    g_liveLarge = 0;
    g_peakLiveLarge = 0;
    g_rejectedLarge = 0;
    g_tracking = true;
  }
  ~LargeAllocationTracking() { g_tracking = false; }
  LargeAllocationTracking(const LargeAllocationTracking&) = delete;
  LargeAllocationTracking& operator=(const LargeAllocationTracking&) = delete;
};

void seedSeriesFolder() {
  Storage.clear();
  Storage.putFile("/series/series.idx", "XSERIES 1\n");
  Storage.putFile("/series/ch10.xtch", "");
  Storage.putFile("/series/ch2.xtch", "");
}

}  // namespace

extern "C" void* __wrap_malloc(const size_t bytes) {
  if (g_tracking && bytes >= LARGE_ALLOCATION && g_liveLarge >= 1) {
    ++g_rejectedLarge;
    return nullptr;
  }
  void* ptr = __real_malloc(bytes);
  if (g_tracking) trackAllocation(ptr, bytes);
  return ptr;
}

extern "C" void __wrap_free(void* ptr) {
  if (g_tracking) trackRelease(ptr);
  __real_free(ptr);
}

TEST(XtcSeriesLoad, HeaderOnlyFallbackNeverHoldsTwoIndexTables) {
  seedSeriesFolder();
  LargeAllocationTracking tracking;
  {
    XtcSeries series("/series/series.idx", "/cache");
    ASSERT_TRUE(series.load());
    // The header-only table is released before the fallback list is written
    // and re-indexed: one table live at a time, none ever rejected.
    EXPECT_EQ(g_peakLiveLarge, 1);
    EXPECT_EQ(g_rejectedLarge, 0);
    EXPECT_EQ(g_liveLarge, 1);
    ASSERT_EQ(series.chapterCount(), 2u);
    XtcSeries::Entry entry;
    ASSERT_TRUE(series.readEntry(0, entry));
    EXPECT_STREQ(entry.file, "ch2.xtch");
    ASSERT_TRUE(series.readEntry(1, entry));
    EXPECT_STREQ(entry.file, "ch10.xtch");
  }
  // The tracking scope outlives the series, so its destructor free is
  // counted and the ledger returns to zero.
  EXPECT_EQ(g_liveLarge, 0);
  EXPECT_EQ(g_peakLiveLarge, 1);
  EXPECT_EQ(g_rejectedLarge, 0);
}

TEST(XtcSeriesLoad, FullIndexLoadsWithOneIndexTable) {
  Storage.clear();
  Storage.putFile("/series/series.idx", "XSERIES 1\nb.xtch\t3\tB\na.xtch\t0\tA\n");
  Storage.putFile("/series/a.xtch", "");
  Storage.putFile("/series/b.xtch", "");
  LargeAllocationTracking tracking;
  {
    XtcSeries series("/series/series.idx", "/cache");
    ASSERT_TRUE(series.load());
    EXPECT_EQ(g_peakLiveLarge, 1);
    EXPECT_EQ(g_rejectedLarge, 0);
    EXPECT_EQ(g_liveLarge, 1);
    ASSERT_EQ(series.chapterCount(), 2u);
    XtcSeries::Entry entry;
    ASSERT_TRUE(series.readEntry(0, entry));
    EXPECT_STREQ(entry.file, "b.xtch");
  }
  EXPECT_EQ(g_liveLarge, 0);
  EXPECT_EQ(g_peakLiveLarge, 1);
  EXPECT_EQ(g_rejectedLarge, 0);
}
