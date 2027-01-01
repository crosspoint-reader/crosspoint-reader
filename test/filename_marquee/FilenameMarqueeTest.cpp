#include <cstdlib>
#include <iostream>

#include "src/util/FilenameMarquee.h"

namespace {
void check(bool passed, const char* message) {
  if (!passed) {
    std::cerr << message << '\n';
    std::exit(EXIT_FAILURE);
  }
}

bool fitsFourGlyphs(const char* text) {
  size_t count = 0;
  for (; *text; ++text) {
    if ((static_cast<unsigned char>(*text) & 0xC0) != 0x80) ++count;
  }
  return count <= 4;
}
}  // namespace

int main() {
  FilenameMarquee marquee;
  const char* mixed = "한글ABC책";
  marquee.update(mixed, 100, fitsFourGlyphs);
  check(marquee.deadline() == 0, "unpainted frame has no wake");
  marquee.markPainted(100);
  check(marquee.deadline() == 1900 && marquee.offset() == 0, "initial pause");
  marquee.update(mixed, 1899, fitsFourGlyphs);
  marquee.markPainted(1899);
  check(marquee.offset() == 0, "no premature step");
  marquee.update(mixed, 1900, fitsFourGlyphs);
  marquee.markPainted(1900);
  check(marquee.offset() == 3 && marquee.deadline() == 2250, "first Hangul code point");
  marquee.update(mixed, 2250, fitsFourGlyphs);
  marquee.markPainted(2250);
  check(marquee.offset() == 6 && marquee.deadline() == 3250, "second Hangul code point and end pause");
  marquee.update(mixed, 3249, fitsFourGlyphs);
  marquee.markPainted(3249);
  check(marquee.offset() == 6, "end pause");
  marquee.update(mixed, 3250, fitsFourGlyphs);
  marquee.markPainted(3250);
  check(marquee.offset() == 0 && marquee.deadline() == 5050, "restart");
  marquee.reset();
  marquee.update("ABC", 0, fitsFourGlyphs);
  check(marquee.deadline() == 0, "short filename stays still");
  marquee.update("ABCDEF", 0, fitsFourGlyphs);
  marquee.markPainted(0);
  marquee.update("ABCDEF", 1800, fitsFourGlyphs);
  marquee.markPainted(1800);
  check(marquee.offset() == 1, "ASCII step");
  marquee.update("ABCDEF", 2150, fitsFourGlyphs);
  marquee.markPainted(2150);
  check(marquee.offset() == 2 && marquee.deadline() == 3150, "ASCII end");
  marquee.reset();
  marquee.update("ABCDEF", UINT32_MAX - 100, fitsFourGlyphs);
  marquee.markPainted(UINT32_MAX - 100);
  check(!FilenameMarquee::due(UINT32_MAX, marquee.deadline()), "before wrapped deadline");
  check(FilenameMarquee::due(1700, marquee.deadline()), "after wrapped deadline");
  marquee.reset();
  marquee.update("ABCDEF", 100, fitsFourGlyphs);
  marquee.update("ABCDEF", 500, fitsFourGlyphs);
  check(marquee.offset() == 0 && marquee.deadline() == 0, "rebuild does not advance unpainted frame");
  marquee.markPainted(500);
  check(marquee.deadline() == 2300, "pause starts after display");
  marquee.update("ABCDEF", 2300, fitsFourGlyphs);
  marquee.markPainted(2800);
  check(marquee.offset() == 1 && marquee.deadline() == 3150, "step waits after slow refresh");
  return EXIT_SUCCESS;
}
