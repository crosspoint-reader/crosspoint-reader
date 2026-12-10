#include <HalStorage.h>
#include <XtcParser.h>
#include <gtest/gtest.h>

#include <cstring>
#include <limits>
#include <vector>

using namespace xtc;

namespace {

constexpr const char* kPath = "/book.xtc";
constexpr uint16_t kSide = 8;
constexpr uint8_t kFill = 0x55;

// 1-bit pages are row-major ((w+7)/8 * h); 2-bit pages are two column-major planes (w * ceil(h/8) * 2).
size_t bitmapSize(uint32_t pageMagic, uint16_t width, uint16_t height) {
  if (pageMagic == XTH_MAGIC) {
    return static_cast<size_t>(width) * ((static_cast<size_t>(height) + 7) / 8) * 2;
  }
  return ((static_cast<size_t>(width) + 7) / 8) * height;
}

// One page in a book. The table entry may deliberately disagree with the page header.
struct PageSpec {
  uint16_t width;
  uint16_t height;
  uint16_t tableWidth;
  uint16_t tableHeight;
  uint32_t headerDataSize;
  uint32_t tableDataSize;
};

PageSpec pageSpec(uint32_t pageMagic, uint16_t width, uint16_t height) {
  const size_t payload = bitmapSize(pageMagic, width, height);
  return PageSpec{width,
                  height,
                  width,
                  height,
                  static_cast<uint32_t>(payload),
                  static_cast<uint32_t>(sizeof(XtgPageHeader) + payload)};
}

// Book: header, page table, then each page (header + payload) in order.
std::vector<uint8_t> buildBook(uint32_t containerMagic, uint32_t pageMagic, const std::vector<PageSpec>& pages) {
  XtcHeader header{};
  header.magic = containerMagic;
  header.versionMajor = 1;
  header.pageCount = static_cast<uint16_t>(pages.size());
  header.pageTableOffset = sizeof(XtcHeader);
  header.dataOffset = sizeof(XtcHeader) + pages.size() * sizeof(PageTableEntry);

  size_t totalSize = static_cast<size_t>(header.dataOffset);
  for (const PageSpec& page : pages) {
    totalSize += sizeof(XtgPageHeader) + page.headerDataSize;
  }

  std::vector<uint8_t> bytes(totalSize, kFill);
  std::memcpy(bytes.data(), &header, sizeof(header));

  uint64_t pageOffset = header.dataOffset;
  for (size_t i = 0; i < pages.size(); i++) {
    const PageSpec& spec = pages[i];
    PageTableEntry entry{pageOffset, spec.tableDataSize, spec.tableWidth, spec.tableHeight};
    std::memcpy(bytes.data() + header.pageTableOffset + i * sizeof(PageTableEntry), &entry, sizeof(entry));

    XtgPageHeader page{};
    page.magic = pageMagic;
    page.width = spec.width;
    page.height = spec.height;
    page.dataSize = spec.headerDataSize;
    std::memcpy(bytes.data() + pageOffset, &page, sizeof(page));

    pageOffset += sizeof(XtgPageHeader) + spec.headerDataSize;
  }
  return bytes;
}

std::vector<uint8_t> buildBook(uint32_t containerMagic, uint32_t pageMagic) {
  return buildBook(containerMagic, pageMagic, {pageSpec(pageMagic, kSide, kSide)});
}

PageTableEntry* firstEntry(std::vector<uint8_t>& bytes) {
  return reinterpret_cast<PageTableEntry*>(bytes.data() + sizeof(XtcHeader));
}

struct DepthCase {
  const char* name;
  uint32_t containerMagic;
  uint32_t pageMagic;
  uint8_t expectedDepth;
};

class XtcParserDepth : public ::testing::TestWithParam<DepthCase> {};

// Matching files keep working, and mismatched ones (xtctool writes "XTC\0" around
// "XTH\0" pages) follow the bit depth of their pages.
TEST_P(XtcParserDepth, BitDepthFollowsPagesAndPageLoads) {
  const DepthCase& c = GetParam();
  Storage.setFile(kPath, buildBook(c.containerMagic, c.pageMagic));

  XtcParser parser;
  ASSERT_EQ(parser.open(kPath), XtcError::OK);
  EXPECT_EQ(parser.getBitDepth(), c.expectedDepth);

  PageInfo info{};
  ASSERT_TRUE(parser.getPageInfo(0, info));
  EXPECT_EQ(info.bitDepth, c.expectedDepth);

  const size_t expected = bitmapSize(c.pageMagic, kSide, kSide);
  uint8_t buffer[64]{};
  ASSERT_EQ(parser.loadPage(0, buffer, sizeof(buffer)), expected);
  for (size_t i = 0; i < expected; i++) EXPECT_EQ(buffer[i], kFill) << "byte " << i;

  EXPECT_EQ(parser.loadPage(0, buffer, expected - 1), 0u);
  EXPECT_EQ(parser.getLastError(), XtcError::MEMORY_ERROR);

  size_t streamed = 0;
  const XtcError status = parser.loadPageStreaming(
      0,
      [&](const uint8_t* data, size_t size, size_t offset) {
        EXPECT_EQ(offset, streamed);
        for (size_t i = 0; i < size; i++) EXPECT_EQ(data[i], kFill);
        streamed += size;
      },
      3);
  EXPECT_EQ(status, XtcError::OK);
  EXPECT_EQ(streamed, expected);
}

// A mixed-size book: every page reports and loads its own geometry, not the first page's.
TEST_P(XtcParserDepth, SuccessivePagesKeepTheirOwnGeometry) {
  const DepthCase& c = GetParam();
  const PageSpec first = pageSpec(c.pageMagic, 8, 8);
  const PageSpec second = pageSpec(c.pageMagic, 16, 8);
  Storage.setFile(kPath, buildBook(c.containerMagic, c.pageMagic, {first, second}));

  XtcParser parser;
  ASSERT_EQ(parser.open(kPath), XtcError::OK);

  const PageSpec pages[] = {first, second};
  for (uint32_t pageIndex = 0; pageIndex < 2; pageIndex++) {
    const PageSpec& page = pages[pageIndex];
    const size_t expected = bitmapSize(c.pageMagic, page.width, page.height);

    PageInfo info{};
    ASSERT_TRUE(parser.getPageInfo(pageIndex, info)) << "page " << pageIndex;
    EXPECT_EQ(info.width, page.width);
    EXPECT_EQ(info.height, page.height);
    EXPECT_EQ(info.bitDepth, c.expectedDepth);

    std::vector<uint8_t> buffer(expected + 8, 0);
    ASSERT_EQ(parser.loadPage(pageIndex, buffer.data(), buffer.size()), expected) << "page " << pageIndex;
    for (size_t i = 0; i < expected; i++) {
      EXPECT_EQ(buffer[i], kFill) << "page " << pageIndex << " byte " << i;
    }
  }
}

// Payload sizes follow the format's ceiling rules, not byte-aligned page dimensions.
TEST_P(XtcParserDepth, NonByteAlignedGeometryMatchesPayload) {
  const DepthCase& c = GetParam();
  const uint16_t width = 13;
  const uint16_t height = c.expectedDepth == 2 ? 9 : 5;
  Storage.setFile(kPath, buildBook(c.containerMagic, c.pageMagic, {pageSpec(c.pageMagic, width, height)}));

  XtcParser parser;
  ASSERT_EQ(parser.open(kPath), XtcError::OK);

  PageInfo info{};
  ASSERT_TRUE(parser.getPageInfo(0, info));
  EXPECT_EQ(info.width, width);
  EXPECT_EQ(info.height, height);

  const size_t expected = bitmapSize(c.pageMagic, width, height);
  std::vector<uint8_t> buffer(expected, 0);
  ASSERT_EQ(parser.loadPage(0, buffer.data(), buffer.size()), expected);
  for (size_t i = 0; i < expected; i++) EXPECT_EQ(buffer[i], kFill) << "byte " << i;
}

// The table entry must agree with the payload header instead of silently winning or losing.
TEST_P(XtcParserDepth, TableHeaderDimensionMismatchIsRejected) {
  const DepthCase& c = GetParam();
  PageSpec page = pageSpec(c.pageMagic, 16, 8);
  page.tableWidth = 8;
  page.tableHeight = 8;
  Storage.setFile(kPath, buildBook(c.containerMagic, c.pageMagic, {page}));

  XtcParser parser;
  ASSERT_EQ(parser.open(kPath), XtcError::OK);

  PageInfo info{};
  EXPECT_FALSE(parser.getPageInfo(0, info));

  std::vector<uint8_t> buffer(bitmapSize(c.pageMagic, 16, 8), 0);
  EXPECT_EQ(parser.loadPage(0, buffer.data(), buffer.size()), 0u);
  EXPECT_EQ(parser.getLastError(), XtcError::CORRUPTED_HEADER);

  size_t streamed = 0;
  EXPECT_EQ(parser.loadPageStreaming(
                0, [&](const uint8_t*, size_t size, size_t) { streamed += size; }, 4),
            XtcError::CORRUPTED_HEADER);
  EXPECT_EQ(streamed, 0u);
}

// A zero-sized page must fail instead of being reported as a successful zero-byte load.
TEST_P(XtcParserDepth, ZeroSizedPageIsRejected) {
  const DepthCase& c = GetParam();
  const PageSpec page{0, 8, 0, 8, 0, static_cast<uint32_t>(sizeof(XtgPageHeader))};
  Storage.setFile(kPath, buildBook(c.containerMagic, c.pageMagic, {page}));

  XtcParser parser;
  ASSERT_EQ(parser.open(kPath), XtcError::OK);

  PageInfo info{};
  EXPECT_FALSE(parser.getPageInfo(0, info));

  uint8_t buffer[8]{};
  EXPECT_EQ(parser.loadPage(0, buffer, sizeof(buffer)), 0u);
  EXPECT_EQ(parser.getLastError(), XtcError::CORRUPTED_HEADER);

  size_t streamed = 0;
  EXPECT_EQ(parser.loadPageStreaming(
                0, [&](const uint8_t*, size_t size, size_t) { streamed += size; }, 4),
            XtcError::CORRUPTED_HEADER);
  EXPECT_EQ(streamed, 0u);
}

// Declared geometry that runs past the file must be rejected, including by page info.
TEST_P(XtcParserDepth, TruncatedPagePayloadIsRejected) {
  const DepthCase& c = GetParam();
  const uint16_t width = 13;
  const uint16_t height = c.expectedDepth == 2 ? 9 : 5;
  auto bytes = buildBook(c.containerMagic, c.pageMagic, {pageSpec(c.pageMagic, width, height)});
  ASSERT_GT(bytes.size(), 3u);
  bytes.resize(bytes.size() - 3);
  Storage.setFile(kPath, std::move(bytes));

  XtcParser parser;
  ASSERT_EQ(parser.open(kPath), XtcError::OK);

  PageInfo info{};
  EXPECT_FALSE(parser.getPageInfo(0, info));

  const size_t expected = bitmapSize(c.pageMagic, width, height);
  std::vector<uint8_t> buffer(expected, 0);
  EXPECT_EQ(parser.loadPage(0, buffer.data(), buffer.size()), 0u);
  EXPECT_EQ(parser.getLastError(), XtcError::READ_ERROR);

  size_t streamed = 0;
  EXPECT_EQ(parser.loadPageStreaming(
                0, [&](const uint8_t*, size_t size, size_t) { streamed += size; }, 4),
            XtcError::READ_ERROR);
  EXPECT_LT(streamed, expected);
}

// A caller that sized its buffer from the first page must not make a larger page load.
TEST_P(XtcParserDepth, InsufficientBufferRejectsMixedSizePage) {
  const DepthCase& c = GetParam();
  Storage.setFile(
      kPath, buildBook(c.containerMagic, c.pageMagic, {pageSpec(c.pageMagic, 8, 8), pageSpec(c.pageMagic, 16, 8)}));

  XtcParser parser;
  ASSERT_EQ(parser.open(kPath), XtcError::OK);

  PageInfo info{};
  ASSERT_TRUE(parser.getPageInfo(1, info));
  EXPECT_EQ(info.width, 16);
  EXPECT_EQ(info.height, 8);

  const size_t expected = bitmapSize(c.pageMagic, 16, 8);
  std::vector<uint8_t> buffer(expected - 1, 0);
  EXPECT_EQ(parser.loadPage(1, buffer.data(), buffer.size()), 0u);
  EXPECT_EQ(parser.getLastError(), XtcError::MEMORY_ERROR);
}

// A table entry shorter than its own page header and bitmap must not read into the next page.
TEST_P(XtcParserDepth, ShortPageTableEntryRejectsBeforePayloadRead) {
  const DepthCase& c = GetParam();
  PageSpec shortPage = pageSpec(c.pageMagic, 13, c.expectedDepth == 2 ? 9 : 5);
  shortPage.tableDataSize = static_cast<uint32_t>(sizeof(XtgPageHeader) + shortPage.headerDataSize - 1);
  const PageSpec nextPage = pageSpec(c.pageMagic, 16, 8);
  Storage.setFile(kPath, buildBook(c.containerMagic, c.pageMagic, {shortPage, nextPage}));

  XtcParser parser;
  ASSERT_EQ(parser.open(kPath), XtcError::OK);

  PageInfo info{};
  EXPECT_FALSE(parser.getPageInfo(0, info));

  std::vector<uint8_t> buffer(bitmapSize(c.pageMagic, shortPage.width, shortPage.height), 0);
  EXPECT_EQ(parser.loadPage(0, buffer.data(), buffer.size()), 0u);
  EXPECT_EQ(parser.getLastError(), XtcError::CORRUPTED_HEADER);

  size_t streamed = 0;
  EXPECT_EQ(parser.loadPageStreaming(
                0, [&](const uint8_t*, size_t size, size_t) { streamed += size; }, 4),
            XtcError::CORRUPTED_HEADER);
  EXPECT_EQ(streamed, 0u);

  // The next page is independent and still valid.
  PageInfo nextInfo{};
  EXPECT_TRUE(parser.getPageInfo(1, nextInfo));
}

// The parser must not impose a dimension limit; a larger board may have room for this page.
TEST_P(XtcParserDepth, LargePageGeometryIsAcceptedByParser) {
  const DepthCase& c = GetParam();
  constexpr uint16_t width = 4096;
  constexpr uint16_t height = 4096;
  Storage.setFile(kPath, buildBook(c.containerMagic, c.pageMagic, {pageSpec(c.pageMagic, width, height)}));

  XtcParser parser;
  ASSERT_EQ(parser.open(kPath), XtcError::OK);

  PageInfo info{};
  ASSERT_TRUE(parser.getPageInfo(0, info));
  EXPECT_EQ(info.width, width);
  EXPECT_EQ(info.height, height);
}

// A display-sized page remains a normal, fully loadable page.
TEST_P(XtcParserDepth, DisplaySizedPageStillLoads) {
  const DepthCase& c = GetParam();
  constexpr uint16_t width = 480;
  constexpr uint16_t height = 800;
  Storage.setFile(kPath, buildBook(c.containerMagic, c.pageMagic, {pageSpec(c.pageMagic, width, height)}));

  XtcParser parser;
  ASSERT_EQ(parser.open(kPath), XtcError::OK);

  PageInfo info{};
  ASSERT_TRUE(parser.getPageInfo(0, info));
  EXPECT_EQ(info.width, width);
  EXPECT_EQ(info.height, height);

  const size_t expected = bitmapSize(c.pageMagic, width, height);
  std::vector<uint8_t> buffer(expected, 0);
  ASSERT_EQ(parser.loadPage(0, buffer.data(), buffer.size()), expected);
}

// Asking for geometry and then loading the same page must validate it only once.
TEST_P(XtcParserDepth, GetPageInfoAndLoadPageValidateOnce) {
  const DepthCase& c = GetParam();
  const PageSpec pages[] = {pageSpec(c.pageMagic, 8, 8), pageSpec(c.pageMagic, 16, 8)};
  Storage.setFile(kPath, buildBook(c.containerMagic, c.pageMagic, {pages[0], pages[1]}));

  XtcParser parser;
  ASSERT_EQ(parser.open(kPath), XtcError::OK);

  for (uint32_t pageIndex = 0; pageIndex < 2; pageIndex++) {
    storageIoStats() = {};

    PageInfo info{};
    ASSERT_TRUE(parser.getPageInfo(pageIndex, info)) << "page " << pageIndex;

    const size_t expected = bitmapSize(c.pageMagic, info.width, info.height);
    std::vector<uint8_t> buffer(expected, 0);
    ASSERT_EQ(parser.loadPage(pageIndex, buffer.data(), buffer.size()), expected) << "page " << pageIndex;

    // One table entry, one payload header, one payload read.
    EXPECT_EQ(storageIoStats().readCalls, 3u) << "page " << pageIndex;
    // Table seek and header seek; the payload starts immediately after the header.
    EXPECT_EQ(storageIoStats().seekCalls, 2u) << "page " << pageIndex;
  }
}

// A direct load also avoids a seek when validation already placed the file at the payload.
TEST_P(XtcParserDepth, DirectLoadPageSkipsRedundantPayloadSeek) {
  const DepthCase& c = GetParam();
  Storage.setFile(kPath, buildBook(c.containerMagic, c.pageMagic, {pageSpec(c.pageMagic, 8, 8)}));

  XtcParser parser;
  ASSERT_EQ(parser.open(kPath), XtcError::OK);
  storageIoStats() = {};

  const size_t expected = bitmapSize(c.pageMagic, 8, 8);
  std::vector<uint8_t> buffer(expected, 0);
  ASSERT_EQ(parser.loadPage(0, buffer.data(), buffer.size()), expected);
  EXPECT_EQ(storageIoStats().readCalls, 3u);
  EXPECT_EQ(storageIoStats().seekCalls, 2u);
}

// An out-of-range load must not leave a usable stale cache behind.
TEST_P(XtcParserDepth, OutOfRangeLoadInvalidatesCachedPageInfo) {
  const DepthCase& c = GetParam();
  Storage.setFile(kPath, buildBook(c.containerMagic, c.pageMagic, {pageSpec(c.pageMagic, 8, 8)}));

  XtcParser parser;
  ASSERT_EQ(parser.open(kPath), XtcError::OK);

  PageInfo info{};
  ASSERT_TRUE(parser.getPageInfo(0, info));
  EXPECT_EQ(parser.loadPage(1, nullptr, 0), 0u);
  EXPECT_EQ(parser.getLastError(), XtcError::PAGE_OUT_OF_RANGE);

  storageIoStats() = {};
  const size_t expected = bitmapSize(c.pageMagic, 8, 8);
  std::vector<uint8_t> buffer(expected, 0);
  ASSERT_EQ(parser.loadPage(0, buffer.data(), buffer.size()), expected);
  EXPECT_EQ(storageIoStats().readCalls, 3u);
  EXPECT_EQ(storageIoStats().seekCalls, 2u);
}

// An out-of-range page-info lookup also invalidates the cache.
TEST_P(XtcParserDepth, OutOfRangePageInfoInvalidatesCache) {
  const DepthCase& c = GetParam();
  Storage.setFile(kPath, buildBook(c.containerMagic, c.pageMagic, {pageSpec(c.pageMagic, 8, 8)}));

  XtcParser parser;
  ASSERT_EQ(parser.open(kPath), XtcError::OK);

  PageInfo info{};
  ASSERT_TRUE(parser.getPageInfo(0, info));
  EXPECT_FALSE(parser.getPageInfo(1, info));
  EXPECT_EQ(parser.getLastError(), XtcError::PAGE_OUT_OF_RANGE);

  storageIoStats() = {};
  const size_t expected = bitmapSize(c.pageMagic, 8, 8);
  std::vector<uint8_t> buffer(expected, 0);
  ASSERT_EQ(parser.loadPage(0, buffer.data(), buffer.size()), expected);
  EXPECT_EQ(storageIoStats().readCalls, 3u);
  EXPECT_EQ(storageIoStats().seekCalls, 2u);
}

INSTANTIATE_TEST_SUITE_P(Containers, XtcParserDepth,
                         ::testing::Values(DepthCase{"XtcWithXtgPages", XTC_MAGIC, XTG_MAGIC, 1},
                                           DepthCase{"XtchWithXthPages", XTCH_MAGIC, XTH_MAGIC, 2},
                                           DepthCase{"XtcWithXthPages", XTC_MAGIC, XTH_MAGIC, 2},
                                           DepthCase{"XtchWithXtgPages", XTCH_MAGIC, XTG_MAGIC, 1}),
                         [](const ::testing::TestParamInfo<DepthCase>& info) { return info.param.name; });

// An unknown first-page magic does not override the container; the page is still rejected.
TEST(XtcParser, UnknownPageMagicKeepsContainerDepth) {
  for (const uint32_t container : {XTC_MAGIC, XTCH_MAGIC}) {
    Storage.setFile(kPath, buildBook(container, 0x12345678));
    XtcParser parser;
    ASSERT_EQ(parser.open(kPath), XtcError::OK);
    EXPECT_EQ(parser.getBitDepth(), container == XTCH_MAGIC ? 2 : 1);
    uint8_t buffer[64]{};
    EXPECT_EQ(parser.loadPage(0, buffer, sizeof(buffer)), 0u);
    EXPECT_EQ(parser.getLastError(), XtcError::INVALID_MAGIC);
  }
}

// A first-page offset beyond the file (including one that would overflow offset + 4)
// is ignored by the probe: open still succeeds with the container depth, the page fails.
TEST(XtcParser, OutOfRangeFirstPageOffsetKeepsContainerDepth) {
  for (const uint64_t offset : {uint64_t{1} << 40, std::numeric_limits<uint64_t>::max() - 1}) {
    auto bytes = buildBook(XTC_MAGIC, XTH_MAGIC);
    firstEntry(bytes)->dataOffset = offset;
    Storage.setFile(kPath, std::move(bytes));
    XtcParser parser;
    ASSERT_EQ(parser.open(kPath), XtcError::OK);
    EXPECT_EQ(parser.getBitDepth(), 1);
    uint8_t buffer[64]{};
    EXPECT_EQ(parser.loadPage(0, buffer, sizeof(buffer)), 0u);
  }
}

// A first page cut off inside its magic is ignored the same way.
TEST(XtcParser, TruncatedFirstPageKeepsContainerDepth) {
  auto bytes = buildBook(XTC_MAGIC, XTH_MAGIC);
  bytes.resize(sizeof(XtcHeader) + sizeof(PageTableEntry) + 2);
  Storage.setFile(kPath, std::move(bytes));
  XtcParser parser;
  ASSERT_EQ(parser.open(kPath), XtcError::OK);
  EXPECT_EQ(parser.getBitDepth(), 1);
  uint8_t buffer[64]{};
  EXPECT_EQ(parser.loadPage(0, buffer, sizeof(buffer)), 0u);
}

}  // namespace
