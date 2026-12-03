#include <gtest/gtest.h>

#include <sstream>

#include "SectionHeader.h"

namespace {

// LINE_SPACING_MULTIPLIERS in src/ReaderLineSpacing.h for the +20% and +75% settings.
constexpr float SPACING_120 = 1.2f;
constexpr float SPACING_175 = 1.75f;

ReaderRenderSpec spec(const float lineCompression) {
  ReaderRenderSpec s;
  s.fontId = 1234;
  s.lineCompression = lineCompression;
  s.paragraphAlignment = 1;
  s.viewportWidth = 400;
  s.viewportHeight = 640;
  s.hyphenationEnabled = true;
  return s;
}

// A finished 4-page section as it lands on the card: the header's layout fields and page count.
struct CachedSection {
  ReaderRenderSpec spec;
  uint16_t pageCount;
};

CachedSection roundTrip(const ReaderRenderSpec& written, const uint16_t pageCount) {
  std::stringstream file;
  sectionheader::writeSpec(file, written);
  serialization::writePod(file, pageCount);
  CachedSection read{};
  sectionheader::readSpec(file, read.spec);
  serialization::readPod(file, read.pageCount);
  return read;
}

TEST(SectionHeader, LayoutFieldsSurviveTheFile) {
  const ReaderRenderSpec written = spec(SPACING_120);
  const CachedSection read = roundTrip(written, 4);
  EXPECT_TRUE(sameLayout(written, read.spec));
  EXPECT_EQ(read.pageCount, 4);
}

// lpla's case: the book was finished on page 4/4 at +20% line spacing, then spacing went to +75%.
// The reader rejects the cached section and reflows it, so Home must not show 100% for it.
TEST(SectionHeader, HomeDropsTheLastPageAfterALineSpacingChange) {
  const CachedSection cached = roundTrip(spec(SPACING_120), 4);  // +20%
  const ReaderRenderSpec settings = spec(SPACING_175);           // +75%
  EXPECT_FALSE(sectionheader::finalLayoutFor(true, cached.spec, cached.pageCount, settings, 4));
  EXPECT_FALSE(sameLayout(cached.spec, settings));  // and the reader rebuilds it
}

TEST(SectionHeader, HomeKeepsTheLastPageWithUnchangedSettings) {
  const CachedSection cached = roundTrip(spec(SPACING_120), 4);
  EXPECT_TRUE(sectionheader::finalLayoutFor(true, cached.spec, cached.pageCount, spec(SPACING_120), 4));
}

TEST(SectionHeader, EveryTextSettingCounts) {
  const ReaderRenderSpec base = spec(1.2f);
  ReaderRenderSpec other = base;
  other.fontId++;
  EXPECT_FALSE(sameTypography(base, other));
  other = base;
  other.extraParagraphSpacing = !other.extraParagraphSpacing;
  EXPECT_FALSE(sameTypography(base, other));
  other = base;
  other.paragraphIndentSpaces++;
  EXPECT_FALSE(sameTypography(base, other));
  other = base;
  other.paragraphAlignment++;
  EXPECT_FALSE(sameTypography(base, other));
  other = base;
  other.hyphenationEnabled = !other.hyphenationEnabled;
  EXPECT_FALSE(sameTypography(base, other));
  other = base;
  other.embeddedStyle = !other.embeddedStyle;
  EXPECT_FALSE(sameTypography(base, other));
  other = base;
  other.imageRendering++;
  EXPECT_FALSE(sameTypography(base, other));
  other = base;
  other.focusReadingEnabled = !other.focusReadingEnabled;
  EXPECT_FALSE(sameTypography(base, other));
  other = base;
  other.characterSpacing++;
  EXPECT_FALSE(sameTypography(base, other));
  other = base;
  other.wordSpacingPercent++;
  EXPECT_FALSE(sameTypography(base, other));
  other = base;
  other.publisherFonts = PublisherFonts::All;
  EXPECT_FALSE(sameTypography(base, other));
}

// lpla's second case: finished in portrait, then the reader was switched to landscape.
TEST(SectionHeader, HomeDropsTheLastPageAfterAnOrientationChange) {
  const CachedSection cached = roundTrip(spec(1.2f), 4);
  ReaderRenderSpec landscape = spec(1.2f);
  landscape.viewportWidth = cached.spec.viewportHeight;
  landscape.viewportHeight = cached.spec.viewportWidth;
  EXPECT_FALSE(sectionheader::finalLayoutFor(true, cached.spec, cached.pageCount, landscape, 4));
}

TEST(SectionHeader, HomeDropsTheLastPageAfterAMarginChange) {
  const CachedSection cached = roundTrip(spec(1.2f), 4);
  ReaderRenderSpec narrower = spec(1.2f);
  narrower.viewportWidth -= 20;
  narrower.viewportHeight -= 20;
  EXPECT_TRUE(sameTypography(cached.spec, narrower));
  EXPECT_FALSE(sectionheader::finalLayoutFor(true, cached.spec, cached.pageCount, narrower, 4));
}

TEST(SectionHeader, PartialOrRecountedLayoutsAreNotTheEnd) {
  const CachedSection cached = roundTrip(spec(1.2f), 4);
  EXPECT_FALSE(sectionheader::finalLayoutFor(false, cached.spec, cached.pageCount, spec(1.2f), 4));
  EXPECT_FALSE(sectionheader::finalLayoutFor(true, cached.spec, cached.pageCount, spec(1.2f), 6));
}

}  // namespace
