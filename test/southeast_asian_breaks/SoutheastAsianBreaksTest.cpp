#include <IndicScripts.h>
#include <Utf8.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include "Epub/SoutheastAsianBreaks.h"

namespace {

// The pieces `text` breaks into.
std::vector<std::string> pieces(const std::string& text) {
  std::vector<std::string> out;
  size_t start = 0;
  for (const size_t offset : SoutheastAsianBreaks::breakByteOffsets(text)) {
    out.push_back(text.substr(start, offset - start));
    start = offset;
  }
  out.push_back(text.substr(start));
  return out;
}

using Pieces = std::vector<std::string>;

std::vector<uint32_t> codepointsOf(const std::string& text) {
  std::vector<uint32_t> out;
  const auto* p = reinterpret_cast<const unsigned char*>(text.c_str());
  while (*p) out.push_back(utf8NextCodepoint(&p));
  return out;
}

}  // namespace

TEST(SoutheastAsianBreaks, ThaiBreaksBetweenSyllables) {
  EXPECT_EQ(pieces("ภาษาไทย"), (Pieces{"ภา", "ษา", "ไทย"}));
  EXPECT_EQ(pieces("ประเทศไทย"), (Pieces{"ประ", "เทศ", "ไทย"}));
  EXPECT_EQ(pieces("มหาวิทยาลัย"), (Pieces{"มหา", "วิท", "ยา", "ลัย"}));
  EXPECT_EQ(pieces("การศึกษา"), (Pieces{"การ", "ศึก", "ษา"}));
  EXPECT_EQ(pieces("สวัสดี"), (Pieces{"สวัส", "ดี"}));
  EXPECT_EQ(pieces("ก่อนหน้า"), (Pieces{"ก่อน", "หน้า"}));
  EXPECT_EQ(pieces("กรุงเทพมหานคร"), (Pieces{"กรุง", "เทพ", "มหานคร"}));
  EXPECT_EQ(pieces("ทำงาน"), (Pieces{"ทำ", "งาน"}));
  // A vowel that ends its syllable (SARA AI MAIMUAN, SARA A) takes no final.
  EXPECT_EQ(pieces("ให้บริการ"), (Pieces{"ให้", "บริ", "การ"}));
  // O, YO and WO spelling a vowel are not finals.
  EXPECT_EQ(pieces("เมืองไทย"), (Pieces{"เมือง", "ไทย"}));
  EXPECT_EQ(pieces("เรียนรู้"), (Pieces{"เรียน", "รู้"}));
  EXPECT_EQ(pieces("ตัวเลข"), (Pieces{"ตัว", "เลข"}));
  // WO between two consonants spells -ua- (ด้วย, สวน).
  EXPECT_EQ(pieces("ด้วยกัน"), (Pieces{"ด้วย", "กัน"}));
  EXPECT_EQ(pieces("สวยงาม"), (Pieces{"สวย", "งาม"}));
  EXPECT_EQ(pieces("ส่วนตัว"), (Pieces{"ส่วน", "ตัว"}));
  EXPECT_EQ(pieces("ควรจะ"), (Pieces{"ควร", "จะ"}));
  // WO opening a syllable keeps its vowel.
  EXPECT_EQ(pieces("ทวีป"), (Pieces{"ทวีป"}));
  EXPECT_EQ(pieces("หวาน"), (Pieces{"หวาน"}));
}

TEST(SoutheastAsianBreaks, ThaiShortWordsStayWhole) {
  for (const char* word : {"ครับ", "ความ", "เป็น", "ที่", "น้ำ", "ขนม", "ไม่", "ด้วย"}) {
    EXPECT_TRUE(SoutheastAsianBreaks::breakByteOffsets(word).empty()) << word;
  }
}

TEST(SoutheastAsianBreaks, ThaiSignsStayWithTheirSyllable) {
  // Thanthakhat closes the syllable; mai yamok repeats the word before it.
  EXPECT_EQ(pieces("จันทร์เพ็ญ"), (Pieces{"จันทร์", "เพ็ญ"}));
  EXPECT_EQ(pieces("เด็กๆเล่น"), (Pieces{"เด็กๆ", "เล่น"}));
  // Digits stay with what they follow; a word after them may start a line.
  EXPECT_EQ(pieces("ปี๒๕๖๗มี"), (Pieces{"ปี๒๕๖๗", "มี"}));
}

TEST(SoutheastAsianBreaks, Lao) {
  EXPECT_EQ(pieces("ພາສາລາວ"), (Pieces{"ພາ", "ສາ", "ລາວ"}));
  EXPECT_EQ(pieces("ລະຫວ່າງ"), (Pieces{"ລະ", "ຫວ່າງ"}));
  EXPECT_EQ(pieces("ບາງກອກ"), (Pieces{"ບາງ", "ກອກ"}));
  EXPECT_EQ(pieces("ນ້ອຍລົງ"), (Pieces{"ນ້ອຍ", "ລົງ"}));
  EXPECT_EQ(pieces("ດ້ວຍກັນ"), (Pieces{"ດ້ວຍ", "ກັນ"}));
}

TEST(SoutheastAsianBreaks, MyanmarBreaksBeforeEachSyllable) {
  EXPECT_EQ(pieces("မြန်မာ"), (Pieces{"မြန်", "မာ"}));
  EXPECT_EQ(pieces("မင်္ဂလာပါ"), (Pieces{"မင်္ဂ", "လာ", "ပါ"}));  // kinzi stays with its consonant
  EXPECT_EQ(pieces("ကျေးဇူးတင်ပါတယ်"), (Pieces{"ကျေး", "ဇူး", "တင်", "ပါ", "တယ်"}));
  // Punctuation and the reduplication marks stay with what they follow.
  EXPECT_EQ(pieces("မြန်မာ။"), (Pieces{"မြန်", "မာ။"}));
  EXPECT_EQ(pieces("မာꩰလာ"), (Pieces{"မာꩰ", "လာ"}));
}

TEST(SoutheastAsianBreaks, KhmerBreaksBetweenSyllables) {
  EXPECT_EQ(pieces("ប្រទេសកម្ពុជា"), (Pieces{"ប្រទេស", "កម្ពុ", "ជា"}));
  EXPECT_EQ(pieces("សួស្តី"), (Pieces{"សួ", "ស្តី"}));
  EXPECT_EQ(pieces("អរគុណ"), (Pieces{"អរ", "គុណ"}));
  EXPECT_TRUE(SoutheastAsianBreaks::breakByteOffsets("ខ្មែរ").empty());
  // A consonant with a subscript opens a syllable, even after a vowel...
  EXPECT_EQ(pieces("នៃប្រទេស"), (Pieces{"នៃ", "ប្រទេស"}));
  // ...but a doubled letter, the silent subscript YO or a longer stack
  // belongs to the syllable before it.
  EXPECT_EQ(pieces("មិត្តភក្តិ"), (Pieces{"មិត្ត", "ភក្តិ"}));
  EXPECT_EQ(pieces("កិច្ចការ"), (Pieces{"កិច្ច", "ការ"}));
  EXPECT_EQ(pieces("វិទ្យាសាស្ត្រ"), (Pieces{"វិ", "ទ្យា", "សាស្ត្រ"}));
  for (const char* word : {"ចិត្ត", "ពេទ្យ", "ពាក្យ", "បុណ្យ"}) {
    EXPECT_TRUE(SoutheastAsianBreaks::breakByteOffsets(word).empty()) << word;
  }
}

TEST(SoutheastAsianBreaks, OtherTextHasNoBreaks) {
  for (const char* text : {"", "hello", "naïve", "बांग्ला", "日本語", "abcภาษา"}) {
    const auto offsets = SoutheastAsianBreaks::breakByteOffsets(text);
    if (std::string(text) == "abcภาษา") {
      EXPECT_EQ(pieces(text), (Pieces{"abcภา", "ษา"})) << "no break between scripts";
    } else {
      EXPECT_TRUE(offsets.empty()) << text;
    }
  }
}

// contains() is a byte test; it must agree with the scripts marked spaceless.
TEST(SoutheastAsianBreaks, ContainsExactlyTheSpacelessScripts) {
  for (uint32_t cp = 0x80; cp <= 0xFFFF; cp++) {
    if (cp >= 0xD800 && cp <= 0xDFFF) continue;
    const indic::ScriptInfo* script = indic::scriptOf(cp);
    const bool spaceless = std::any_of(std::begin(indic::SCRIPTS), std::end(indic::SCRIPTS),
                                       [cp](const indic::ScriptInfo& s) { return s.spaceless && s.contains(cp); });
    std::string text;
    utf8AppendCodepoint(cp, text);
    ASSERT_EQ(SoutheastAsianBreaks::contains(text), spaceless) << std::hex << cp << (script ? script->name : "");
  }
}

TEST(SoutheastAsianBreaks, LastBreakMatchesTheList) {
  for (const char* text : {"ภาษาไทย", "မင်္ဂလာပါ", "ខ្មែរ", "hello"}) {
    const auto offsets = SoutheastAsianBreaks::breakByteOffsets(text);
    EXPECT_EQ(SoutheastAsianBreaks::lastBreakByteOffset(text), offsets.empty() ? 0 : offsets.back()) << text;
  }
}

// Breaks are cluster boundaries, so each piece shapes on its own; and every
// cluster boundary lies between two codepoints a syllable break allows.
TEST(SoutheastAsianBreaks, NeverBreakInsideACluster) {
  std::mt19937 rng(1757);
  const std::vector<std::pair<uint32_t, uint32_t>> blocks = {
      {0x0E00, 0x0E7F}, {0x0E80, 0x0EFF}, {0x1000, 0x109F}, {0x1780, 0x17FF}, {0xAA60, 0xAA7F}};
  for (const auto& [first, last] : blocks) {
    std::uniform_int_distribution<uint32_t> pick(first, last);
    for (int n = 0; n < 3000; n++) {
      std::string text;
      const int length = 1 + n % 12;
      for (int i = 0; i < length; i++) utf8AppendCodepoint(i % 7 == 6 ? indic::ZWJ : pick(rng), text);
      const auto clusters = SoutheastAsianBreaks::clusterByteOffsets(text);
      const auto breaks = SoutheastAsianBreaks::breakByteOffsets(text);
      for (const size_t offset : breaks) {
        EXPECT_TRUE(std::binary_search(clusters.begin(), clusters.end(), offset)) << text;
      }
      for (const size_t offset : clusters) {
        const auto before = codepointsOf(text.substr(0, offset));
        const auto after = codepointsOf(text.substr(offset));
        ASSERT_FALSE(before.empty() || after.empty()) << text;
        EXPECT_TRUE(indic::syllableBreakAllowed(before.back(), after.front())) << text;
      }
    }
  }
}
