#include "MarkdownToHtml.h"

#include <Epub/htmlEntities.h>
#include <md4c.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

// Output contract: everything written is well-formed XML that expat accepts, so
// a section build never fails on a Markdown file. md4c reports its own blocks
// and spans in matching enter/leave pairs. Raw HTML from the source is not
// trusted to nest: it is reduced to a small tag set, and its elements are
// closed when the enclosing Markdown element closes.

namespace MarkdownToHtml {
namespace {

constexpr unsigned PARSER_FLAGS = MD_DIALECT_GITHUB;

// Headings after this many get no anchor and no TOC entry (see uniqueAnchor).
constexpr unsigned MAX_ANCHORED_HEADINGS = 512;

bool startsWith(std::string_view s, std::string_view prefix) { return s.substr(0, prefix.size()) == prefix; }

bool asciiEqualsIgnoreCase(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); i++) {
    char x = a[i], y = b[i];
    if (x >= 'A' && x <= 'Z') x = static_cast<char>(x - 'A' + 'a');
    if (y >= 'A' && y <= 'Z') y = static_cast<char>(y - 'A' + 'a');
    if (x != y) return false;
  }
  return true;
}

// A URL with a scheme ("https:", "mailto:") or a protocol-relative "//host".
bool hasScheme(std::string_view url) {
  if (startsWith(url, "//")) return true;
  for (size_t i = 0; i < url.size(); i++) {
    const char c = url[i];
    if (c == ':') return i > 0;
    const bool schemeChar = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                            (i > 0 && ((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.'));
    if (!schemeChar) return false;
  }
  return false;
}

// Length of an entity reference ("&amp;", "&#169;", "&#x2014;") at the start of
// `s`, or 0. Used so text that is already escaped is not escaped twice.
size_t entityLength(std::string_view s) {
  if (s.size() < 3 || s[0] != '&') return 0;
  size_t i = 1;
  if (s[i] == '#') {
    i++;
    const bool hex = i < s.size() && (s[i] == 'x' || s[i] == 'X');
    if (hex) i++;
    const size_t digitsStart = i;
    while (i < s.size() && i - digitsStart < 8) {
      const char c = s[i];
      const bool digit = (c >= '0' && c <= '9') || (hex && ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')));
      if (!digit) break;
      i++;
    }
    if (i == digitsStart) return 0;
  } else {
    const size_t nameStart = i;
    while (i < s.size() && i - nameStart < 32) {
      const char c = s[i];
      if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) break;
      i++;
    }
    if (i == nameStart) return 0;
  }
  return (i < s.size() && s[i] == ';') ? i + 1 : 0;
}

// Code points XML 1.0 allows in character data, apart from the C0 controls.
bool isXmlChar(uint32_t cp) {
  return cp != 0 && cp <= 0x10FFFF && !(cp >= 0xD800 && cp <= 0xDFFF) && cp != 0xFFFE && cp != 0xFFFF;
}

void appendUtf8(std::string& out, uint32_t cp) {
  if (!isXmlChar(cp)) cp = 0xFFFD;
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

// Appends the text an entity reference stands for. The output document has no
// DTD, so expat would reject any named entity beyond XML's own five: every
// reference is decoded here, and an unknown name stays as literal text.
void appendDecodedEntity(std::string& out, std::string_view entity) {
  const std::string_view body = entity.substr(1, entity.size() - 2);
  if (!body.empty() && body[0] == '#') {
    const bool hex = body.size() > 1 && (body[1] == 'x' || body[1] == 'X');
    uint32_t cp = 0;
    for (size_t i = hex ? 2 : 1; i < body.size(); i++) {
      const char c = body[i];
      const uint32_t d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : c - 'A' + 10;
      cp = cp * (hex ? 16 : 10) + d;
      if (cp > 0x10FFFF) break;
    }
    appendUtf8(out, cp);
    return;
  }
  if (const char* value = lookupHtmlEntity(entity.data(), entity.size())) {
    out.append(value);
    return;
  }
  out.append(entity);
}

// Text from raw HTML, where entity references are meaningful.
std::string decodeEntities(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size();) {
    const size_t len = s[i] == '&' ? entityLength(s.substr(i)) : 0;
    if (len) {
      appendDecodedEntity(out, s.substr(i, len));
      i += len;
    } else {
      out.push_back(s[i++]);
    }
  }
  return out;
}

// Buffered sink over Print. Remembers the first short write.
class Sink {
 public:
  explicit Sink(Print& out) : out_(out) {}
  ~Sink() { flush(); }

  void put(std::string_view s) {
    while (!s.empty()) {
      const size_t room = sizeof(buf_) - used_;
      const size_t n = s.size() < room ? s.size() : room;
      memcpy(buf_ + used_, s.data(), n);
      used_ += n;
      s.remove_prefix(n);
      if (used_ == sizeof(buf_)) flush();
    }
  }
  void put(char c) { put(std::string_view(&c, 1)); }

  // Escapes markup characters and repairs the encoding: expat stops at the
  // first byte that is not valid UTF-8 or not an XML character, which would
  // fail the whole section. Callers pass text with entities already decoded.
  void text(std::string_view s, bool attribute = false) {
    size_t start = 0;
    for (size_t i = 0; i < s.size();) {
      const auto c = static_cast<unsigned char>(s[i]);
      const char* rep = nullptr;
      size_t len = 1;
      if (c == '<') {
        rep = "&lt;";
      } else if (c == '>') {
        rep = "&gt;";
      } else if (c == '"' && attribute) {
        rep = "&quot;";
      } else if (c == '&') {
        rep = "&amp;";
      } else if (c < 0x20 && c != '\n' && c != '\t' && c != '\r') {
        rep = " ";  // XML 1.0 forbids other control characters
      } else if (c >= 0x80) {
        bool xmlChar = false;
        len = utf8SequenceLength(s.substr(i), xmlChar);
        if (len == 0 || !xmlChar) {
          rep = "\xEF\xBF\xBD";
          if (len == 0) len = 1;
        }
      }
      if (rep) {
        put(s.substr(start, i - start));
        put(rep);
        start = i + len;
      }
      i += len;
    }
    put(s.substr(start));
  }

  // Length of the well-formed UTF-8 sequence for an XML character at the
  // start of `s`, or 0.
  static size_t validUtf8Length(std::string_view s) {
    bool xmlChar = false;
    const size_t len = utf8SequenceLength(s, xmlChar);
    return xmlChar ? len : 0;
  }

  // Length of the well-formed UTF-8 sequence at the start of `s` (no overlong
  // forms or surrogates), or 0. `xmlChar` is false for U+FFFE and U+FFFF.
  static size_t utf8SequenceLength(std::string_view s, bool& xmlChar) {
    const auto b0 = static_cast<unsigned char>(s[0]);
    size_t len;
    uint32_t cp;
    if (b0 >= 0xC2 && b0 <= 0xDF) {
      len = 2;
      cp = b0 & 0x1F;
    } else if (b0 >= 0xE0 && b0 <= 0xEF) {
      len = 3;
      cp = b0 & 0x0F;
    } else if (b0 >= 0xF0 && b0 <= 0xF4) {
      len = 4;
      cp = b0 & 0x07;
    } else {
      return 0;
    }
    if (s.size() < len) return 0;
    for (size_t k = 1; k < len; k++) {
      const auto b = static_cast<unsigned char>(s[k]);
      if ((b & 0xC0) != 0x80) return 0;
      cp = (cp << 6) | (b & 0x3F);
    }
    const uint32_t minimum = len == 2 ? 0x80 : len == 3 ? 0x800 : 0x10000;
    if (cp < minimum || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
    xmlChar = isXmlChar(cp);
    return len;
  }

  void flush() {
    if (used_ == 0) return;
    if (out_.write(reinterpret_cast<const uint8_t*>(buf_), used_) != used_) ok_ = false;
    used_ = 0;
  }
  bool ok() const { return ok_; }

 private:
  Print& out_;
  char buf_[512];
  size_t used_ = 0;
  bool ok_ = true;
};

// Print that appends to a string.
class StringPrint : public Print {
 public:
  explicit StringPrint(std::string& s) : s_(s) {}
  size_t write(uint8_t b) override {
    s_.push_back(static_cast<char>(b));
    return 1;
  }
  size_t write(const uint8_t* buf, size_t n) override {
    s_.append(reinterpret_cast<const char*>(buf), n);
    return n;
  }

 private:
  std::string& s_;
};

// Raw-HTML tags that survive, mapped onto what the chapter parser renders.
struct RawTag {
  const char* source;
  const char* output;
  bool isVoid;
};
constexpr RawTag RAW_TAGS[] = {
    {"a", "a", false},           {"b", "b", false},          {"strong", "strong", false},
    {"i", "i", false},           {"em", "em", false},        {"u", "u", false},
    {"ins", "ins", false},       {"s", "s", false},          {"del", "del", false},
    {"strike", "strike", false}, {"sup", "sup", false},      {"sub", "sub", false},
    {"code", "code", false},     {"kbd", "code", false},     {"samp", "code", false},
    {"tt", "code", false},       {"span", "span", false},    {"small", "span", false},
    {"mark", "span", false},     {"abbr", "span", false},    {"cite", "i", false},
    {"var", "i", false},         {"q", "span", false},       {"p", "p", false},
    {"div", "div", false},       {"center", "div", false},   {"section", "div", false},
    {"article", "div", false},   {"details", "div", false},  {"summary", "p", false},
    {"figure", "div", false},    {"figcaption", "p", false}, {"blockquote", "blockquote", false},
    {"ul", "ul", false},         {"ol", "ol", false},        {"li", "li", false},
    {"dl", "div", false},        {"dt", "p", false},         {"dd", "blockquote", false},
    {"pre", "pre", false},       {"h1", "h1", false},        {"h2", "h2", false},
    {"h3", "h3", false},         {"h4", "h4", false},        {"h5", "h5", false},
    {"h6", "h6", false},         {"table", "table", false},  {"thead", "thead", false},
    {"tbody", "tbody", false},   {"tfoot", "tbody", false},  {"tr", "tr", false},
    {"td", "td", false},         {"th", "th", false},        {"br", "br", true},
    {"hr", "hr", true},          {"img", "img", true},
};

const RawTag* findRawTag(std::string_view name) {
  for (const auto& t : RAW_TAGS) {
    if (asciiEqualsIgnoreCase(name, t.source)) return &t;
  }
  return nullptr;
}

struct OpenElement {
  const char* tag;
  bool raw;
};

// Heading anchors in document order, packed into one buffer: a large single
// allocation lands in PSRAM where there is one, unlike one string per anchor.
class AnchorList {
 public:
  void add(std::string_view a) {
    blob_.append(a);
    ends_.push_back(static_cast<uint32_t>(blob_.size()));
  }
  size_t size() const { return ends_.size(); }
  std::string_view operator[](size_t i) const {
    const uint32_t start = i == 0 ? 0 : ends_[i - 1];
    return std::string_view(blob_).substr(start, ends_[i] - start);
  }

 private:
  std::string blob_;
  std::vector<uint32_t> ends_;
};

class Renderer {
 public:
  Renderer(Print& out, std::string_view folder, const AnchorList& anchors)
      : sink_(out), folder_(folder), anchors_(anchors) {
    stack_.reserve(MAX_DEPTH);
  }

  void beginDocument(std::string_view title) {
    sink_.put("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n");
    sink_.put(CACHE_VERSION_TAG);
    sink_.put("\n<!DOCTYPE html>\n<html>\n<head><title>");
    sink_.text(title);
    sink_.put("</title></head>\n<body>\n");
  }

  // `truncated`: md4c stopped part way; a closing "[...]" shows that text is missing.
  void endDocument(const bool truncated) {
    while (!stack_.empty()) popElement();
    if (truncated) sink_.put("\n<hr/>\n<p>[\xE2\x80\xA6]</p>");
    sink_.put("\n</body>\n</html>\n");
    sink_.flush();
  }

  bool ok() const { return sink_.ok(); }

  int enterBlock(MD_BLOCKTYPE type, void* detail) {
    switch (type) {
      case MD_BLOCK_DOC:
        break;
      case MD_BLOCK_QUOTE:
        open("blockquote");
        break;
      case MD_BLOCK_UL:
        open("ul");
        break;
      case MD_BLOCK_OL: {
        const auto* d = static_cast<MD_BLOCK_OL_DETAIL*>(detail);
        char attrs[32] = "";
        if (d->start != 1) snprintf(attrs, sizeof(attrs), " start=\"%u\"", d->start);
        open("ol", attrs);
        break;
      }
      case MD_BLOCK_LI: {
        const auto* d = static_cast<MD_BLOCK_LI_DETAIL*>(detail);
        open("li");
        if (d->is_task) sink_.put((d->task_mark == 'x' || d->task_mark == 'X') ? "[x] " : "[ ] ");
        break;
      }
      case MD_BLOCK_HR:
        sink_.put("<hr/>\n");
        break;
      case MD_BLOCK_H: {
        const auto* d = static_cast<MD_BLOCK_H_DETAIL*>(detail);
        static constexpr const char* H[] = {"h1", "h2", "h3", "h4", "h5", "h6"};
        const unsigned level = d->level >= 1 && d->level <= 6 ? d->level : 6;
        const size_t n = headingCount_++;
        if (n < anchors_.size()) {
          openWithAttr(H[level - 1], "id", anchors_[n]);
        } else {
          open(H[level - 1]);
        }
        break;
      }
      case MD_BLOCK_CODE:
        open("pre");
        open("code");
        break;
      case MD_BLOCK_HTML:
        inHtmlBlock_ = true;
        break;
      case MD_BLOCK_P:
        open("p");
        break;
      case MD_BLOCK_TABLE:
        open("table");
        break;
      case MD_BLOCK_THEAD:
        open("thead");
        break;
      case MD_BLOCK_TBODY:
        open("tbody");
        break;
      case MD_BLOCK_TR:
        open("tr");
        break;
      case MD_BLOCK_TH:
      case MD_BLOCK_TD: {
        const auto* d = static_cast<MD_BLOCK_TD_DETAIL*>(detail);
        const char* attrs = d->align == MD_ALIGN_LEFT     ? " style=\"text-align: left\""
                            : d->align == MD_ALIGN_CENTER ? " style=\"text-align: center\""
                            : d->align == MD_ALIGN_RIGHT  ? " style=\"text-align: right\""
                                                          : "";
        open(type == MD_BLOCK_TH ? "th" : "td", attrs);
        break;
      }
      case MD_BLOCK_FOOTNOTE_DEF_SECTION:
        sink_.put("<hr/>\n");
        open("ol");
        break;
      case MD_BLOCK_FOOTNOTE_DEF: {
        const auto* d = static_cast<MD_BLOCK_FOOTNOTE_DEF_DETAIL*>(detail);
        char attrs[32];
        snprintf(attrs, sizeof(attrs), " id=\"fn-%u\"", d->id);
        open("li", attrs);
        break;
      }
      case MD_BLOCK_ADMONITION: {
        const auto* d = static_cast<MD_BLOCK_ADMONITION_DETAIL*>(detail);
        open("blockquote");
        open("p");
        open("b");
        // GitHub's alert titles: "note" -> "Note".
        std::string label(d->type.text, d->type.size);
        if (!label.empty() && label[0] >= 'a' && label[0] <= 'z') label[0] = static_cast<char>(label[0] - 'a' + 'A');
        sink_.text(label);
        close("b");
        close("p");
        break;
      }
      default:
        break;
    }
    return 0;
  }

  int leaveBlock(MD_BLOCKTYPE type, void* detail) {
    switch (type) {
      case MD_BLOCK_QUOTE:
        close("blockquote");
        break;
      case MD_BLOCK_UL:
        close("ul");
        break;
      case MD_BLOCK_OL:
        close("ol");
        break;
      case MD_BLOCK_LI:
        close("li");
        break;
      case MD_BLOCK_H: {
        const unsigned level = static_cast<MD_BLOCK_H_DETAIL*>(detail)->level;
        static constexpr const char* H[] = {"h1", "h2", "h3", "h4", "h5", "h6"};
        close(H[(level >= 1 && level <= 6 ? level : 6) - 1]);
        break;
      }
      case MD_BLOCK_CODE:
        close("code");
        close("pre");
        break;
      case MD_BLOCK_HTML:
        inHtmlBlock_ = false;
        rawHtml(carry_);
        carry_.clear();
        skipUntilClose_.clear();
        break;
      case MD_BLOCK_P:
        close("p");
        break;
      case MD_BLOCK_TABLE:
        close("table");
        break;
      case MD_BLOCK_THEAD:
        close("thead");
        break;
      case MD_BLOCK_TBODY:
        close("tbody");
        break;
      case MD_BLOCK_TR:
        close("tr");
        break;
      case MD_BLOCK_TH:
        close("th");
        break;
      case MD_BLOCK_TD:
        close("td");
        break;
      case MD_BLOCK_FOOTNOTE_DEF_SECTION:
        close("ol");
        break;
      case MD_BLOCK_FOOTNOTE_DEF:
        close("li");
        break;
      case MD_BLOCK_ADMONITION:
        close("blockquote");
        break;
      default:
        break;
    }
    sink_.put('\n');
    return 0;
  }

  int enterSpan(MD_SPANTYPE type, void* detail) {
    if (imageDepth_ > 0) {
      // Spans inside image alt text only contribute their text.
      if (type == MD_SPAN_IMG) imageDepth_++;
      return 0;
    }
    switch (type) {
      case MD_SPAN_EM:
        open("em");
        break;
      case MD_SPAN_STRONG:
        open("strong");
        break;
      case MD_SPAN_DEL:
        open("del");
        break;
      case MD_SPAN_CODE:
        open("code");
        break;
      case MD_SPAN_A: {
        const auto* d = static_cast<MD_SPAN_A_DETAIL*>(detail);
        std::string href;
        appendAttribute(href, d->href);
        // In-page anchors navigate; web links render as their text. Links to
        // other files on the card are not followable from a single document.
        const bool keep = startsWith(href, "#") || hasScheme(href);
        linkKept_.push_back(keep);
        if (keep) openWithAttr("a", "href", href);
        break;
      }
      case MD_SPAN_IMG: {
        const auto* d = static_cast<MD_SPAN_IMG_DETAIL*>(detail);
        imageDepth_ = 1;
        imageSrc_.clear();
        appendAttribute(imageSrc_, d->src);
        imageAlt_.clear();
        break;
      }
      case MD_SPAN_FOOTNOTE_REF: {
        const auto* d = static_cast<MD_SPAN_FOOTNOTE_REF_DETAIL*>(detail);
        char buf[64];
        snprintf(buf, sizeof(buf), "<sup><a href=\"#fn-%u\">%u</a></sup>", d->id, d->id);
        sink_.put(buf);
        break;
      }
      default:
        break;
    }
    return 0;
  }

  int leaveSpan(MD_SPANTYPE type, void*) {
    if (imageDepth_ > 0) {
      if (type == MD_SPAN_IMG && --imageDepth_ == 0) emitImage(imageSrc_, imageAlt_);
      return 0;
    }
    switch (type) {
      case MD_SPAN_EM:
        close("em");
        break;
      case MD_SPAN_STRONG:
        close("strong");
        break;
      case MD_SPAN_DEL:
        close("del");
        break;
      case MD_SPAN_CODE:
        close("code");
        break;
      case MD_SPAN_A:
        if (!linkKept_.empty()) {
          if (linkKept_.back()) close("a");
          linkKept_.pop_back();
        }
        break;
      default:
        break;
    }
    return 0;
  }

  int text(MD_TEXTTYPE type, std::string_view s) {
    if (imageDepth_ > 0) {
      switch (type) {
        case MD_TEXT_ENTITY:
          appendDecodedEntity(imageAlt_, s);
          break;
        case MD_TEXT_BR:
        case MD_TEXT_SOFTBR:
          imageAlt_.push_back(' ');
          break;
        case MD_TEXT_NULLCHAR:
          appendUtf8(imageAlt_, 0xFFFD);
          break;
        default:
          imageAlt_.append(s);
          break;
      }
      return 0;
    }
    switch (type) {
      case MD_TEXT_NULLCHAR:
        sink_.put("\xEF\xBF\xBD");
        break;
      case MD_TEXT_BR:
        sink_.put("<br/>");
        break;
      case MD_TEXT_SOFTBR:
        sink_.put('\n');
        break;
      case MD_TEXT_ENTITY: {
        std::string decoded;
        appendDecodedEntity(decoded, s);
        sink_.text(decoded);
        break;
      }
      case MD_TEXT_HTML:
        if (inHtmlBlock_) {
          rawHtmlLine(s);
        } else {
          rawHtml(s);
          skipUntilClose_.clear();  // an inline <script> cannot hide later Markdown
        }
        break;
      default:
        sink_.text(s);
        break;
    }
    return 0;
  }

 private:
  // Nesting deeper than this is flattened. It bounds the element stack, whose
  // growth would abort on allocation failure (exceptions are off).
  static constexpr size_t MAX_DEPTH = 64;

  // `attrs` is written as is: empty, or starting with a space.
  void open(const char* tag, std::string_view attrs = {}, bool raw = false) {
    if (stack_.size() >= MAX_DEPTH) {
      // A Markdown element still has to pair with its leave callback; raw
      // HTML has no such promise and is simply dropped.
      if (!raw) flattened_++;
      return;
    }
    sink_.put('<');
    sink_.put(tag);
    sink_.put(attrs);
    sink_.put('>');
    stack_.push_back({tag, raw});
  }

  void openWithAttr(const char* tag, const char* attr, std::string_view value, bool raw = false) {
    open(tag, attribute(attr, value), raw);
  }

  static std::string attribute(const char* name, std::string_view value) {
    std::string out = " ";
    out += name;
    out += "=\"";
    StringPrint escaped(out);
    Sink(escaped).text(value, true);
    out.push_back('"');
    return out;
  }

  void popElement() {
    sink_.put("</");
    sink_.put(stack_.back().tag);
    sink_.put('>');
    stack_.pop_back();
  }

  // Raw HTML left open inside the current Markdown element ends with it.
  void closeRawAbove() {
    while (!stack_.empty() && stack_.back().raw) popElement();
  }

  void close(const char* tag) {
    if (flattened_ > 0) {
      flattened_--;
      return;
    }
    closeRawAbove();
    if (!stack_.empty() && strcmp(stack_.back().tag, tag) == 0) popElement();
  }

  // Source-relative image path to a card path; empty when it cannot be shown.
  std::string resolveImage(std::string_view src) const {
    if (src.empty() || hasScheme(src) || startsWith(src, "#")) return {};
    std::string path;
    if (src[0] != '/') {
      path.append(folder_);
      if (path.empty() || path.back() != '/') path.push_back('/');
    }
    path.append(src);
    return path;
  }

  void emitImage(std::string_view src, std::string_view alt) {
    const std::string path = resolveImage(src);
    if (path.empty()) {
      // Web images cannot be fetched; keep their description in the text.
      if (!alt.empty()) {
        sink_.put('[');
        sink_.text(alt);
        sink_.put(']');
      }
      return;
    }
    sink_.put("<img src=\"");
    sink_.text(path, true);
    sink_.put("\" alt=\"");
    sink_.text(alt, true);
    sink_.put("\"/>");
  }

  static void appendAttribute(std::string& out, const MD_ATTRIBUTE& attr) {
    if (!attr.text) return;
    for (unsigned i = 0; attr.substr_offsets[i] < attr.size; i++) {
      const std::string_view part(attr.text + attr.substr_offsets[i],
                                  attr.substr_offsets[i + 1] - attr.substr_offsets[i]);
      switch (attr.substr_types[i]) {
        case MD_TEXT_ENTITY:
          appendDecodedEntity(out, part);
          break;
        case MD_TEXT_NULLCHAR:
          appendUtf8(out, 0xFFFD);
          break;
        default:
          out.append(part);
          break;
      }
    }
  }

  // --- Raw HTML -----------------------------------------------------------

  struct ParsedTag {
    std::string_view name;
    bool closing = false;
    std::string href, src, alt, align, id;
  };

  // Parses one tag starting at s[0] == '<'. Returns its length, or 0 if `s`
  // does not start with a complete tag.
  static size_t parseTag(std::string_view s, ParsedTag& tag) {
    size_t i = 1;
    if (i < s.size() && s[i] == '/') {
      tag.closing = true;
      i++;
    }
    const size_t nameStart = i;
    while (i < s.size() && ((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') ||
                            (i > nameStart && ((s[i] >= '0' && s[i] <= '9') || s[i] == '-')))) {
      i++;
    }
    if (i == nameStart) return 0;
    tag.name = s.substr(nameStart, i - nameStart);
    while (i < s.size()) {
      while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r' || s[i] == '/')) i++;
      if (i >= s.size()) return 0;
      if (s[i] == '>') return i + 1;
      const size_t attrStart = i;
      while (i < s.size() && s[i] != '=' && s[i] != '>' && s[i] != ' ' && s[i] != '\t' && s[i] != '\n' &&
             s[i] != '\r' && s[i] != '/') {
        i++;
      }
      const std::string_view attrName = s.substr(attrStart, i - attrStart);
      std::string_view value;
      while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++;
      if (i < s.size() && s[i] == '=') {
        i++;
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++;
        if (i < s.size() && (s[i] == '"' || s[i] == '\'')) {
          const char quote = s[i++];
          const size_t valueStart = i;
          while (i < s.size() && s[i] != quote) i++;
          if (i >= s.size()) return 0;
          value = s.substr(valueStart, i - valueStart);
          i++;
        } else {
          const size_t valueStart = i;
          while (i < s.size() && s[i] != ' ' && s[i] != '\t' && s[i] != '\n' && s[i] != '\r' && s[i] != '>') i++;
          value = s.substr(valueStart, i - valueStart);
        }
      }
      std::string* target = asciiEqualsIgnoreCase(attrName, "href")    ? &tag.href
                            : asciiEqualsIgnoreCase(attrName, "src")   ? &tag.src
                            : asciiEqualsIgnoreCase(attrName, "alt")   ? &tag.alt
                            : asciiEqualsIgnoreCase(attrName, "align") ? &tag.align
                            : asciiEqualsIgnoreCase(attrName, "id")    ? &tag.id
                                                                       : nullptr;
      // <a name="x"> is the older spelling of an anchor id.
      if (!target && asciiEqualsIgnoreCase(attrName, "name") && tag.id.empty()) target = &tag.id;
      if (target) *target = decodeEntities(value);
    }
    return 0;
  }

  void rawOpen(const RawTag& t, const ParsedTag& tag) {
    if (strcmp(t.output, "img") == 0) {
      emitImage(tag.src, tag.alt);
      return;
    }
    if (strcmp(t.output, "br") == 0) {
      sink_.put("<br/>");
      return;
    }
    if (strcmp(t.output, "hr") == 0) {
      sink_.put("<hr/>");
      return;
    }
    // Kept ids make in-page links to hand-written anchors work. The chapter
    // parser does not record ids on <span>, so an anchor goes on an <a> with
    // no href, which renders as plain text.
    std::string attrs = tag.id.empty() ? std::string() : attribute("id", tag.id);
    if (strcmp(t.output, "a") == 0) {
      if (startsWith(tag.href, "#") || hasScheme(tag.href)) {
        open("a", attribute("href", tag.href) + attrs, true);
      } else {
        open(tag.id.empty() ? "span" : "a", attrs, true);
      }
      return;
    }
    if (strcmp(t.output, "span") == 0 && !tag.id.empty()) {
      open("a", attrs, true);
      return;
    }
    const char* align = asciiEqualsIgnoreCase(tag.align, "center")    ? " style=\"text-align: center\""
                        : asciiEqualsIgnoreCase(tag.align, "right")   ? " style=\"text-align: right\""
                        : asciiEqualsIgnoreCase(tag.align, "justify") ? " style=\"text-align: justify\""
                                                                      : "";
    if (asciiEqualsIgnoreCase(t.source, "center")) align = " style=\"text-align: center\"";
    open(t.output, align + attrs, true);
  }

  // Closes the matching raw element if it is open inside the current Markdown
  // element; a stray closing tag is dropped.
  void rawClose(const RawTag& t) {
    // While Markdown elements are flattened, close() pairs by count; popping
    // here would let a later element take a flattened one's place.
    if (t.isVoid || flattened_ > 0) return;
    const char* want = strcmp(t.output, "a") == 0 || strcmp(t.output, "span") == 0 ? nullptr : t.output;
    for (size_t i = stack_.size(); i-- > 0;) {
      const OpenElement& e = stack_[i];
      if (!e.raw) return;
      const bool match = want ? strcmp(e.tag, want) == 0 : (strcmp(e.tag, "a") == 0 || strcmp(e.tag, "span") == 0);
      if (match) {
        while (stack_.size() > i) popElement();
        return;
      }
    }
  }

  // Case-insensitive search for `needle` (ASCII) in `s` from `from`.
  static size_t findNoCase(std::string_view s, std::string_view needle, size_t from) {
    for (size_t i = from; i + needle.size() <= s.size(); i++) {
      if (asciiEqualsIgnoreCase(s.substr(i, needle.size()), needle)) return i;
    }
    return std::string_view::npos;
  }

  // An HTML block arrives a line at a time. A tag or comment can span lines,
  // so the unfinished tail waits for the next line; past a bound it is
  // processed as is (an unfinished tag then shows as text).
  void rawHtmlLine(std::string_view s) {
    constexpr size_t MAX_CARRY = 4096;
    carry_.append(s);
    size_t split = carry_.size();
    for (size_t i = carry_.find('<'); i != std::string::npos; i = carry_.find('<', i + 1)) {
      const size_t end =
          startsWith(std::string_view(carry_).substr(i), "<!--") ? carry_.find("-->", i + 4) : carry_.find('>', i);
      if (end == std::string::npos) {
        split = i;
        break;
      }
      i = end;
    }
    if (carry_.size() - split > MAX_CARRY) split = carry_.size();
    rawHtml(std::string_view(carry_).substr(0, split));
    carry_.erase(0, split);
  }

  void rawHtml(std::string_view s) {
    size_t i = 0;
    while (i < s.size()) {
      if (!skipUntilClose_.empty()) {
        // Script and style bodies are not text; GitHub does not show them.
        const size_t end = findNoCase(s, "</" + skipUntilClose_, i);
        if (end == std::string_view::npos) return;
        skipUntilClose_.clear();
        i = end;
      }
      const size_t lt = s.find('<', i);
      const size_t textEnd = lt == std::string_view::npos ? s.size() : lt;
      if (textEnd > i) sink_.text(decodeEntities(s.substr(i, textEnd - i)));
      if (lt == std::string_view::npos) break;
      const std::string_view rest = s.substr(lt);
      if (startsWith(rest, "<!--")) {
        const size_t end = rest.find("-->", 4);
        i = end == std::string_view::npos ? s.size() : lt + end + 3;
        continue;
      }
      if (startsWith(rest, "<!") || startsWith(rest, "<?")) {
        const size_t end = rest.find('>');
        i = end == std::string_view::npos ? s.size() : lt + end + 1;
        continue;
      }
      ParsedTag tag;
      const size_t len = parseTag(rest, tag);
      if (len == 0) {
        sink_.put("&lt;");
        i = lt + 1;
        continue;
      }
      i = lt + len;
      if (!tag.closing && (asciiEqualsIgnoreCase(tag.name, "script") || asciiEqualsIgnoreCase(tag.name, "style") ||
                           asciiEqualsIgnoreCase(tag.name, "template"))) {
        skipUntilClose_.assign(tag.name);
        continue;
      }
      const RawTag* t = findRawTag(tag.name);
      if (!t) continue;  // unknown tag: drop it, keep the text around it
      if (tag.closing) {
        rawClose(*t);
      } else {
        rawOpen(*t, tag);
      }
    }
  }

  Sink sink_;
  std::string_view folder_;
  const AnchorList& anchors_;
  std::vector<OpenElement> stack_;
  size_t flattened_ = 0;  // Markdown elements past MAX_DEPTH, still open
  std::vector<bool> linkKept_;
  size_t headingCount_ = 0;
  unsigned imageDepth_ = 0;
  std::string imageSrc_;
  std::string imageAlt_;
  bool inHtmlBlock_ = false;
  std::string carry_;           // unfinished tag at the end of an HTML block line
  std::string skipUntilClose_;  // inside <script>/<style>/<template>
};

int enterBlockCb(MD_BLOCKTYPE type, void* detail, void* user) {
  return static_cast<Renderer*>(user)->enterBlock(type, detail);
}
int leaveBlockCb(MD_BLOCKTYPE type, void* detail, void* user) {
  return static_cast<Renderer*>(user)->leaveBlock(type, detail);
}
int enterSpanCb(MD_SPANTYPE type, void* detail, void* user) {
  return static_cast<Renderer*>(user)->enterSpan(type, detail);
}
int leaveSpanCb(MD_SPANTYPE type, void* detail, void* user) {
  return static_cast<Renderer*>(user)->leaveSpan(type, detail);
}
int textCb(MD_TEXTTYPE type, const MD_CHAR* text, MD_SIZE size, void* user) {
  return static_cast<Renderer*>(user)->text(type, std::string_view(text, size));
}

// --- Heading scan ----------------------------------------------------------

// Valid UTF-8 with every bad byte replaced by U+FFFD, for TOC titles.
std::string repairUtf8(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size();) {
    const auto c = static_cast<unsigned char>(s[i]);
    bool xmlChar = true;
    const size_t len = c < 0x80 ? 1 : Sink::utf8SequenceLength(s.substr(i), xmlChar);
    if (len == 0 || !xmlChar) {
      out.append("\xEF\xBF\xBD");
      i += len == 0 ? 1 : len;
    } else {
      out.append(s.substr(i, len));
      i += len;
    }
  }
  return out;
}

// Lower case for Latin, Greek and Cyrillic letters (the inverse of
// utf8SmallCapsUpper); other code points are returned unchanged.
uint32_t lowerLetter(const uint32_t cp) {
  if (cp >= 'A' && cp <= 'Z') return cp + 0x20;
  if (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7) return cp + 0x20;
  if (cp == 0x178) return 0xFF;
  if (cp >= 0x100 && cp <= 0x17F) {
    // Latin Extended-A pairs: upper case on even code points, except the two odd-aligned runs.
    const bool oddAligned = (cp >= 0x139 && cp <= 0x148) || (cp >= 0x179 && cp <= 0x17E);
    if (cp == 0x130 || cp == 0x131 || cp == 0x138 || cp == 0x149 || cp == 0x17F) return cp;
    return (cp % 2 == (oddAligned ? 1u : 0u)) ? cp + 1 : cp;
  }
  if (cp >= 0x391 && cp <= 0x3A9 && cp != 0x3A2) return cp + 0x20;  // Greek
  if (cp >= 0x410 && cp <= 0x42F) return cp + 0x20;                 // Cyrillic
  if (cp >= 0x400 && cp <= 0x40F) return cp + 0x50;
  return cp;
}

// GitHub's heading anchors (github-slugger): lower case, spaces to '-', and
// punctuation removed, so "## Getting Started!" is "#getting-started".
// Approximation: lower case covers Latin, Greek and Cyrillic, and the non-ASCII
// punctuation removed is the Latin-1 symbols, General Punctuation, CJK
// punctuation and full-width ASCII punctuation.
std::string slugify(std::string_view text) {
  std::string slug;
  for (size_t i = 0; i < text.size();) {
    const auto c = static_cast<unsigned char>(text[i]);
    if (c < 0x80) {
      if (c >= 'A' && c <= 'Z') {
        slug.push_back(static_cast<char>(c - 'A' + 'a'));
      } else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_') {
        slug.push_back(static_cast<char>(c));
      } else if (c == ' ') {
        slug.push_back('-');
      }
      i++;
      continue;
    }
    const size_t len = Sink::validUtf8Length(text.substr(i));
    if (len == 0) {
      i++;
      continue;
    }
    uint32_t cp = len == 2 ? (c & 0x1F) : len == 3 ? (c & 0x0F) : (c & 0x07);
    for (size_t k = 1; k < len; k++) cp = (cp << 6) | (static_cast<unsigned char>(text[i + k]) & 0x3F);
    i += len;
    const bool punctuation = (cp >= 0xA0 && cp <= 0xBF) ||      // Latin-1 symbols
                             (cp >= 0x2000 && cp <= 0x206F) ||  // General Punctuation
                             (cp >= 0x3000 && cp <= 0x303F) ||  // CJK Symbols and Punctuation
                             (cp >= 0xFF01 && cp <= 0xFF0F) || (cp >= 0xFF1A && cp <= 0xFF20) ||
                             (cp >= 0xFF3B && cp <= 0xFF40) || (cp >= 0xFF5B && cp <= 0xFF65);  // full-width
    if (punctuation) continue;
    if (cp == 0x130) {
      slug.append("i\xCC\x87");  // capital I with dot lower-cases to i + combining dot
      continue;
    }
    appendUtf8(slug, lowerLetter(cp));
  }
  return slug;
}

struct HeadingScan {
  HeadingScan(HeadingFn fn, void* ctx) : fn(fn), ctx(ctx) {}
  HeadingFn fn;
  void* ctx;
  unsigned count = 0;
  int depth = 0;  // > 0 while inside a heading
  uint8_t level = 0;
  std::string text;
  // Slug hash -> times seen. Hashes, not strings: hundreds of small strings
  // would each be an internal-RAM allocation on PSRAM boards.
  std::unordered_map<uint64_t, unsigned> used;

  static uint64_t hash(std::string_view s) {
    uint64_t h = 14695981039346656037ull;  // FNV-1a
    for (const char c : s) {
      h ^= static_cast<uint8_t>(c);
      h *= 1099511628211ull;
    }
    return h;
  }

  // github-slugger's de-duplication: "intro", "intro-1", "intro-2". Headings
  // past MAX_ANCHORED_HEADINGS get none, which bounds this map and the anchor
  // list render() keeps (the chapter parser records at most 1024 ids anyway).
  std::string uniqueAnchor(const std::string& title) {
    if (count > MAX_ANCHORED_HEADINGS) return {};
    std::string base = slugify(title);
    if (base.empty()) base = "md-h" + std::to_string(count);
    std::string anchor = base;
    const uint64_t baseHash = hash(base);
    while (used.count(hash(anchor))) anchor = base + "-" + std::to_string(++used[baseHash]);
    used.emplace(hash(anchor), 0);
    return anchor;
  }
};

int scanEnterBlock(MD_BLOCKTYPE type, void* detail, void* user) {
  auto* s = static_cast<HeadingScan*>(user);
  if (type == MD_BLOCK_H) {
    const unsigned level = static_cast<MD_BLOCK_H_DETAIL*>(detail)->level;
    s->level = static_cast<uint8_t>(level >= 1 && level <= 6 ? level : 6);
    s->depth = 1;
    s->count++;
    s->text.clear();
  }
  return 0;
}

int scanLeaveBlock(MD_BLOCKTYPE type, void*, void* user) {
  auto* s = static_cast<HeadingScan*>(user);
  if (type == MD_BLOCK_H && s->depth > 0) {
    s->depth = 0;
    // Collapse runs of whitespace left by soft breaks and trim the ends.
    std::string clean;
    clean.reserve(s->text.size());
    for (const char c : s->text) {
      const bool space = c == ' ' || c == '\t' || c == '\n';
      if (space) {
        if (!clean.empty() && clean.back() != ' ') clean.push_back(' ');
      } else {
        clean.push_back(c);
      }
    }
    if (!clean.empty() && clean.back() == ' ') clean.pop_back();
    clean = repairUtf8(clean);
    const std::string anchor = s->uniqueAnchor(clean);
    s->fn(s->ctx, Heading{s->level, clean, anchor});
  }
  return 0;
}

int scanSpan(MD_SPANTYPE, void*, void*) { return 0; }

int scanText(MD_TEXTTYPE type, const MD_CHAR* text, MD_SIZE size, void* user) {
  auto* s = static_cast<HeadingScan*>(user);
  if (s->depth == 0) return 0;
  // Enough for any title and slug, and it bounds the copies a huge heading makes.
  constexpr size_t MAX_HEADING_TEXT = 256;
  if (s->text.size() >= MAX_HEADING_TEXT) return 0;
  std::string_view t(text, size);
  if (s->text.size() + t.size() > MAX_HEADING_TEXT) {
    if (type == MD_TEXT_ENTITY) return 0;  // half an entity reference is not text
    size_t keep = MAX_HEADING_TEXT - s->text.size();
    while (keep > 0 && (static_cast<unsigned char>(t[keep]) & 0xC0) == 0x80) keep--;  // whole characters only
    t = t.substr(0, keep);
  }
  switch (type) {
    case MD_TEXT_ENTITY:
      appendDecodedEntity(s->text, t);
      break;
    case MD_TEXT_BR:
    case MD_TEXT_SOFTBR:
      s->text.push_back(' ');
      break;
    case MD_TEXT_NULLCHAR:
      appendUtf8(s->text, 0xFFFD);
      break;
    case MD_TEXT_HTML:
      break;  // inline tags inside a heading do not belong in its title
    default:
      s->text.append(t);
      break;
  }
  return 0;
}

// md4c does not skip a byte order mark, which would hide a heading or list on
// the first line.
std::string_view withoutBom(std::string_view s) { return startsWith(s, "\xEF\xBB\xBF") ? s.substr(3) : s; }

}  // namespace

RenderResult render(std::string_view source, std::string_view title, std::string_view folder, Print& out) {
  source = withoutBom(source);
  // Heading anchors depend on the heading text, which arrives after the
  // heading opens, so they are worked out in a first pass. It also shows that
  // md4c fits in memory before any output is written.
  AnchorList anchors;
  if (!forEachHeading(
          source,
          [](void* ctx, const Heading& h) {
            // Only the first MAX_ANCHORED_HEADINGS have one, so indices still match.
            if (!h.anchor.empty()) static_cast<AnchorList*>(ctx)->add(h.anchor);
          },
          &anchors)) {
    return {false, false, false};
  }
  Renderer renderer(out, folder, anchors);
  renderer.beginDocument(title);
  MD_PARSER parser{};
  parser.flags = PARSER_FLAGS;
  parser.enter_block = enterBlockCb;
  parser.leave_block = leaveBlockCb;
  parser.enter_span = enterSpanCb;
  parser.leave_span = leaveSpanCb;
  parser.text = textCb;
  const int rc = md_parse(source.data(), static_cast<MD_SIZE>(source.size()), &parser, &renderer);
  renderer.endDocument(rc != 0);
  return {true, renderer.ok(), rc == 0};
}

bool forEachHeading(std::string_view source, HeadingFn fn, void* ctx) {
  source = withoutBom(source);
  HeadingScan scan(fn, ctx);
  MD_PARSER parser{};
  parser.flags = PARSER_FLAGS;
  parser.enter_block = scanEnterBlock;
  parser.leave_block = scanLeaveBlock;
  parser.enter_span = scanSpan;
  parser.leave_span = scanSpan;
  parser.text = scanText;
  return md_parse(source.data(), static_cast<MD_SIZE>(source.size()), &parser, &scan) == 0;
}

}  // namespace MarkdownToHtml
