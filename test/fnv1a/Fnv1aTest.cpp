#include <Fnv1a.h>
#include <PathIndexEntry.h>
#include <gtest/gtest.h>

#include <string_view>

// Font ids and the library index depend on these values: a change here breaks saved data.
TEST(Fnv1a, MatchesPublishedValues) {
  EXPECT_EQ(fnv1a::hash("", 0), 0x811c9dc5u);
  EXPECT_EQ(fnv1a::hash("a", 1), 0xe40c292cu);
  EXPECT_EQ(fnv1a::hash("foobar", 6), 0xbf9cf968u);
  EXPECT_EQ(fnv1a::hash64("", 0), 0xcbf29ce484222325u);
  EXPECT_EQ(fnv1a::hash64("a", 1), 0xaf63dc4c8601ec8cu);
  EXPECT_EQ(fnv1a::hash64("foobar", 6), 0x85944171f73967e8u);
}

TEST(Fnv1a, HashesBytesAboveAsciiAsUnsigned) {
  constexpr std::string_view path = "/Books/\xC3\xA9t\xC3\xA9.epub";
  EXPECT_EQ(fnv1a::hash(path.data(), path.size()), 0x78a28571u);
  EXPECT_EQ(fnv1a::hash64(path.data(), path.size()), 0xf028604a0c3451b1u);
}

TEST(Fnv1a, SeedContinuesAHash) { EXPECT_EQ(fnv1a::hash("bar", 3, fnv1a::hash("foo", 3)), fnv1a::hash("foobar", 6)); }

// Font size variants hash the base font id, then the point size.
TEST(Fnv1a, HashesAnIntegerLowByteFirst) {
  const uint32_t fontId = 0x01020304;
  const uint8_t pointSize = 14;
  EXPECT_EQ(fnv1a::hash(&pointSize, 1, fnv1a::hash(&fontId, sizeof(fontId))), 0xb0bede41u);
}

TEST(PathIndexEntry, HoldsTheHashLengthAndIndexOfAPath) {
  const auto entry = PathIndexEntry::of("foobar", 65535);
  EXPECT_EQ(entry.hash, 0x85944171f73967e8u);
  EXPECT_EQ(entry.len, 6);
  EXPECT_EQ(entry.index, 65535);
}

TEST(PathIndexEntry, OrdersByHashThenLengthAndIgnoresTheIndex) {
  EXPECT_LT((PathIndexEntry{1, 9, 9}), (PathIndexEntry{2, 1, 1}));
  EXPECT_LT((PathIndexEntry{1, 1, 9}), (PathIndexEntry{1, 2, 1}));
  EXPECT_FALSE((PathIndexEntry{1, 1, 1}) < (PathIndexEntry{1, 1, 2}));
  EXPECT_FALSE((PathIndexEntry{1, 1, 2}) < (PathIndexEntry{1, 1, 1}));
}
