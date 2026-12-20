"""Check that the Previous Font gesture switches between the last two reader fonts.

Compiles the production font selection code with the real fields against small
host stubs.

Run: python3 test/test_previous_reader_font.py (requires a C++20 compiler).
"""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
settings_header = (ROOT / "src/CrossPointSettings.h").read_text()
settings_source = (ROOT / "src/CrossPointSettings.cpp").read_text()
home_button_input = (ROOT / "src/util/HomeButtonInput.h").read_text()


def block(source, signature):
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


def line(source, text):
    return next(candidate for candidate in source.splitlines() if text in candidate)


fields = "\n".join(
    line(settings_header, text)
    for text in (
        "char sdFontFamilyName[",
        "char previousSdFontFamilyName[",
        "uint8_t previousFontPointSize",
        "char olderSdFontFamilyName[",
        "uint8_t olderFontPointSize",
    )
)
history_struct = block(settings_header, "struct ReaderFontHistory")
copy_to_field = block(settings_source, "void copyToField(")
select_font = block(settings_source, "void CrossPointSettings::selectReaderFont(")
swap_fonts = block(settings_source, "void CrossPointSettings::swapPreviousReaderFont(")
clear_font = block(settings_source, "void CrossPointSettings::clearSdFontFamily(")
take_history = block(settings_source, "CrossPointSettings::ReaderFontHistory CrossPointSettings::readerFontHistory(")
restore_history = block(settings_source, "void CrossPointSettings::restoreReaderFontHistory(")
action_enum = block(home_button_input, "enum class HomeButtonAction")

program = f"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string>
#include <utility>

#include "activities/reader/TextAnchor.h"

{action_enum};
// Saved as an index, so existing actions must keep their values.
static_assert(static_cast<uint8_t>(HomeButtonAction::FileBrowser) == 12);
static_assert(static_cast<uint8_t>(HomeButtonAction::PreviousFont) == 13);

struct CrossPointSettings {{
{fields}
  uint8_t fontPointSize = 14;
  void selectReaderFont(const char* sdFamilyName);
  void swapPreviousReaderFont();
  void clearSdFontFamily();
  {history_struct};
  ReaderFontHistory readerFontHistory() const;
  void restoreReaderFontHistory(const ReaderFontHistory& history);
  void saveToFile() {{}}
}};

constexpr uint8_t BUILTIN_READER_POINT_SIZES[] = {{12, 14, 16, 18}};
uint8_t snapToNearestPointSize(const uint8_t* sizes, size_t count, uint8_t pt) {{
  assert(std::find(sizes, sizes + count, pt) != sizes + count);
  return pt;
}}

{copy_to_field}
{select_font}
{swap_fonts}
{clear_font}
{take_history}
{restore_history}

int main() {{
  CrossPointSettings s;
  const auto current = [&s](const char* family, uint8_t size) {{
    return std::string(s.sdFontFamilyName) == family && s.fontPointSize == size;
  }};
  assert(s.previousFontPointSize == 0 && "no previous font on a new install");

  // Selecting the active font again is not a change.
  s.selectReaderFont("");
  assert(s.previousFontPointSize == 0);

  // Built-in -> SD font, then back and forth. 20 pt is not a built-in size.
  s.selectReaderFont("Aurebesh");
  s.fontPointSize = 20;
  s.swapPreviousReaderFont();
  assert(current("", 14));
  s.swapPreviousReaderFont();
  assert(current("Aurebesh", 20) && "the original font must come back at its own size");
  s.swapPreviousReaderFont();
  assert(current("", 14));

  // Only the last two fonts are remembered.
  s.selectReaderFont("Bitter");
  s.selectReaderFont("Literata");
  s.selectReaderFont("Literata");
  s.swapPreviousReaderFont();
  assert(current("Bitter", 14));
  s.swapPreviousReaderFont();
  assert(current("Literata", 14));

  // Losing the active font falls back to the built-in one. When that was the
  // previous font, it returns at its own size and is not its own previous font.
  CrossPointSettings lost;
  lost.selectReaderFont("Bitter");
  lost.fontPointSize = 18;
  lost.clearSdFontFamily();
  assert(lost.sdFontFamilyName[0] == '\\0' && lost.fontPointSize == 14 && lost.previousFontPointSize == 0);

  // An SD font that was used before stays available.
  lost.selectReaderFont("Bitter");
  lost.selectReaderFont("Literata");
  lost.clearSdFontFamily();
  lost.swapPreviousReaderFont();
  assert(std::string(lost.sdFontFamilyName) == "Bitter");

  // Selecting a font that cannot be loaded keeps the previous font.
  CrossPointSettings failed;
  failed.selectReaderFont("Aurebesh");
  failed.fontPointSize = 20;
  failed.selectReaderFont("");
  failed.fontPointSize = 14;
  failed.selectReaderFont("Damaged");
  failed.clearSdFontFamily();
  assert(failed.sdFontFamilyName[0] == '\\0' && failed.fontPointSize == 14);
  failed.swapPreviousReaderFont();
  assert(std::string(failed.sdFontFamilyName) == "Aurebesh" && failed.fontPointSize == 20);

  // After a switch, losing the font must not leave the built-in one as its own
  // previous font.
  CrossPointSettings swapped;
  swapped.selectReaderFont("Bitter");
  swapped.selectReaderFont("");
  swapped.swapPreviousReaderFont();
  swapped.clearSdFontFamily();
  assert(swapped.sdFontFamilyName[0] == '\\0' && swapped.previousFontPointSize == 0);

  // A lost font does not come back as the previous font.
  CrossPointSettings again;
  again.selectReaderFont("Bitter");
  again.selectReaderFont("");
  again.selectReaderFont("Bitter");
  again.clearSdFontFamily();
  assert(again.previousFontPointSize == 0);

  // Undoing a failed switch brings back the current font and the history.
  CrossPointSettings undo;
  undo.selectReaderFont("Literata");
  undo.selectReaderFont("Bitter");
  undo.fontPointSize = 18;
  const auto history = undo.readerFontHistory();
  undo.swapPreviousReaderFont();
  undo.clearSdFontFamily();
  undo.restoreReaderFontHistory(history);
  assert(std::string(undo.sdFontFamilyName) == "Bitter" && undo.fontPointSize == 18);
  undo.swapPreviousReaderFont();
  assert(std::string(undo.sdFontFamilyName) == "Literata" && undo.fontPointSize == 14);

  // An image page and the text page after it can share one offset.
  const TextAnchor image{{100, 0}};
  const TextAnchor second{{100, 1}};
  const TextAnchor text{{100}};
  assert(image.resolve(4, 5) == 4 && second.resolve(4, 6) == 5 && text.resolve(4, 6) == 6);
  assert(second.resolve(7, 7) == 7 && text.resolve(7, 7) == 7 && "one page at the offset in the other layout");
  assert(image.buildTarget() == 100 && second.buildTarget() == 101 && text.buildTarget() == 101);

  // An image page is found without laying out the rest of an image-only chapter.
  assert(!second.isWithin(4, 4) && second.isWithin(4, 5) && second.isWithin(4, 9));
  assert(!text.isWithin(4, 9) && "the last page is only known past the offset");

  // A name that does not fit is cut, never left unterminated.
  s.selectReaderFont(std::string(60, 'x').c_str());
  assert(strlen(s.sdFontFamilyName) == sizeof(s.sdFontFamilyName) - 1);
  return 0;
}}
"""

with tempfile.TemporaryDirectory(prefix="previous-reader-font-") as directory:
    source = Path(directory) / "test.cpp"
    executable = Path(directory) / "test"
    source.write_text(program)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra", f"-I{ROOT / 'src'}", str(source), "-o",
                    str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("Previous reader font regression checks passed")
