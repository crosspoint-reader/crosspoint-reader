// Thai has no spaces between words: line breaks come from the dictionary word breaker, never with a hyphen,
// and the marks above/below a consonant must render as zero-advance overlays stacked without collisions.
#include <EpdFontData.h>
#include <Epub/hyphenation/Hyphenator.h>
#include <Utf8.h>
#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {
std::vector<std::string> splitAt(const std::string& word, const std::vector<Hyphenator::BreakInfo>& breaks) {
  std::vector<std::string> parts;
  size_t start = 0;
  for (const auto& b : breaks) {
    parts.push_back(word.substr(start, b.byteOffset - start));
    start = b.byteOffset;
  }
  parts.push_back(word.substr(start));
  return parts;
}

uint32_t firstCodepoint(const std::string& s) {
  const auto* p = reinterpret_cast<const unsigned char*>(s.c_str());
  return utf8NextCodepoint(&p);
}
}  // namespace

TEST(ThaiLineBreaking, BreaksAtDictionaryWordsWithoutHyphens) {
  const std::string text = "ภาษาไทยเป็นภาษาที่สวยงาม";
  const auto breaks = Hyphenator::breakOffsets(text, /*includeFallback=*/false);
  ASSERT_FALSE(breaks.empty());
  for (const auto& b : breaks) {
    EXPECT_FALSE(b.requiresInsertedHyphen);
  }
  const auto parts = splitAt(text, breaks);
  EXPECT_EQ(parts.front(), "ภาษา");
  EXPECT_EQ(parts[1], "ไทย");
}

TEST(ThaiLineBreaking, NeverBreaksBeforeAMarkOrFollowingVowel) {
  const std::string text = "น้ำตาลทรายแดงกับมะพร้าวอ่อน";
  for (const bool fallback : {false, true}) {
    for (const auto& part : splitAt(text, Hyphenator::breakOffsets(text, fallback))) {
      const uint32_t cp = firstCodepoint(part);
      EXPECT_FALSE(utf8IsThaiCombiningMark(cp)) << part;
      EXPECT_FALSE(cp == 0x0E30 || cp == 0x0E32 || cp == 0x0E33) << part;
    }
  }
}

TEST(ThaiLineBreaking, ThaiMarksAreZeroAdvanceCombiningMarks) {
  EXPECT_TRUE(utf8IsCombiningMark(0x0E48));   // Mai Ek
  EXPECT_TRUE(utf8IsCombiningMark(0x0E35));   // Sara Ii
  EXPECT_TRUE(utf8IsCombiningMark(0x0E38));   // Sara U
  EXPECT_FALSE(utf8IsCombiningMark(0x0E32));  // Sara Aa is a spacing vowel
  EXPECT_FALSE(utf8IsCombiningMark(0x0E01));  // Ko Kai
  EXPECT_EQ(combiningMark::anchorFor(0x0E48), combiningMark::Anchor::PenNative);
  EXPECT_EQ(combiningMark::anchorFor(0x0301), combiningMark::Anchor::CenterRaised);
}

TEST(ThaiLineBreaking, ToneMarkStacksAboveUpperVowel) {
  // Upper vowel spans 12..18 px above the baseline; a tone mark drawn at 14..20 would collide.
  combiningMark::ThaiUpperStack stack;
  EXPECT_EQ(combiningMark::thaiStackRaise(stack, 0x0E35, /*top=*/18, /*height=*/6, false, 0), 0);
  const int raise = combiningMark::thaiStackRaise(stack, 0x0E49, /*top=*/20, /*height=*/6, false, 0);
  EXPECT_GT(raise, 0);
  EXPECT_GT(20 - 6 + raise, 18);  // tone bottom now clears the vowel top
}

TEST(ThaiLineBreaking, ToneMarkAloneStaysAtFontPosition) {
  combiningMark::ThaiUpperStack stack;
  EXPECT_EQ(combiningMark::thaiStackRaise(stack, 0x0E48, /*top=*/20, /*height=*/6, false, 0), 0);
}

TEST(ThaiLineBreaking, ToneMarkBeforeSaraAmClearsItsNikhahit) {
  combiningMark::ThaiUpperStack stack;
  EXPECT_GT(combiningMark::thaiStackRaise(stack, 0x0E49, /*top=*/20, /*height=*/6, /*nextIsSaraAm=*/true,
                                          /*saraAmTop=*/19),
            0);
}
