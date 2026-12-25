// Markdown to XHTML with md4c. The document is converted once at open; items are slices of the result.

#include <Runtime.h>
#include <ctype.h>
#include <md4c-html.h>
#include <stdio.h>

using cpm::Text;
using cpm::Vec;

namespace {

constexpr uint32_t MAX_SOURCE_BYTES = 2 * 1024 * 1024;
// A chapter starts on a new page, so short sections stay together.
constexpr size_t MIN_CHAPTER_BYTES = 8 * 1024;

struct Heading {
  uint32_t slug;    // offset in `strings`
  uint32_t title;   // offset in `strings`
  uint32_t copies;  // headings after this one that wanted the same slug
  uint16_t chapter;
  uint8_t level;
};

Text html;
Text strings;
Vec<uint32_t> chapters;  // start offsets in `html`
Vec<Heading> headings;
const char* bookTitle = nullptr;
const char* bookAuthor = nullptr;

bool startsWith(const char* at, const char* end, const char* prefix) {
  const size_t length = strlen(prefix);
  return static_cast<size_t>(end - at) >= length && memcmp(at, prefix, length) == 0;
}

const char* frontMatterValue(const char* line, const char* end, const char* key) {
  if (!startsWith(line, end, key)) return nullptr;
  line += strlen(key);
  while (line < end && isspace(static_cast<unsigned char>(*line))) ++line;
  while (end > line && isspace(static_cast<unsigned char>(end[-1]))) --end;
  if (end - line >= 2 && (*line == '"' || *line == '\'') && end[-1] == *line) ++line, --end;
  return end > line ? cpm::copyText(line, end - line) : nullptr;
}

// Reads title and author from a YAML header and returns the text after it.
const char* skipFrontMatter(const char* begin, const char* end) {
  if (!startsWith(begin, end, "---\n") && !startsWith(begin, end, "---\r\n")) return begin;
  const char* line = static_cast<const char*>(memchr(begin, '\n', end - begin)) + 1;
  const char* title = nullptr;
  const char* author = nullptr;
  while (line < end) {
    const char* next = static_cast<const char*>(memchr(line, '\n', end - line));
    const char* lineEnd = next ? next : end;
    if (startsWith(line, lineEnd, "---") || startsWith(line, lineEnd, "...")) {
      bookTitle = title;
      bookAuthor = author;
      return next ? next + 1 : end;
    }
    if (const char* value = frontMatterValue(line, lineEnd, "title:")) title = value;
    if (const char* value = frontMatterValue(line, lineEnd, "author:")) author = value;
    if (!next) break;
    line = next + 1;
  }
  return begin;  // no closing line: a plain horizontal rule
}

// Plain text of a heading's HTML.
uint32_t addHeadingTitle(const char* at, const char* end) {
  const uint32_t start = strings.size;
  while (at < end) {
    if (*at == '<') {
      while (at < end && *at != '>') ++at;
      ++at;
      continue;
    }
    if (*at == '&') {
      static constexpr struct {
        const char* name;
        char value;
      } ENTITIES[] = {{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}};
      bool found = false;
      for (const auto& entity : ENTITIES) {
        if (!startsWith(at, end, entity.name)) continue;
        strings.add(entity.value);
        at += strlen(entity.name);
        found = true;
        break;
      }
      if (found) continue;
    }
    strings.add(*at == '\n' ? ' ' : *at);
    ++at;
  }
  strings.add('\0');
  return start;
}

Heading* findHeading(const char* slug, size_t bytes) {
  cpm::poll();
  for (Heading& heading : headings) {
    const char* other = &strings[heading.slug];
    if (strlen(other) == bytes && !memcmp(other, slug, bytes)) return &heading;
  }
  return nullptr;
}

// For accented Latin-1, Greek and Cyrillic letters.
uint32_t lowerCase(uint32_t cp) {
  if ((cp >= 0xC0 && cp <= 0xDE && cp != 0xD7) || (cp >= 0x391 && cp <= 0x3A9) || (cp >= 0x410 && cp <= 0x42F)) {
    return cp + 0x20;
  }
  return cp >= 0x400 && cp <= 0x40F ? cp + 0x50 : cp;
}

// The anchor GitHub gives a heading, so links inside a document work.
uint32_t addSlug(uint32_t title) {
  const uint32_t start = strings.size;
  for (uint32_t i = title; strings[i]; i++) {
    const auto c = static_cast<unsigned char>(strings[i]);
    if (c >= 0xC3 && c <= 0xD0 && strings[i + 1]) {
      strings.addUtf8(lowerCase((c & 0x1F) << 6 | (strings[++i] & 0x3F)));
      continue;
    }
    if (c >= 0x80 || isalnum(c) || c == '-' || c == '_') strings.add(static_cast<char>(tolower(c)));
    if (c == ' ') strings.add('-');
  }
  const uint32_t length = strings.size - start;
  strings.add('\0');
  Heading* first = findHeading(&strings[start], strlen(&strings[start]));
  for (const Heading* used = first; used; used = findHeading(&strings[start], strlen(&strings[start]))) {
    strings.size = start + length;
    strings.add('-');
    strings.addNumber(++first->copies);
    strings.add('\0');
  }
  return start;
}

bool knownEntity(const char* at, const char* end) {
  return startsWith(at, end, "&amp;") || startsWith(at, end, "&lt;") || startsWith(at, end, "&gt;") ||
         startsWith(at, end, "&quot;");
}

// Turns md4c's output into valid XML, gives headings anchors and finds the chapters.
void finish(const Text& raw) {
  html.reserve(raw.size + raw.size / 16 + 64);
  chapters.push(0);
  const char* at = raw.begin();
  const char* end = raw.end();
  int depth = 0;  // open lists, quotes and tables: a chapter cannot start inside one
  while (at < end) {
    const char* special = at;
    while (special < end && *special != '<' && *special != '&') ++special;
    html.append(at, special - at);
    at = special;
    if (at == end) break;
    if (*at == '&') {
      html.add(knownEntity(at, end) ? "&" : "&amp;");
      ++at;
      continue;
    }
    const char* close = static_cast<const char*>(memchr(at, '>', end - at));
    if (!close) break;
    if (startsWith(at, end, "<input ")) {
      const char* checked = static_cast<const char*>(memmem(at, close - at, " checked", 8));
      html.add(checked ? "[x] " : "[ ] ");
      at = close + 1;
      continue;
    }
    for (const char* tag : {"ul", "ol", "blockquote", "table"}) {
      const size_t length = strlen(tag);
      if (startsWith(at + 1, end, tag) && !isalnum(static_cast<unsigned char>(at[1 + length]))) ++depth;
      if (at[1] == '/' && startsWith(at + 2, end, tag) && at[2 + length] == '>') --depth;
    }
    if (at[1] == 'h' && at[2] >= '1' && at[2] <= '6' && at[3] == '>') {
      const char closing[] = {'<', '/', 'h', at[2], '>', '\0'};
      const char* stop = static_cast<const char*>(memmem(close, end - close, closing, 5));
      if (!stop) stop = end;
      const uint8_t level = at[2] - '0';
      if (depth == 0 && level <= 2 && html.size - chapters.back() >= MIN_CHAPTER_BYTES && chapters.size < 0xFFFF) {
        chapters.push(html.size);
      }
      Heading heading{};
      heading.level = level;
      heading.chapter = chapters.size - 1;
      heading.title = addHeadingTitle(close + 1, stop);
      heading.slug = addSlug(heading.title);
      html.append(at, 3);
      html.add(" id=\"");
      html.add(&strings[heading.slug]);
      html.add("\">");
      headings.push(heading);
      at = close + 1;
      continue;
    }
    html.append(at, close + 1 - at);
    at = close + 1;
  }
}

CpmStatus open() {
  if (cpm::source().size > MAX_SOURCE_BYTES) cpm::fail(CPM_UNSUPPORTED, "Markdown file is over 2 MB");
  Vec<char> raw;
  raw.reserve(cpm::source().size + 1);
  raw.size = cpm::source().size;
  cpm::readSource(0, raw.data, raw.size);
  Text text;
  cpm::cleanUtf8(raw.data, raw.size, text);
  raw.release();

  Text converted;
  const char* body = skipFrontMatter(text.begin(), text.end());
  const auto append = [](const MD_CHAR* part, MD_SIZE bytes, void* out) {
    cpm::poll();
    static_cast<Text*>(out)->append(part, bytes);
  };
  if (md_html(body, text.end() - body, append, &converted, MD_DIALECT_GITHUB | MD_FLAG_NOHTML, MD_HTML_FLAG_XHTML)) {
    cpm::fail(CPM_DAMAGED, "Markdown conversion failed");
  }
  text.release();
  finish(converted);
  converted.release();
  if (!bookTitle && headings.size && headings[0].level == 1) bookTitle = &strings[headings[0].title];
  if (!bookTitle || !*bookTitle) bookTitle = cpm::source().title;
  return CPM_OK;
}

size_t chapterEnd(size_t index) { return index + 1 < chapters.size ? chapters[index + 1] : html.size; }

void chapterName(char (&name)[24], size_t index) { snprintf(name, sizeof(name), "chapter%u.xhtml", unsigned(index)); }

CpmStatus describe(const CpmBookSink& sink) {
  char name[24];
  sink.metadata(sink.ctx, CPM_TITLE, bookTitle);
  if (bookAuthor) sink.metadata(sink.ctx, CPM_AUTHOR, bookAuthor);
  for (size_t i = 0; i < chapters.size; i++) {
    chapterName(name, i);
    sink.spine(sink.ctx, name, chapterEnd(i) - chapters[i]);
  }
  for (const Heading& heading : headings) {
    if (heading.level > 3 || !strings[heading.title]) continue;
    chapterName(name, heading.chapter);
    sink.toc(sink.ctx, &strings[heading.title], name, &strings[heading.slug], heading.level);
  }
  if (!headings.size) sink.toc(sink.ctx, bookTitle, "chapter0.xhtml", "", 1);
  return CPM_OK;
}

CpmStatus readItem(const char* href) {
  unsigned index;
  if (sscanf(href, "chapter%u.xhtml", &index) != 1 || index >= chapters.size) return CPM_NOT_FOUND;
  cpm::put("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<html><head><title>");
  cpm::putEscaped(bookTitle, strlen(bookTitle));
  cpm::put("</title></head>\n<body>\n");
  const char* at = html.begin() + chapters[index];
  const char* end = html.begin() + chapterEnd(index);
  static constexpr char LINK[] = "href=\"#";
  Text slug;
  // A link to a heading of another chapter needs that chapter's name.
  while (const auto* link = static_cast<const char*>(memmem(at, end - at, LINK, sizeof(LINK) - 1))) {
    const char* anchor = link + sizeof(LINK) - 1;
    const char* quote = static_cast<const char*>(memchr(anchor, '"', end - anchor));
    if (!quote) break;
    cpm::put(at, anchor - 1 - at);
    // md4c writes other letters than ASCII as %XX, the headings have them as they are.
    slug.clear();
    for (const char* from = anchor; from < quote; from++) {
      char code[3] = {};
      if (*from == '%' && quote - from > 2) memcpy(code, from + 1, 2);
      const bool encoded =
          isxdigit(static_cast<unsigned char>(code[0])) && isxdigit(static_cast<unsigned char>(code[1]));
      slug.add(encoded ? static_cast<char>(strtoul(code, nullptr, 16)) : *from);
      if (encoded) from += 2;
    }
    if (const Heading* heading = findHeading(slug.str(), slug.size)) {
      char name[24];
      chapterName(name, heading->chapter);
      if (heading->chapter != index) cpm::put(name);
      cpm::put("#");
      cpm::put(&strings[heading->slug]);
    } else {
      cpm::put(anchor - 1, quote - anchor + 1);
    }
    at = quote;
  }
  slug.release();
  cpm::put(at, end - at);
  cpm::put("\n</body></html>\n");
  return CPM_OK;
}

}  // namespace

const CpmFormat cpmFormat = {open, describe, readItem, nullptr, nullptr, nullptr};
