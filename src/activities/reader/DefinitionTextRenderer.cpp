#include "DefinitionTextRenderer.h"

#include <Arduino.h>
#include <Bitmap.h>
#include <DictIndex.h>
#include <FontCacheManager.h>
#include <FontDecompressor.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <Utf8.h>

#include <algorithm>
#include <cassert>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "components/themes/BaseTheme.h"
#include "fontIds.h"

namespace DefinitionText {

namespace {

// U+E000, the converter's picture marker.
constexpr char kPictureMarker[] = "\xee\x80\x80";

// One rendered line is bounded by screen width (~25-40 CJK chars); 512 bytes is generous.
// Remainders longer than this skip the "fits on one line" fast path -- they could never fit.
constexpr size_t LINE_BUF_CAP = 512;
constexpr char kBlockHeadingPrefix[] =
    "\x1f"
    "H";
constexpr char kBoldLinePrefix[] =
    "\x1f"
    "B";
constexpr char kItalicLinePrefix[] =
    "\x1f"
    "I";

void trim(std::string& text) {
  const size_t first = text.find_first_not_of(" \t\r\n");
  if (first == std::string::npos) {
    text.clear();
    return;
  }
  const size_t last = text.find_last_not_of(" \t\r\n");
  text = text.substr(first, last - first + 1);
}

bool isKanaOnly(const std::string& text) {
  bool hasKana = false;
  for (size_t i = 0; i < text.size();) {
    const uint32_t cp = utf8DecodeAt(text, i);
    if (cp < 0x3040 || cp > 0x30FF) return false;
    hasKana = true;
  }
  return hasKana;
}

std::string uppercase(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](const char c) { return static_cast<char>(std::toupper(static_cast<unsigned char>(c))); });
  return text;
}

std::string lowercase(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](const char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
  return text;
}

std::string formatTag(std::string tag) {
  trim(tag);
  const std::string lower = lowercase(tag);
  if (!lower.empty() && std::all_of(lower.begin(), lower.end(), [](const unsigned char c) { return std::isdigit(c); }))
    return {};
  if (lower.rfind("5-dan", 0) == 0) return "5-DAN VERB" + uppercase(tag.substr(5));
  if (lower.rfind("1-dan", 0) == 0) return "1-DAN VERB" + uppercase(tag.substr(5));
  if (lower == "suru") return "SURU VERB";
  if (lower == "kuru") return "KURU VERB";
  return uppercase(tag);
}

std::string formatGrammarLevel(std::string level) {
  trim(level);
  if (level == "上級編") return "Advanced grammar";
  if (level == "中級編") return "Intermediate grammar";
  if (level == "基本") return "Basic grammar";
  return uppercase(level);
}

bool containsJapanese(const std::string& text, size_t startOffset, size_t end);

void formatGrammarBody(std::string& text, const std::string& headword) {
  enum class Section : uint8_t { None, Explanation, Meaning, Examples, Connection };

  std::string formatted;
  formatted.reserve(text.size());
  std::string grammarHeadword = headword;
  Section section = Section::None;
  int exampleNumber = 0;
  int patternNumber = 0;
  const auto appendLine = [&formatted](const std::string& line) {
    if (!formatted.empty()) formatted.push_back('\n');
    formatted += line;
  };
  const auto appendHeading = [&](const char* heading) {
    if (!formatted.empty() && formatted.back() != '\n') {
      appendLine("");
      appendLine("");
    }
    appendLine(std::string(kBlockHeadingPrefix) + heading);
  };
  const auto stripExampleLabel = [](std::string& line) {
    if (line.empty() || line.front() != '(') return;
    const size_t close = line.find(").");
    if (close == std::string::npos) return;
    line.erase(0, close + 2);
    trim(line);
    while (line.rfind("\xe3\x80\x80", 0) == 0) line.erase(0, 3);  // Japanese full-width space.
  };

  // Only the Dictionary of Japanese Grammar has [解説]-style sections. Any other grammar
  // dictionary (Bunpro's 〖 Meaning 〗 headings) keeps its own lines.
  const bool sectioned = text.find("[\xe8\xa7\xa3\xe8\xaa\xac]") != std::string::npos ||  // [解説]
                         text.find("[\xe6\x84\x8f\xe5\x91\xb3]") != std::string::npos ||  // [意味]
                         text.find("[\xe6\x8e\xa5\xe7\xb6\x9a]") != std::string::npos ||  // [接続]
                         text.find("[\xe4\xbe\x8b\xe6\x96\x87") != std::string::npos;     // [例文
  static constexpr char kLenticularOpen[] = "\xe3\x80\x96";                               // 〖
  static constexpr char kLenticularClose[] = "\xe3\x80\x97";                              // 〗

  size_t pos = 0;
  while (pos <= text.size()) {
    const size_t end = text.find('\n', pos);
    std::string line = text.substr(pos, end == std::string::npos ? text.size() - pos : end - pos);
    trim(line);
    pos = end == std::string::npos ? text.size() + 1 : end + 1;
    if (line.empty()) continue;
    if (line == "---") {
      section = Section::None;
      if (!sectioned && !formatted.empty()) appendLine("");
      continue;
    }
    if (!sectioned) {
      const size_t closeAt = line.size() >= 6 ? line.size() - 3 : std::string::npos;
      if (line.rfind(kLenticularOpen, 0) == 0 && closeAt != std::string::npos &&
          line.compare(closeAt, 3, kLenticularClose) == 0) {
        std::string heading = line.substr(3, closeAt - 3);
        trim(heading);
        appendHeading(heading.c_str());
      } else {
        appendLine(line);
      }
      continue;
    }
    if (line.rfind("文法項目 |", 0) == 0) {
      if (grammarHeadword.empty()) {
        const size_t firstPipe = line.find('|');
        const size_t lastPipe = line.rfind('|');
        if (firstPipe != std::string::npos && lastPipe > firstPipe) {
          grammarHeadword = line.substr(firstPipe + 1, lastPipe - firstPipe - 1);
          trim(grammarHeadword);
        }
      }
      section = Section::None;
      continue;
    }

    if (line == "[解説]") {
      section = Section::Explanation;
      appendHeading("解説 · EXPLANATION");
      continue;
    }
    if (line == "[意味]") {
      section = Section::Meaning;
      appendHeading("意味 · MEANING");
      continue;
    }
    if (line == "[例文A]" || line == "[例文B]") {
      if (section != Section::Examples) appendHeading("例文 · EXAMPLES");
      section = Section::Examples;
      continue;
    }
    if (line == "[接続]") {
      section = Section::Connection;
      appendHeading("接続 · PATTERN");
      continue;
    }

    switch (section) {
      case Section::Explanation: {
        if (!grammarHeadword.empty() && line.rfind(grammarHeadword, 0) == 0) {
          line.erase(0, grammarHeadword.size());
          trim(line);
          if (!line.empty() && line.front() == '(') {
            const size_t close = line.find(')');
            if (close != std::string::npos) {
              line.erase(0, close + 1);
              trim(line);
            }
          }
        }
        appendLine(line);
        break;
      }
      case Section::Meaning: {
        size_t semicolon = 0;
        while ((semicolon = line.find(';', semicolon)) != std::string::npos) {
          line.replace(semicolon, 1, " \xc2\xb7");
          semicolon += 3;
        }
        appendLine(std::string(kItalicLinePrefix) + line);
        break;
      }
      case Section::Examples:
        if (containsJapanese(line, 0, line.size())) {
          stripExampleLabel(line);
          if (exampleNumber > 0) appendLine("");
          const char label = static_cast<char>('a' + exampleNumber++ % 26);
          appendLine(std::string(1, label) + ")" + line);
        } else {
          appendLine(std::string(kItalicLinePrefix) + "   " + line);
        }
        break;
      case Section::Connection: {
        std::vector<std::string> cells;
        size_t cellStart = 0;
        while (cellStart <= line.size()) {
          const size_t pipe = line.find('|', cellStart);
          std::string cell =
              line.substr(cellStart, pipe == std::string::npos ? line.size() - cellStart : pipe - cellStart);
          trim(cell);
          if (!cell.empty()) cells.push_back(std::move(cell));
          if (pipe == std::string::npos) break;
          cellStart = pipe + 1;
        }
        if (cells.empty()) break;
        const size_t romanEnd = cells.front().find(')');
        if (!cells.front().empty() && cells.front().front() == '(' && romanEnd != std::string::npos) {
          cells.front().erase(0, romanEnd + 1);
          trim(cells.front());
          if (patternNumber > 0) appendLine("");
          std::string pattern = std::to_string(++patternNumber) + ". " + cells.front();
          if (cells.size() > 1) pattern += " + " + cells[1];
          appendLine(std::string(kBoldLinePrefix) + pattern);
          if (cells.size() > 2) appendLine(std::string(kItalicLinePrefix) + "   " + cells[2]);
        } else {
          appendLine("   " + cells.front());
          if (cells.size() > 1) appendLine(std::string(kItalicLinePrefix) + "   " + cells[1]);
        }
        break;
      }
      case Section::None:
        break;
    }
  }

  text = std::move(formatted);
#ifndef NDEBUG
  assert(text.find("文法項目 |") == std::string::npos);
  assert(text.find("[例文") == std::string::npos);
  assert(text.find("[接続]") == std::string::npos);
#endif
}

// Parses a sense's tag line: `[noun] [kana] 〔一連 only〕`. The trailing 〔…〕 restricts the
// sense to some spellings and goes to `restriction`. Tags already in `exclude` (an earlier
// " · "-joined list) are skipped, so a sense repeats only what differs from the header.
bool parseTags(const std::string& line, const size_t start, std::string& grammar, std::string* restriction = nullptr,
               const std::string* exclude = nullptr) {
  static constexpr char kRestrictOpen[] = "\xe3\x80\x94";
  static constexpr char kRestrictClose[] = "\xe3\x80\x95";
  static constexpr char kSeparator[] = " \xc2\xb7 ";
  grammar.clear();
  if (restriction) restriction->clear();
  bool any = false;
  size_t pos = start;
  while (pos < line.size()) {
    while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) pos++;
    if (pos == line.size()) return any;
    if (line.compare(pos, sizeof(kRestrictOpen) - 1, kRestrictOpen) == 0) {
      const size_t close = line.find(kRestrictClose, pos);
      if (close == std::string::npos) return false;
      if (restriction) {
        *restriction = line.substr(pos + sizeof(kRestrictOpen) - 1, close - pos - (sizeof(kRestrictOpen) - 1));
        trim(*restriction);
      }
      any = true;
      pos = close + sizeof(kRestrictClose) - 1;
      continue;
    }
    if (line[pos] != '[') return false;
    const size_t close = line.find(']', pos + 1);
    if (close == std::string::npos) return false;
    std::string formatted = formatTag(line.substr(pos + 1, close - pos - 1));
    any = true;
    const bool repeated =
        exclude && (std::string(kSeparator) + *exclude + kSeparator).find(kSeparator + formatted + kSeparator) !=
                       std::string::npos;
    if (!formatted.empty() && !repeated) {
      if (!grammar.empty()) grammar += kSeparator;
      grammar += formatted;
    }
    pos = close + 1;
  }
  return any;
}

bool containsJapanese(const std::string& text, const size_t startOffset = 0, size_t end = std::string::npos) {
  const std::string_view range = std::string_view(text).substr(0, std::min(end, text.size()));
  for (size_t i = startOffset; i < range.size();) {
    const uint32_t cp = utf8DecodeAt(range, i);
    if ((cp >= 0x3040 && cp <= 0x30FF) || (cp >= 0x3400 && cp <= 0x9FFF) || (cp >= 0xFF66 && cp <= 0xFF9F)) return true;
  }
  return false;
}

bool isNumberedSense(const std::string& text, size_t start, const size_t end) {
  while (start < end && (text[start] == ' ' || text[start] == '\t')) start++;
  const size_t digits = start;
  while (start < end && text[start] >= '0' && text[start] <= '9') start++;
  return start > digits && start + 1 < end && text[start] == '.' && text[start + 1] == ' ';
}

// 75% of the selected lookup size: the grammar tags read as an annotation to the reading.
constexpr uint16_t METADATA_COMPACT_SCALE = 192;

// One wrapped metadata line is bounded by the panel width; 192 bytes covers a full line of kana
// or of `·`-joined Latin tags, so the line buffer stays on the stack and costs no heap per render.
constexpr size_t METADATA_LINE_CAP = 192;

// Would breaking at `end` leave the tag separator alone at the start of the next line?
bool orphansSeparator(const std::string& text, size_t end) {
  static constexpr char kMiddot[] = "\xc2\xb7";
  while (end < text.size() && text[end] == ' ') end++;
  if (text.compare(end, sizeof(kMiddot) - 1, kMiddot) != 0) return false;
  const size_t after = end + sizeof(kMiddot) - 1;
  return after == text.size() || text[after] == ' ';
}

// Longest prefix of `text` from `start` that fits `maxWidth`, cut at the last fitting space so
// the ` · `-joined tags stay whole. Text without a usable space break (a kana reading, or a tag
// wider than the panel) breaks per character. `out` receives the drawable, null-terminated line;
// the return value is where the next line starts.
size_t wrapMetadataLine(const GfxRenderer& renderer, const int fontId, const uint16_t scale, const std::string& text,
                        const size_t start, const int maxWidth, char* out, const size_t outCap) {
  out[0] = '\0';
  size_t bestEnd = std::string::npos;
  size_t cleanEnd = std::string::npos;  // longest fitting break that keeps the separator at line end
  size_t candidate = start;
  while (candidate <= text.size()) {
    const size_t space = text.find(' ', candidate);
    const size_t end = space == std::string::npos ? text.size() : space;
    if (end - start >= outCap) break;
    if (end > start) {
      memcpy(out, text.data() + start, end - start);
      out[end - start] = '\0';
      if (renderer.getTextWidthScaled(fontId, out, scale) > maxWidth) break;
      bestEnd = end;
      if (!orphansSeparator(text, end)) cleanEnd = end;
    }
    if (space == std::string::npos) break;
    candidate = space + 1;
  }
  if (cleanEnd != std::string::npos) bestEnd = cleanEnd;

  if (bestEnd != std::string::npos) {
    memcpy(out, text.data() + start, bestEnd - start);
    out[bestEnd - start] = '\0';
    size_t next = bestEnd;
    while (next < text.size() && text[next] == ' ') next++;
    return next;
  }

  size_t len = 0;
  size_t pos = start;
  while (pos < text.size()) {
    size_t charLen = utf8CharLength(static_cast<unsigned char>(text[pos]));
    if (charLen > text.size() - pos) charLen = text.size() - pos;
    if (len + charLen + 1 > outCap) break;
    memcpy(out + len, text.data() + pos, charLen);
    out[len + charLen] = '\0';
    // The first character always goes on the line: a glyph wider than the panel would
    // otherwise stall the caller's loop forever.
    if (len > 0 && renderer.getTextWidthScaled(fontId, out, scale) > maxWidth) {
      out[len] = '\0';
      break;
    }
    len += charLen;
    pos += charLen;
  }
  return pos;
}

// Wrap one metadata field to `maxWidth`, drawing the lines inside [clipTop, clipBottom) when
// `draw` is set. `y` advances past the field either way; the return value is its line count.
// Pixels kept above a reading that carries a pitch line.
constexpr int kPitchRoom = 7;

// The pitch pattern of `reading` with its downstep after mora `downstep` (0 = none, heiban): the
// first mora is low unless the downstep is after it, and the morae up to the downstep are high. A
// line runs over the high morae and drops at the downstep. Small kana join the mora before them.
void drawPitchAccent(const GfxRenderer& renderer, const int fontId, const uint16_t scale, const std::string& reading,
                     const int downstep, const int x, const int top) {
  // Mora boundaries as byte offsets; kana only, or the pattern means nothing.
  size_t bounds[33];
  int morae = 0;
  bounds[0] = 0;
  for (size_t i = 0; i < reading.size();) {
    const uint32_t cp = utf8DecodeAt(reading, i);
    const bool kana = (cp >= 0x3041 && cp <= 0x309F) || (cp >= 0x30A0 && cp <= 0x30FF);
    if (!kana) return;
    static constexpr uint32_t kSmall[] = {0x3041, 0x3043, 0x3045, 0x3047, 0x3049, 0x3083, 0x3085, 0x3087, 0x308E,
                                          0x30A1, 0x30A3, 0x30A5, 0x30A7, 0x30A9, 0x30E3, 0x30E5, 0x30E7, 0x30EE};
    const bool small = std::find(std::begin(kSmall), std::end(kSmall), cp) != std::end(kSmall);
    if (!small || morae == 0) {
      if (morae == 32) return;
      morae++;
    }
    bounds[morae] = i;
  }
  if (morae == 0 || downstep < 0 || downstep > morae) return;
  char prefix[100];
  const auto xAt = [&](const int mora) {
    const size_t len = std::min(bounds[mora], sizeof(prefix) - 1);
    std::memcpy(prefix, reading.data(), len);
    prefix[len] = '\0';
    return x + renderer.getTextWidthScaled(fontId, prefix, scale);
  };
  const int firstHigh = downstep == 1 ? 0 : 1;
  const int lastHigh = downstep == 0 ? morae : downstep;  // high morae are [firstHigh, lastHigh)
  if (firstHigh >= lastHigh) return;
  // Above the kana with a little air, inset so neighbouring morae do not touch the ends.
  const int y = top - 1;
  const int x1 = xAt(firstHigh) + 2;
  const int x2 = xAt(lastHigh) - 2;
  const int hook = std::max(8, renderer.getLineHeightScaled(fontId, scale) / 3);
  renderer.drawLine(x1, y, x2, y, 2, true);
  if (firstHigh > 0) renderer.drawLine(x1, y, x1, y + hook, 2, true);         // the rise after a low first mora
  if (downstep > 0) renderer.drawLine(x2 - 1, y, x2 - 1, y + hook, 2, true);  // the drop
}

int layoutMetadataField(const GfxRenderer& renderer, const std::string& text, const int fontId, const uint16_t scale,
                        const int x, int& y, const int maxWidth, const int clipTop, const int clipBottom,
                        const bool draw) {
  if (text.empty()) return 0;
  const int lineHeight = renderer.getLineHeightScaled(fontId, scale);
  char line[METADATA_LINE_CAP];
  int lines = 0;
  size_t pos = 0;
  while (pos < text.size()) {
    const size_t next = wrapMetadataLine(renderer, fontId, scale, text, pos, maxWidth, line, sizeof(line));
    if (next <= pos) break;
    pos = next;
    if (draw && line[0] != '\0' && y >= clipTop && y < clipBottom)
      renderer.drawTextScaled(fontId, x, y, line, scale, true);
    y += lineHeight;
    lines++;
  }
  return lines;
}
}  // namespace

std::string readingText(const std::string& reading) {
  const size_t sep = reading.find(kPitchSeparator);
  return sep == std::string::npos ? reading : reading.substr(0, sep);
}

void extractEntryMetadata(std::string& text, const std::string& fallbackHeadword, EntryMetadata& metadata) {
  metadata = {};
  bool grammarEntry = false;
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n'))
    text.erase(0, 1);

  // A merged dictionary file names each entry's source on a first line led by U+E001.
  static constexpr char kSourceMarker[] = "\xee\x80\x81";
  if (text.compare(0, sizeof(kSourceMarker) - 1, kSourceMarker) == 0) {
    const size_t lineEnd = text.find('\n');
    metadata.source =
        text.substr(sizeof(kSourceMarker) - 1,
                    lineEnd == std::string::npos ? std::string::npos : lineEnd - (sizeof(kSourceMarker) - 1));
    trim(metadata.source);
    text.erase(0, lineEnd == std::string::npos ? text.size() : lineEnd + 1);
  }

  static constexpr char kOpen[] = "\xe3\x80\x90";
  static constexpr char kClose[] = "\xe3\x80\x91";
  for (int pass = 0; pass < 3 && !text.empty(); pass++) {
    const size_t lineEnd = text.find('\n');
    const size_t lineLength = lineEnd == std::string::npos ? text.size() : lineEnd;
    std::string firstLine = text.substr(0, lineLength);
    trim(firstLine);
    const bool sourceLine = firstLine.find("JMdict") != std::string::npos ||
                            firstLine.find("JMnedict") != std::string::npos ||
                            firstLine.find("Tatoeba") != std::string::npos;
    const size_t marker = firstLine.find(kOpen);
    if (sourceLine) {
      const size_t sourceEnd = std::min({marker, firstLine.find('['), firstLine.find('=')});
      metadata.source = firstLine.substr(0, sourceEnd);
      trim(metadata.source);
    }
    static constexpr char kGrammarHeader[] = "文法項目 |";
    if (firstLine.rfind(kGrammarHeader, 0) == 0) {
      const size_t levelPipe = firstLine.rfind('|');
      if (levelPipe != std::string::npos) metadata.source = formatGrammarLevel(firstLine.substr(levelPipe + 1));
      text.erase(0, lineEnd == std::string::npos ? text.size() : lineEnd + 1);
      while (!text.empty() &&
             (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n'))
        text.erase(0, 1);
      grammarEntry = true;
      break;
    }
    if (marker != std::string::npos) {
      const size_t close = firstLine.find(kClose, marker + sizeof(kOpen) - 1);
      if (close != std::string::npos) {
        metadata.reading = firstLine.substr(marker + sizeof(kOpen) - 1, close - marker - (sizeof(kOpen) - 1));
        static constexpr char kFuriOpen[] = "\xef\xbd\x9b";   // ｛
        static constexpr char kFuriClose[] = "\xef\xbd\x9d";  // ｝
        const size_t afterClose = close + sizeof(kClose) - 1;
        size_t tail = afterClose;
        if (firstLine.compare(afterClose, sizeof(kFuriOpen) - 1, kFuriOpen) == 0) {
          const size_t from = afterClose + sizeof(kFuriOpen) - 1;
          const size_t to = firstLine.find(kFuriClose, from);
          if (to != std::string::npos) {
            metadata.furigana = firstLine.substr(from, to - from);
            tail = to + sizeof(kFuriClose) - 1;
          }
        }
        static constexpr char kPitchOpen[] = "\xef\xbd\x9f";   // ｟
        static constexpr char kPitchClose[] = "\xef\xbd\xa0";  // ｠
        if (firstLine.compare(tail, sizeof(kPitchOpen) - 1, kPitchOpen) == 0) {
          const size_t from = tail + sizeof(kPitchOpen) - 1;
          const size_t to = firstLine.find(kPitchClose, from);
          if (to != std::string::npos && to > from) {
            metadata.reading += kPitchSeparator;
            metadata.reading.append(firstLine, from, to - from);
          }
        }
        text.erase(0, lineEnd == std::string::npos ? text.size() : lineEnd + 1);
        while (!text.empty() &&
               (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n'))
          text.erase(0, 1);
        continue;
      }
    }

    const size_t tagStart = firstLine.find('[');
    std::string grammar;
    std::string restriction;
    if (tagStart != std::string::npos && parseTags(firstLine, tagStart, grammar, &restriction) && !grammar.empty() &&
        (sourceLine || tagStart == 0)) {
      metadata.grammar = std::move(grammar);
      text.erase(0, lineEnd == std::string::npos ? text.size() : lineEnd + 1);
      while (!text.empty() &&
             (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n'))
        text.erase(0, 1);
      // The restriction belongs to the first sense, not the whole entry.
      if (!restriction.empty()) text.insert(0, "\xe3\x80\x94" + restriction + "\xe3\x80\x95\n");
      continue;
    }

    // The generated dictionary sometimes puts a source-only line (e.g. `JMdict= 思う`) before
    // the reading marker on the next line. It is panel chrome, not part of the definition body.
    if (sourceLine && tagStart == std::string::npos && marker == std::string::npos) {
      text.erase(0, lineEnd == std::string::npos ? text.size() : lineEnd + 1);
      while (!text.empty() &&
             (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n'))
        text.erase(0, 1);
      continue;
    }
    break;
  }

  if (!grammarEntry && metadata.reading.empty() && isKanaOnly(fallbackHeadword)) metadata.reading = fallbackHeadword;
}

void formatEntryBody(std::string& text, const std::string& omitLeading, const std::string& headerGrammar,
                     const bool nameEntry) {
  if (text.empty()) return;
  if (!omitLeading.empty()) {
    formatGrammarBody(text, omitLeading);
    return;
  }

  static constexpr char kGrammarSeparator[] = "\n\n— Grammar: ";
  const size_t grammarAt = text.find(kGrammarSeparator);
  if (grammarAt != std::string::npos) {
    std::string grammar = text.substr(grammarAt + 2);
    text.erase(grammarAt);
    formatEntryBody(text, {}, headerGrammar);
    formatGrammarBody(grammar, {});
    if (!text.empty() && !grammar.empty()) text += "\n\n";
    text += grammar;
#ifndef NDEBUG
    assert(text.find(kGrammarSeparator) == std::string::npos);
#endif
    return;
  }

  std::string formatted;
  formatted.reserve(text.size() + 64);
  std::string glosses;
  std::string previousTags = headerGrammar;
  std::string pendingTagNote;  // goes under the next numbered sense
  int senseNumber = 1;
  int nameNumber = 1;
  static constexpr char kBullet[] = "\xe2\x80\xa2";
  // Without bullets an entry is either a names-slot entry (each line a reading, numbered) or a
  // dictionary that writes its own layout (①, ㊀, headings), kept line for line.
  const bool hasBullets = text.find(kBullet) != std::string::npos;
  const bool isNameDictionary = !hasBullets && nameEntry;
  const bool keepLayout = !hasBullets && !nameEntry;
  bool inExample = false;  // keepLayout: the previous line was an example

  const auto appendLine = [&formatted](const std::string& line) {
    if (!formatted.empty()) formatted.push_back('\n');
    formatted += line;
  };
  const auto flushGlosses = [&] {
    if (glosses.empty()) return;
    appendLine(std::to_string(senseNumber++) + ". " + glosses);
    glosses.clear();
    if (!pendingTagNote.empty()) {
      appendLine(pendingTagNote);
      pendingTagNote.clear();
    }
  };

  size_t pos = 0;
  bool firstContentLine = true;
  while (pos <= text.size()) {
    const size_t end = text.find('\n', pos);
    std::string line = text.substr(pos, end == std::string::npos ? text.size() - pos : end - pos);
    trim(line);
    pos = end == std::string::npos ? text.size() + 1 : end + 1;

    if (line.empty()) {
      flushGlosses();
      size_t next = pos;
      std::string nextLine;
      while (next <= text.size()) {
        const size_t nextEnd = text.find('\n', next);
        nextLine = text.substr(next, nextEnd == std::string::npos ? text.size() - next : nextEnd - next);
        trim(nextLine);
        if (!nextLine.empty()) break;
        next = nextEnd == std::string::npos ? text.size() + 1 : nextEnd + 1;
      }
      if (!formatted.empty() && formatted.back() != '\n' && nextLine.compare(0, sizeof(kBullet) - 1, kBullet) == 0) {
        appendLine("");
      }
      continue;
    }

    if (firstContentLine && !omitLeading.empty() && line == omitLeading) {
      firstContentLine = false;
      continue;
    }
    firstContentLine = false;

    // A picture keeps its own line, unnumbered: drawWrapped() reads the marker at line start.
    if (line.compare(0, sizeof(kPictureMarker) - 1, kPictureMarker) == 0) {
      flushGlosses();
      appendLine(line);
      continue;
    }

    if (line == "---") {
      flushGlosses();
      if (!formatted.empty() && formatted.back() != '\n') appendLine("");
      continue;
    }

    if (keepLayout) {
      // Example lines keep the example style: ▶ marks them in 研究社, and 中日大辞典 sets each one
      // as "〔…～…〕translation", the bracket holding the phrase with ～ for the headword.
      static constexpr char kTriangle[] = "\xe2\x96\xb6";   // ▶
      static constexpr char kTortoise[] = "\xe3\x80\x94";   // 〔
      static constexpr char kWaveDash[] = "\xef\xbd\x9e";   // ～
      static constexpr char kMiddleDot[] = "\xe3\x83\xbb";  // ・ a further example under ▶
      const bool triangle = line.compare(0, sizeof(kTriangle) - 1, kTriangle) == 0;
      if (triangle || (inExample && line.compare(0, sizeof(kMiddleDot) - 1, kMiddleDot) == 0)) {
        std::string example = line.substr(triangle ? sizeof(kTriangle) - 1 : sizeof(kMiddleDot) - 1);
        trim(example);
        appendLine("  \xe2\x94\x82 " + example);
        inExample = true;
        continue;
      }
      inExample = false;
      if (line.compare(0, sizeof(kTortoise) - 1, kTortoise) == 0 && line.find(kWaveDash) != std::string::npos &&
          line.find(kWaveDash) < line.find("\xe3\x80\x95")) {
        appendLine("  \xe2\x94\x82 " + line);
      } else {
        appendLine(line);
      }
      continue;
    }

    // Name dictionaries already provide numbered entries. Keep those as ordinary numbered
    // senses instead of treating them as Japanese/English example pairs with a divider.
    if (isNumberedSense(line, 0, line.size())) {
      flushGlosses();
      appendLine(line);
      continue;
    }

    if (line.compare(0, sizeof(kBullet) - 1, kBullet) == 0) {
      std::string gloss = line.substr(sizeof(kBullet) - 1);
      trim(gloss);
      if (!gloss.empty()) {
        if (!glosses.empty()) glosses += " \xc2\xb7 ";
        glosses += gloss;
      }
      continue;
    }

    static constexpr char kArrow[] = "\xe2\x86\x92";
    if (line.compare(0, sizeof(kArrow) - 1, kArrow) == 0) {
      flushGlosses();
      std::string note = line.substr(sizeof(kArrow) - 1);
      trim(note);
      if (note.rfind("Note:", 0) == 0) {
        note.erase(0, sizeof("Note:") - 1);
        trim(note);
      }
      appendLine(std::string(kArrow) + " " + note);
      continue;
    }

    // Source/readings belong in the panel chrome. The first one is normally removed by
    // extractEntryMetadata(); this also keeps merged sibling entries from leaking their headers.
    if (line.find("JMdict") != std::string::npos || line.find("JMnedict") != std::string::npos ||
        line.find("Tatoeba") != std::string::npos || line.find("【") != std::string::npos) {
      flushGlosses();
      continue;
    }

    // Converted Jitendex marks explanatory glosses with an "Explanation" label glued to the text.
    static constexpr char kExplanationLabel[] = "Explanation";
    constexpr size_t kExplanationLabelLen = sizeof(kExplanationLabel) - 1;
    if (line.size() > kExplanationLabelLen && line.compare(0, kExplanationLabelLen, kExplanationLabel) == 0 &&
        line[kExplanationLabelLen] != ' ') {
      flushGlosses();
      std::string note = line.substr(kExplanationLabelLen);
      trim(note);
      appendLine(std::string(kItalicLinePrefix) + "   " + note);
      continue;
    }

    if (isNameDictionary) {
      flushGlosses();
      // A labelled line ("In this book: くりはら", "この本では：くりはら") is a note, set like an
      // example, not a reading to number: name readings never hold a colon.
      if (line.find(": ") != std::string::npos || line.find("\xef\xbc\x9a") != std::string::npos) {  // ：
        appendLine("  \xe2\x94\x82 " + line);
        continue;
      }
      if (isNumberedSense(line, 0, line.size())) {
        appendLine(line);
        size_t numberEnd = 0;
        int existingNumber = 0;
        while (numberEnd < line.size() && line[numberEnd] >= '0' && line[numberEnd] <= '9') {
          existingNumber = existingNumber * 10 + (line[numberEnd] - '0');
          numberEnd++;
        }
        if (numberEnd > 0) nameNumber = std::max(nameNumber, existingNumber + 1);
      } else {
        appendLine(std::to_string(nameNumber++) + ". " + line);
      }
      continue;
    }
    // A sense's own tag line: show only the tags its predecessor did not have, plus any
    // spelling restriction, as a note under that sense's glosses.
    std::string senseTags;
    std::string restriction;
    if ((line.front() == '[' || line.rfind("\xe3\x80\x94", 0) == 0) &&
        parseTags(line, 0, senseTags, &restriction, &previousTags)) {
      flushGlosses();
      std::string allTags;
      parseTags(line, 0, allTags);
      if (!allTags.empty()) previousTags = std::move(allTags);
      if (!restriction.empty()) {
        if (!senseTags.empty()) senseTags += " \xc2\xb7 ";
        senseTags += restriction;
      }
      if (!senseTags.empty()) pendingTagNote = "\xe2\x86\x92 " + senseTags;
      continue;
    }

    flushGlosses();
    // Non-bullet lines in this dictionary are example sentences (the following Latin line is
    // their translation). The renderer uses the Japanese/Latin distinction for regular/italic.
    appendLine("  │ " + line);
  }

  flushGlosses();
  if (!pendingTagNote.empty()) appendLine(pendingTagNote);
  text = std::move(formatted);
}

void prewarmStyledText(GfxRenderer& renderer, const int fontId, const std::string& text) {
  std::string cjk[3];
  std::string latin[3];
  const auto appendByScript = [&text](const size_t start, const size_t end, std::string& cjkOut,
                                      std::string& latinOut) {
    const std::string_view range = std::string_view(text).substr(0, end);
    for (size_t i = start; i < end;) {
      const size_t from = i;
      const uint32_t cp = utf8DecodeAt(range, i);
      (utf8IsCjkCodepoint(cp) ? cjkOut : latinOut).append(text, from, i - from);
    }
  };

  size_t pos = 0;
  while (pos < text.size()) {
    const size_t end = text.find('\n', pos);
    const size_t lineEnd = end == std::string::npos ? text.size() : end;
    const bool blockHeading = text.compare(pos, sizeof(kBlockHeadingPrefix) - 1, kBlockHeadingPrefix) == 0;
    const bool boldLine = text.compare(pos, sizeof(kBoldLinePrefix) - 1, kBoldLinePrefix) == 0;
    const bool italicLine = text.compare(pos, sizeof(kItalicLinePrefix) - 1, kItalicLinePrefix) == 0;
    const size_t contentStart = pos + ((blockHeading || boldLine || italicLine) ? 2 : 0);
    size_t visibleStart = contentStart;
    while (visibleStart < lineEnd && (text[visibleStart] == ' ' || text[visibleStart] == '\t')) visibleStart++;
    static constexpr char kArrow[] = "\xe2\x86\x92";
    const bool note = text.compare(visibleStart, sizeof(kArrow) - 1, kArrow) == 0;
    const bool example = text.compare(contentStart, 6, "  │ ") == 0;
    const bool translation = italicLine || (example && !containsJapanese(text, contentStart, lineEnd));
    const auto style = (blockHeading || boldLine) ? EpdFontFamily::BOLD
                       : (translation || note)    ? EpdFontFamily::ITALIC
                                                  : EpdFontFamily::REGULAR;
    const auto styleIndex = static_cast<uint8_t>(style);
    appendByScript(contentStart, lineEnd, cjk[styleIndex], latin[styleIndex]);
    if (end == std::string::npos) break;
    pos = end + 1;
  }

  const auto* fcm = renderer.getFontCacheManager();
  const auto font = renderer.getFontMap().find(fontId);
  for (uint8_t style = 0; style <= EpdFontFamily::ITALIC; style++) {
    const uint8_t mask = 1 << style;
    renderer.prewarmText(fontId, cjk[style].c_str(), mask);
    // Bold Latin is limited to short labels and patterns. Leaving it on demand keeps the
    // no-SD-fallback path within four slots: CJK+Latin regular, CJK bold, Latin italic.
    if (fcm && font != renderer.getFontMap().end() && style != EpdFontFamily::BOLD && !latin[style].empty()) {
      const auto* data = font->second.getData(static_cast<EpdFontFamily::Style>(style));
      if (auto* decompressor = fcm->getDecompressor()) decompressor->prewarmCache(data, latin[style].c_str());
    }
  }
}

int entryMetadataLineCount(const GfxRenderer& renderer, const Rect& body, const int fontId, const uint16_t scale,
                           const EntryMetadata& metadata) {
  int y = 0;
  int lines =
      layoutMetadataField(renderer, readingText(metadata.reading), fontId, scale, 0, y, body.width, 0, 0, false);
  if (lines == 1 && metadata.reading.find(kPitchSeparator) != std::string::npos) y += kPitchRoom;
  lines +=
      layoutMetadataField(renderer, metadata.grammar, fontId, METADATA_COMPACT_SCALE, 0, y, body.width, 0, 0, false);
  return lines;
}

int drawEntryMetadata(const GfxRenderer& renderer, const Rect& body, const int fontId, const uint16_t scale,
                      const EntryMetadata& metadata, const int scrollOffset, const int lineHeight) {
  if (metadata.reading.empty() && metadata.grammar.empty()) return body.y;

  const int baseY = body.y;
  const int startY = body.y - scrollOffset * lineHeight;
  const int clipBottom = body.y + body.height;
  int y = startY;
  if (!metadata.reading.empty()) {
    const std::string reading = readingText(metadata.reading);
    const size_t sep = metadata.reading.find(kPitchSeparator);
    const int lineTop = y;
    const bool oneLine = renderer.getTextWidthScaled(fontId, reading.c_str(), scale) <= body.width;
    if (sep != std::string::npos && oneLine) y += kPitchRoom;  // room for the line over the morae
    const int textTop = y;
    layoutMetadataField(renderer, reading, fontId, scale, body.x, y, body.width, body.y, clipBottom, true);
    if (sep != std::string::npos && oneLine && lineTop >= body.y && textTop < clipBottom) {
      drawPitchAccent(renderer, fontId, scale, reading, std::atoi(metadata.reading.c_str() + sep + 1), body.x, textTop);
    }
    y += 3;
  }
  if (!metadata.grammar.empty()) {
    layoutMetadataField(renderer, metadata.grammar, fontId, METADATA_COMPACT_SCALE, body.x, y, body.width, body.y,
                        clipBottom, true);
    y += 5;
  }
  return std::min(baseY + (y - startY), clipBottom);
}

// The renderer sends a whole string to the CJK fallback face when it holds one glyph the primary
// lacks, which sets the Latin around a Japanese word in the fallback's own Latin. Measure and draw
// each script run on its own instead. `buf` is cut in place with a NUL and restored, so no copy
// is allocated. Returns the advance in pixels.
int layoutScriptRuns(const GfxRenderer& renderer, const int fontId, std::string& buf, const int x, const int y,
                     const uint16_t scale, const bool draw, const bool black, const EpdFontFamily::Style style) {
  int advance = 0;
  size_t runStart = 0;
  int runCjk = -1;  // unknown until the run's first non-space character
  const auto emitRun = [&](const size_t end) {
    if (end <= runStart) return;
    const char saved = buf[end];
    buf[end] = '\0';
    const char* run = buf.c_str() + runStart;
    if (draw) renderer.drawTextScaled(fontId, x + advance, y, run, scale, black, style);
    advance += renderer.getTextWidthScaled(fontId, run, scale, style);
    buf[end] = saved;
    runStart = end;
  };
  for (size_t pos = 0; pos < buf.size();) {
    const size_t from = pos;
    const uint32_t cp = utf8DecodeAt(buf, pos);
    if (cp != ' ') {
      const int cjk = utf8IsCjkCodepoint(cp) ? 1 : 0;
      if (runCjk >= 0 && cjk != runCjk) emitRun(from);
      runCjk = cjk;
    }
  }
  emitRun(buf.size());
  return advance;
}

// Streams one dictionary picture from the card into the framebuffer; the reader keeps no copy.
static void drawPicture(const GfxRenderer& renderer, const char* name, const int x, const int y, const int width,
                        const int height) {
  const char* idx = DictIndex::vocabIdxPath();
  const char* slash = idx ? strrchr(idx, '/') : nullptr;
  if (!slash) return;
  char path[96];
  const int written = snprintf(path, sizeof(path), "%.*s/images/%s", static_cast<int>(slash - idx), idx, name);
  if (written < 0 || static_cast<size_t>(written) >= sizeof(path)) {
    LOG_ERR("DEF", "Picture path too long: %s", name);
    return;
  }
  HalFile file;
  if (!Storage.openFileForRead("DEFIMG", path, file)) return;
  // Heap, not stack: the reader carries a 256-byte palette table.
  auto bitmap = makeUniqueNoThrow<Bitmap>(file, /*dithering=*/false);
  if (!bitmap) {
    LOG_ERR("DEFIMG", "OOM: bitmap reader");
    return;
  }
  if (bitmap->parseHeaders() != BmpReaderError::Ok) {
    LOG_ERR("DEFIMG", "Bad picture %s", path);
    return;
  }
  bitmap->setEvenLevels(true);  // already reduced to the four panel grays
  renderer.drawBitmap(*bitmap, x, y, width, height, 0, 0, false, false, /*ditherGrays=*/true);
}

// Lays out a picture line (the text after the marker is "<w>x<h> <file>") as a block of whole
// lines, keeping it on one page when the caller pages by pageLines.
static void placePicture(const GfxRenderer& renderer, const std::string& text, const size_t specStart,
                         const size_t paraEnd, const int textX, const int lineHeight, const int maxWidth,
                         const int maxY, const int scrollOffset, const bool draw, const int pageLines,
                         const int pageLineOffset, int& lineIndex, int& defY, WrapResult& out) {
  char spec[64];
  const size_t len = std::min(paraEnd - specStart, sizeof(spec) - 1);
  memcpy(spec, text.data() + specStart, len);
  spec[len] = '\0';
  int width = 0;
  int height = 0;
  char name[40];
  if (sscanf(spec, "%dx%d %39s", &width, &height, name) != 3 || width <= 0 || height <= 0) return;
  int drawWidth = std::min(width, maxWidth);
  int drawHeight = height * drawWidth / width;
  if (pageLines > 0 && drawHeight > pageLines * lineHeight) {
    drawWidth = drawWidth * pageLines * lineHeight / drawHeight;
    drawHeight = pageLines * lineHeight;
  }
  const int lines = std::max(1, (drawHeight + lineHeight - 1) / lineHeight);
  if (pageLines > 0) {
    const int pagePos = (pageLineOffset + lineIndex) % pageLines;
    if (pagePos != 0 && pagePos + lines > pageLines) {
      // The rest of this page stays empty; nothing after the picture belongs on it.
      if (lineIndex >= scrollOffset) defY = maxY;
      lineIndex += pageLines - pagePos;
    }
  }
  if (lineIndex >= scrollOffset && defY + lines * lineHeight <= maxY) {
    if (draw) drawPicture(renderer, name, textX + (maxWidth - drawWidth) / 2, defY, drawWidth, drawHeight);
    defY += lines * lineHeight;
    out.linesDrawn += lines;
  }
  lineIndex += lines;
}

WrapResult DrawWrappedImpl(const GfxRenderer& renderer, const int fontId, const std::string& text, const int textX,
                           const int startY, const int lineHeight, const int maxWidth, const int maxY,
                           const int scrollOffset, const uint16_t scale, std::string& lineBuf,
                           std::vector<CharBox>* boxes, const int pageLines, const int pageLineOffset) {
  WrapResult out;
  int defY = startY;
  int lineIndex = 0;

  size_t nlPos = 0;
  while (nlPos <= text.size()) {
    const size_t nextNl = text.find('\n', nlPos);
    const size_t paraEnd = nextNl == std::string::npos ? text.size() : nextNl;
    if (text.compare(nlPos, sizeof(kPictureMarker) - 1, kPictureMarker) == 0) {
      placePicture(renderer, text, nlPos + sizeof(kPictureMarker) - 1, paraEnd, textX, lineHeight, maxWidth, maxY,
                   scrollOffset, boxes == nullptr, pageLines, pageLineOffset, lineIndex, defY, out);
      nlPos = nextNl == std::string::npos ? text.size() + 1 : nextNl + 1;
      continue;
    }
    const bool isBlockHeading = text.compare(nlPos, sizeof(kBlockHeadingPrefix) - 1, kBlockHeadingPrefix) == 0;
    const bool isBoldLine = text.compare(nlPos, sizeof(kBoldLinePrefix) - 1, kBoldLinePrefix) == 0;
    const bool isItalicLine = text.compare(nlPos, sizeof(kItalicLinePrefix) - 1, kItalicLinePrefix) == 0;
    const size_t contentStart = nlPos + ((isBlockHeading || isBoldLine || isItalicLine) ? 2 : 0);
    const bool isNote = [&text, contentStart, paraEnd] {
      size_t start = contentStart;
      while (start < paraEnd && (text[start] == ' ' || text[start] == '\t')) start++;
      static constexpr char kArrow[] = "\xe2\x86\x92";
      return text.compare(start, sizeof(kArrow) - 1, kArrow) == 0;
    }();
    const bool isExample = text.find("  │ ", contentStart) == contentStart;
    const bool translation = isItalicLine || (isExample && !containsJapanese(text, contentStart, paraEnd));
    const uint16_t paragraphScale = isBlockHeading ? std::min<uint16_t>(scale, 192) : scale;
    // `black=false` means white in every render mode; it is not a gray brush. The first panel
    // render can still be in a grayscale plane, so keep all text visible there as well.
    const bool paragraphBlack = true;
    const EpdFontFamily::Style paragraphStyle = (isBlockHeading || isBoldLine) ? EpdFontFamily::BOLD
                                                : (translation || isNote)      ? EpdFontFamily::ITALIC
                                                                               : EpdFontFamily::REGULAR;
    const EpdFontFamily::Style measurementStyle = isBoldLine ? EpdFontFamily::REGULAR : paragraphStyle;
    const bool alphaLabel = contentStart + 1 < paraEnd && text[contentStart] >= 'a' && text[contentStart] <= 'z' &&
                            text[contentStart + 1] == ')';
    const bool indented = text.compare(contentStart, 3, "   ") == 0;
    const bool hangingSense = isNumberedSense(text, contentStart, paraEnd) || alphaLabel || indented;
    // Align the example rule with the body text after `1. `; its text starts one space farther in.
    const char* hangingPrefix = isExample ? "1.  " : alphaLabel ? "a)" : indented ? "   " : "1. ";
    const int hangingIndent =
        (hangingSense || isNote || isExample)
            ? renderer.getTextWidthScaled(fontId, hangingPrefix, paragraphScale, EpdFontFamily::REGULAR)
            : 0;
    const int continuationIndent =
        isNote ? hangingIndent + renderer.getTextWidthScaled(fontId, "→ ", paragraphScale, EpdFontFamily::REGULAR)
               : hangingIndent;
    // An example is indented on every line, its first included: the marker is stripped before
    // measuring, so there is no leading prefix to stand in for the indent the way "1. " does on a
    // numbered sense.
    // A note's arrow is drawn on its own (see drawWrappedLine), so all of its text lines up.
    const auto lineIndent = [&](const bool firstLine) {
      return isNote ? continuationIndent : isExample ? hangingIndent : (firstLine ? 0 : continuationIndent);
    };
    const auto availableWidth = [&](const bool firstLine) { return std::max(1, maxWidth - lineIndent(firstLine)); };
    const int exampleRuleX =
        isExample ? textX + renderer.getTextWidthScaled(fontId, "1. ", paragraphScale, EpdFontFamily::REGULAR) : 0;
    static constexpr char kExamplePrefix[] = "  │ ";
    const auto drawWrappedLine = [&](std::string& line, const bool firstLine, const int y, const size_t lineStart) {
      if (boxes) {
        // Collecting draws nothing: it records each CJK character of this visible line.
        const int lineX = textX + lineIndent(firstLine);
        // Each character measured alone and summed: linear in the line, unlike re-measuring prefixes.
        std::string glyph;
        int left = 0;
        for (size_t at = 0; at < line.size();) {
          const auto* start = reinterpret_cast<const unsigned char*>(line.c_str() + at);
          const auto* next = start;
          const uint32_t cp = utf8NextCodepoint(&next);
          const size_t charLen = std::max<size_t>(1, static_cast<size_t>(next - start));
          glyph.assign(line, at, charLen);
          const int right = left + layoutScriptRuns(renderer, fontId, glyph, 0, 0, paragraphScale, /*draw=*/false, true,
                                                    paragraphStyle);
          // Full-width punctuation starts no word: the cursor skips it.
          const bool punctuation = (cp >= 0x3000 && cp <= 0x303F) || (cp >= 0xFF01 && cp <= 0xFF0F) ||
                                   (cp >= 0xFF1A && cp <= 0xFF20) || (cp >= 0xFF3B && cp <= 0xFF40) ||
                                   (cp >= 0xFF5B && cp <= 0xFF65);
          // Never past the reservation: growing the list could abort on a fragmented heap.
          if (utf8IsCjkCodepoint(cp) && !punctuation && boxes->size() < boxes->capacity()) {
            boxes->push_back({static_cast<int16_t>(lineX + left), static_cast<int16_t>(y),
                              static_cast<int16_t>(std::max(1, right - left)), static_cast<int16_t>(lineHeight),
                              static_cast<uint32_t>(lineStart + at)});
          }
          left = right;
          at += charLen;
        }
        return;
      }
      // Drawn apart from the text: the renderer routes a whole string to the CJK fallback when
      // one glyph is missing, and the serif face has no arrow.
      if (isNote && firstLine) {
        renderer.drawTextScaled(fontId, textX + hangingIndent, y, "\xe2\x86\x92", paragraphScale, paragraphBlack,
                                EpdFontFamily::REGULAR);
      }
      layoutScriptRuns(renderer, fontId, line, textX + lineIndent(firstLine), y, paragraphScale, /*draw=*/true,
                       paragraphBlack, paragraphStyle);
      if (isExample) renderer.drawLine(exampleRuleX, y, exampleRuleX, y + lineHeight - 1, 1, paragraphBlack);
    };
    bool firstParagraphLine = true;
    size_t remStart = contentStart;
    // The marker only tags the paragraph as an example; the rule is drawn separately, and
    // rendering the UTF-8 `│` as well produced a double divider. Dropping it here rather than at
    // draw time keeps the wrapped width and the drawn width the same string -- measuring it would
    // otherwise price the line by whichever fallback font happened to resolve `│`.
    if (isExample && contentStart + sizeof(kExamplePrefix) - 1 <= paraEnd &&
        text.compare(contentStart, sizeof(kExamplePrefix) - 1, kExamplePrefix) == 0) {
      remStart += sizeof(kExamplePrefix) - 1;
    }
    if (isNote) {
      while (remStart < paraEnd && (text[remStart] == ' ' || text[remStart] == '\t')) remStart++;
      remStart += sizeof("\xe2\x86\x92") - 1;
      while (remStart < paraEnd && text[remStart] == ' ') remStart++;
    }
    const size_t remEndFixed = paraEnd;
    nlPos = nextNl == std::string::npos ? text.size() + 1 : nextNl + 1;

    if (remStart == remEndFixed) {
      lineIndex++;
      if (lineIndex > scrollOffset) defY += lineHeight / 2;
      continue;
    }

    while (remStart < remEndFixed) {
      const size_t remLen = remEndFixed - remStart;
      const size_t lineStart = remStart;  // each line is a contiguous span of `text` from here

      // Whole remainder fits on one line? (Only measurable when it fits the buffer; a longer
      // remainder could never fit one line anyway.)
      if (remLen < LINE_BUF_CAP) {
        lineBuf.assign(text, remStart, remLen);
        if (layoutScriptRuns(renderer, fontId, lineBuf, 0, 0, paragraphScale, /*draw=*/false, true, measurementStyle) <=
            availableWidth(firstParagraphLine)) {
          lineIndex++;
          const int lineY =
              isNote && !firstParagraphLine && lineIndex - 1 > scrollOffset ? defY - std::max(1, lineHeight / 3) : defY;
          if (lineIndex > scrollOffset && lineY + lineHeight <= maxY) {
            drawWrappedLine(lineBuf, firstParagraphLine, lineY, lineStart);
            defY = lineY + lineHeight;
            out.linesDrawn++;
          }
          firstParagraphLine = false;
          break;
        }
      }

      // Accumulate characters into the (never-growing) line buffer until too wide.
      lineBuf.clear();
      size_t lastSpaceBreak = std::string::npos;  // bytes of accepted prefix ending after a space
      // The line overflowed between two characters of which one is CJK: that is a break
      // opportunity in its own right, and falling back to the last space would strand whatever
      // precedes it -- a sense number alone on its line above a Chinese definition.
      bool brokeInCjk = false;
      bool previousCjk = false;
      size_t pos = remStart;
      const int lineWidth = availableWidth(firstParagraphLine);
      while (pos < remEndFixed) {
        size_t next = pos;
        const uint32_t cp = utf8DecodeAt(std::string_view(text).substr(0, remEndFixed), next);
        const size_t charLen = next - pos;
        if (lineBuf.size() + charLen >= LINE_BUF_CAP) break;  // buffer full -> hard break, no realloc
        lineBuf.append(text, pos, charLen);
        if (layoutScriptRuns(renderer, fontId, lineBuf, 0, 0, paragraphScale, /*draw=*/false, true, measurementStyle) >
            lineWidth) {
          // Never orphan sentence-ending punctuation at the start of the next line.
          const bool keepPunct = cp == 0x3002 || cp == 0x3001 || cp == 0xFF01 || cp == 0xFF1F || cp == 0xFF0E ||
                                 cp == 0xFF0C || cp == 0xFF09 || cp == 0x300D || cp == 0x3015 || cp == 0x3011 ||
                                 cp == '.' || cp == ',' || cp == '!' || cp == '?';
          // keepPunct: the punctuation stays in lineBuf on this line; the post-loop
          // advance uses lineBuf.size(), so pos itself needs no update before break.
          if (!keepPunct) {
            lineBuf.resize(lineBuf.size() - charLen);  // reject the overflowing character
          }
          brokeInCjk = previousCjk || utf8IsCjkCodepoint(cp);
          break;
        }
        previousCjk = utf8IsCjkCodepoint(cp);
        // Labels that are still part of the text must not be split off it. An example's marker
        // was dropped from `remStart`, so its first line starts at real text and needs no guard.
        const size_t unbreakablePrefix = !firstParagraphLine ? 0 : alphaLabel ? 2 : indented ? 3 : 0;
        if (text[pos] == ' ' && pos >= remStart + unbreakablePrefix) {
          lastSpaceBreak = lineBuf.size();
        }
        pos += charLen;
      }

      if (lineBuf.empty()) {
        // Single character wider than maxWidth -- force it onto its own line.
        size_t cl = utf8CharLength(static_cast<unsigned char>(text[remStart]));
        if (cl > remLen) cl = remLen;
        lineBuf.assign(text, remStart, cl);
        remStart += cl;
      } else if (!brokeInCjk && lastSpaceBreak != std::string::npos && lastSpaceBreak > 0) {
        // Break at the last space to keep Latin words intact.
        remStart += lastSpaceBreak;
        lineBuf.resize(lastSpaceBreak);
        if (remStart < remEndFixed && text[remStart] == ' ') remStart++;
      } else {
        remStart += lineBuf.size();
      }

      lineIndex++;
      const int lineY =
          isNote && !firstParagraphLine && lineIndex - 1 > scrollOffset ? defY - std::max(1, lineHeight / 3) : defY;
      if (lineIndex > scrollOffset && lineY + lineHeight <= maxY) {
        drawWrappedLine(lineBuf, firstParagraphLine, lineY, lineStart);
        defY = lineY + lineHeight;
        out.linesDrawn++;
      }
      firstParagraphLine = false;
    }
  }

  out.totalLines = lineIndex;
  return out;
}

WrapResult drawWrapped(const GfxRenderer& renderer, const int fontId, const std::string& text, const int textX,
                       const int startY, const int lineHeight, const int maxWidth, const int maxY,
                       const int scrollOffset, const uint16_t scale, std::vector<CharBox>* boxes, const int pageLines,
                       const int pageLineOffset) {
  // The single allocation of this whole function, guarded: if even one line buffer doesn't
  // fit, drawing text under a heap this starved would abort() inside the renderer anyway --
  // show nothing (header/word still render) rather than crash. -fno-exceptions makes an
  // unguarded reserve() an abort, not an error.
  //
  // The headroom is sized against the request, not a flat 4KB: this asks for 512 bytes, and
  // demanding 4608 contiguous for it left the panel empty at maxAlloc=2548 -- five times what the
  // buffer needs -- for words the dictionary had found and returned in full.
  if (ESP.getMaxAllocHeap() < LINE_BUF_CAP * 2) {
    // What starves this is the definition's OWN glyph prewarm: it fills a ~16KB hot group
    // immediately before the draw, and the draw then cannot get the 4.6KB it needs (device:
    // maxAlloc 3700 against 4608, with three hot groups allocated in the preceding 90ms). Those
    // are caches whose only cost is a lazy reload during the draw, whereas returning here shows
    // an empty panel for a word the dictionary successfully found -- the reader loses the entry.
    // Reclaim first, and give up only if the line buffer still will not fit.
    if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseAllFontMemory();
    if (ESP.getMaxAllocHeap() < LINE_BUF_CAP * 2) {
      LOG_ERR("DEFTXT", "Skipping definition render, heap too low (maxAlloc=%u)", ESP.getMaxAllocHeap());
      return {};
    }
    LOG_INF("DEFTXT", "Reclaimed font caches for definition render (maxAlloc=%u)", ESP.getMaxAllocHeap());
  }
  std::string lineBuf;
  lineBuf.reserve(LINE_BUF_CAP);
  return DrawWrappedImpl(renderer, fontId, text, textX, startY, lineHeight, maxWidth, maxY, scrollOffset, scale,
                         lineBuf, boxes, pageLines, pageLineOffset);
}

void collectCjkBoxes(const GfxRenderer& renderer, const WrapGeometry& geometry, const std::string& text,
                     std::vector<CharBox>& out) {
  out.clear();
  if (!geometry.valid || geometry.lineHeight <= 0) return;
  // Room for every visible line full of square characters.
  const int lines = std::max(1, (geometry.maxY - geometry.startY) / geometry.lineHeight + 1);
  const int perLine = std::max(1, geometry.maxWidth * 4 / (geometry.lineHeight * 3));
  const size_t count = static_cast<size_t>(lines * perLine);
  // The list plus the wrapper's own line buffer, with the same headroom drawWrapped asks for.
  if (ESP.getMaxAllocHeap() < count * sizeof(CharBox) + LINE_BUF_CAP * 2) {
    LOG_ERR("DEFTXT", "No heap for %u character boxes (maxAlloc=%u)", static_cast<unsigned>(count),
            ESP.getMaxAllocHeap());
    return;
  }
  out.reserve(count);
  drawWrapped(renderer, geometry.fontId, text, geometry.textX, geometry.startY, geometry.lineHeight, geometry.maxWidth,
              geometry.maxY, geometry.scrollOffset, geometry.scale, &out, geometry.pageLines, geometry.pageLineOffset);
}

}  // namespace DefinitionText
