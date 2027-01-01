"""Run with python3 test/test_text_advance_join.py (requires a host C++ compiler)."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "lib/GfxRenderer/GfxRenderer.cpp").read_text()


def function(signature):
    return signature + source.split(signature, 1)[1].split("\n}", 1)[0] + "\n}\n"


production = (
    function("constexpr int trackingBetween(")
    + function("int8_t kernUnlessShaped(")
    + function("int trackingUnlessShaped(")
    + function("int GfxRenderer::measureVisualText(")
)

# The production measurement loop. T and its kerning with o are from Lora 14 bold, in 1/16 px.
harness = (
    r"""
#include <BidiUtils.h>
#include <EpdFontFamily.h>
#include <ScaledGlyph.h>
#include <ShapingTokens.h>
#include <Utf8.h>
#include <cstdio>
#include <map>
#define LOG_ERR(...) ((void)0)

// The text here is Latin only.
bool BidiUtils::isTransparentMark(uint32_t) { return false; }

struct SdCardFont {
  bool hasAdvanceTable() const { return true; }
  int32_t getAdvance(uint32_t, uint8_t) const { return 160; }
};
uint8_t resolveSdCardStyle(const SdCardFont&, EpdFontFamily::Style) { return 0; }

struct GfxRenderer {
  enum class TextMeasureMode { Layout, Rendered };
  std::map<int, SdCardFont*> sdCardFonts_;
  std::map<int, EpdFontFamily> fontMap;
  int smallCapsFontId(int) const { return 0; }
  void ensureSdGlyphsResident(int, const char*, EpdFontFamily::Style, bool) const {}
  int measureVisualText(int, const char*, bool, EpdFontFamily::Style, int8_t, TextMeasureMode,
                        const char* next = nullptr) const;
};
"""
    + production
    + r"""
int8_t kern(void*, uint32_t left, uint32_t right) {
  if (left == 'T' && right == 'o') return -24;
  if (left == 'e' && right == 'f') return -16;
  if (left == 0xFB01 && right == 'n') return -32;
  return 0;
}

int failures = 0;
void expect(const char* what, int actual, int expected) {
  if (actual == expected) return;
  std::printf("%s: got %d, expected %d\n", what, actual, expected);
  ++failures;
}

int main() {
  const auto glyph = [](uint16_t advance) { EpdGlyph g{}; g.advanceX = advance; return g; };
  const EpdGlyph glyphs[] = {glyph(303), glyph(160), glyph(160), glyph(160), glyph(160), glyph(160), glyph(320)};
  const EpdUnicodeInterval intervals[] = {{'T', 'T', 0}, {'e', 'f', 1}, {'i', 'i', 3},
                                          {'n', 'o', 4}, {0xFB01, 0xFB01, 6}};
  const EpdLigaturePair ligatures[] = {{uint32_t('f') << 16 | 'i', 0xFB01}};
  EpdFontData data{};
  data.glyph = glyphs;
  data.intervals = intervals;
  data.intervalCount = 5;
  data.ligaturePairs = ligatures;
  data.ligaturePairCount = 1;
  data.kernHandler = kern;
  const EpdFont font(&data);
  GfxRenderer r;
  r.fontMap.emplace(1, EpdFontFamily(14, &font));
  const auto width = [&](const char* text, const char* next = nullptr, int8_t tracking = 0) {
    return r.measureVisualText(1, text, false, EpdFontFamily::REGULAR, tracking,
                               GfxRenderer::TextMeasureMode::Rendered, next);
  };
  // 18.94 - 1.5 px is one step of 17 px; rounding the parts separately gives 18.
  expect("T|o", width("T", "o"), 17);
  expect("T|o as in To", width("T", "o"), width("To") - width("o"));
  expect("T|o tracked once", width("T", "o", 2), 19);
  expect("T alone", width("T"), 19);
  expect("empty next", width("T", "", 2), 19);
  // The pair is kerned as drawn: e with the fi glyph, and the fi glyph with n.
  expect("e|fi", width("e", "fi"), 10);
  expect("e|fn", width("e", "fn"), 9);
  expect("fi|n", width("fi", "n"), 18);
  // Layout of an SD card font has tracking but no kerning.
  SdCardFont sdFont;
  r.sdCardFonts_[1] = &sdFont;
  expect("layout T|o", r.measureVisualText(1, "T", false, EpdFontFamily::REGULAR, 2,
                                           GfxRenderer::TextMeasureMode::Layout, "o"), 12);
  return failures;
}
"""
)

with tempfile.TemporaryDirectory() as directory:
    test = Path(directory) / "test.cpp"
    test.write_text(harness)
    binary = Path(directory) / "test"
    subprocess.run(
        ["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
         *(f"-I{ROOT / path}" for path in
           ("lib/EpdFont", "lib/Utf8", "lib/MiniBidi", "lib/GfxRenderer", "lib/Memory")),
         str(test), str(ROOT / "lib/EpdFont/EpdFont.cpp"), str(ROOT / "lib/EpdFont/EpdFontFamily.cpp"),
         str(ROOT / "lib/Utf8/Utf8.cpp"), "-o", str(binary)],
        check=True,
    )
    subprocess.run([str(binary)], check=True)
print("text advance join checks passed")
