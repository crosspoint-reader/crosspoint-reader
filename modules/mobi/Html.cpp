#include "Html.h"

#include <ctype.h>
#include <htmlEntities.h>
#include <stdio.h>
#include <strings.h>

namespace html {
namespace {

using cpm::Text;
using cpm::Vec;

constexpr uint32_t MAX_OPEN_ELEMENTS = 100;

enum Kind : uint8_t { INLINE, BLOCK, VOID, DROP_CONTENT };

struct Element {
  const char* name;
  Kind kind;
  const char* output = nullptr;  // when it differs from `name`
};

// Tags that are not listed are dropped; their content stays.
constexpr Element ELEMENTS[] = {
    {"p", BLOCK},
    {"div", BLOCK},
    {"h1", BLOCK},
    {"h2", BLOCK},
    {"h3", BLOCK},
    {"h4", BLOCK},
    {"h5", BLOCK},
    {"h6", BLOCK},
    {"blockquote", BLOCK},
    {"ul", BLOCK},
    {"ol", BLOCK},
    {"li", BLOCK},
    {"dl", BLOCK, "div"},
    {"dt", BLOCK, "p"},
    {"dd", BLOCK, "div"},
    {"table", BLOCK},
    {"tr", BLOCK},
    {"td", BLOCK},
    {"th", BLOCK},
    {"pre", BLOCK},
    {"center", BLOCK, "div"},
    {"section", BLOCK, "div"},
    {"figure", BLOCK},
    {"figcaption", BLOCK, "p"},
    {"caption", BLOCK, "p"},
    {"b", INLINE},
    {"strong", INLINE},
    {"i", INLINE},
    {"em", INLINE},
    {"u", INLINE},
    {"ins", INLINE},
    {"s", INLINE},
    {"strike", INLINE},
    {"del", INLINE},
    {"sub", INLINE},
    {"sup", INLINE},
    {"small", INLINE},
    {"big", INLINE},
    {"span", INLINE},
    {"a", INLINE},
    {"code", INLINE},
    {"tt", INLINE, "code"},
    {"cite", INLINE, "em"},
    {"ruby", INLINE},
    {"rt", INLINE},
    {"rp", INLINE},
    {"br", VOID},
    {"hr", VOID},
    {"img", VOID},
    {"image", VOID, "img"},
    {"head", DROP_CONTENT},
    {"script", DROP_CONTENT},
    {"style", DROP_CONTENT},
    {"guide", DROP_CONTENT},
};

bool same(const char* text, size_t length, const char* expected) {
  return strlen(expected) == length && !strncasecmp(text, expected, length);
}

const Element* findElement(const Tag& tag) {
  for (const Element& element : ELEMENTS) {
    if (tag.is(element.name)) return &element;
  }
  return nullptr;
}

const char* outputName(const Element& element) { return element.output ? element.output : element.name; }

bool isAny(const Element& element, std::initializer_list<const char*> names) {
  for (const char* name : names) {
    if (!strcmp(element.name, name)) return true;
  }
  return false;
}

struct Writer {
  const Options& options;
  Vec<const Element*> open;
  size_t nextAnchor = 0;
  uint32_t pendingId = 0;
  bool hasPendingId = false;
  Text scratch;
  Text style;

  void closeTop() {
    const Element& element = *open.back();
    --open.size;
    cpm::put("</");
    cpm::put(outputName(element));
    cpm::put(isAny(element, {"b", "i", "em", "strong", "span", "a"}) ? ">" : ">\n");
  }

  // Closes the innermost `names` element, unless one of `limits` is met first.
  void closeInnermost(std::initializer_list<const char*> names, std::initializer_list<const char*> limits) {
    for (size_t i = open.size; i-- > 0;) {
      if (isAny(*open[i], names)) {
        while (open.size > i) closeTop();
        return;
      }
      if (isAny(*open[i], limits)) return;
    }
  }

  void putDecoded(const char* text, size_t bytes) {
    scratch.clear();
    decode(text, bytes, options.encoding, scratch);
    cpm::putEscaped(scratch.data, scratch.size);
  }

  void putAttribute(const char* name, const char* text, size_t bytes) {
    cpm::put(" ");
    cpm::put(name);
    cpm::put("=\"");
    putDecoded(text, bytes);
    cpm::put("\"");
  }

  void putPendingId() {
    char id[24];
    snprintf(id, sizeof(id), " id=\"p%lu\"", static_cast<unsigned long>(pendingId));
    cpm::put(id);
    hasPendingId = false;
  }

  void flushPendingId() {
    if (!hasPendingId) return;
    cpm::put("<a");
    putPendingId();
    cpm::put("></a>");
  }

  // Takes the anchors that lie before `position`.
  void passAnchors(uint32_t position) {
    while (nextAnchor < options.anchorCount && options.anchors[nextAnchor] < position) {
      flushPendingId();
      pendingId = options.anchors[nextAnchor++];
      hasPendingId = true;
    }
  }

  void text(const char* at, const char* end, uint32_t position) {
    while (at < end) {
      passAnchors(position + 1);
      size_t length = end - at;
      if (nextAnchor < options.anchorCount && options.anchors[nextAnchor] - position < length) {
        length = options.anchors[nextAnchor] - position;
      }
      flushPendingId();
      putDecoded(at, length);
      at += length;
      position += length;
    }
  }

  void addStyle(const char* property, const Attribute& value) {
    style.add(property);
    style.append(value.value, value.valueLength);
    if (value.valueLength && isdigit(static_cast<unsigned char>(value.value[value.valueLength - 1]))) style.add("px");
    style.add(';');
  }

  void startElement(const Tag& tag, const Element& element) {
    const bool image = !strcmp(outputName(element), "img");
    Text target;
    if (image) {
      options.image(tag, target);
      if (!target.size) return;
    }
    if (element.kind == BLOCK || !strcmp(element.name, "hr")) {
      closeInnermost({"p"}, {"table", "td", "th", "div", "blockquote", "li", "section"});
    }
    if (tag.is("li")) closeInnermost({"li"}, {"ul", "ol"});
    if (tag.is("dt") || tag.is("dd")) closeInnermost({"dt", "dd"}, {"dl"});
    if (tag.is("tr")) closeInnermost({"tr"}, {"table"});
    if (tag.is("td") || tag.is("th")) closeInnermost({"td", "th"}, {"tr", "table"});
    if (tag.is("a")) closeInnermost({"a"}, {"p", "div", "td", "th", "li"});
    if (open.size >= MAX_OPEN_ELEMENTS) return;

    cpm::put("<");
    cpm::put(outputName(element));
    const Attribute* id = tag.find("id");
    if (!id && tag.is("a")) id = tag.find("name");
    if (id && id->valueLength) {
      putAttribute("id", id->value, id->valueLength);
    } else if (hasPendingId) {
      putPendingId();
    }
    if (const Attribute* classes = tag.find("class")) putAttribute("class", classes->value, classes->valueLength);

    style.clear();
    if (!image && element.kind == BLOCK) {
      if (tag.is("center")) style.add("text-align:center;");
      if (tag.is("figcaption") || tag.is("caption")) style.add("text-align:center;");
      if (tag.is("dt")) style.add("font-weight:bold;");
      if (tag.is("dd")) style.add("margin-left:2em;");
      if (const Attribute* align = tag.find("align")) {
        style.add("text-align:");
        style.append(align->value, align->valueLength);
        style.add(';');
      }
      // MOBI 6 uses these two for the space above a paragraph and its first-line indent.
      if (tag.is("p") || tag.is("div")) {
        if (const Attribute* height = tag.find("height")) addStyle("margin-top:", *height);
        if (const Attribute* width = tag.find("width")) addStyle("text-indent:", *width);
      }
    }
    if (const Attribute* own = tag.find("style")) style.append(own->value, own->valueLength);
    if (style.size) {
      cpm::put(" style=\"");
      putDecoded(style.data, style.size);
      cpm::put("\"");
    }
    for (const char* span : {"colspan", "rowspan"}) {
      if (const Attribute* value = tag.find(span)) {
        char number[32];
        snprintf(number, sizeof(number), " %s=\"%d\"", span, value->valueLength ? atoi(value->value) : 1);
        cpm::put(number);
      }
    }
    if (tag.is("a")) {
      options.link(tag, target);
      if (target.size) {
        cpm::put(" href=\"");
        cpm::putEscaped(target.data, target.size);
        cpm::put("\"");
      }
    }
    if (image) {
      cpm::put(" src=\"");
      cpm::putEscaped(target.data, target.size);
      cpm::put("\" alt=\"\"");
    }
    target.release();
    if (element.kind == VOID) {
      cpm::put("/>");
    } else {
      cpm::put(">");
      open.push(&element);
    }
  }

  void endElement(const Element& element) {
    if (element.kind == VOID) return;
    if (isAny(element, {"table", "tr", "td", "th"})) {
      closeInnermost({element.name}, {});
    } else {
      closeInnermost({element.name}, {"td", "th"});
    }
  }
};

}  // namespace

bool Tag::is(const char* expected) const { return same(name, nameLength, expected); }

const Attribute* Tag::find(const char* attributeName) const {
  for (uint32_t i = 0; i < attributeCount; i++) {
    if (same(attributes[i].name, attributes[i].nameLength, attributeName)) return &attributes[i];
  }
  return nullptr;
}

const char* parseTag(const char* at, const char* end, Tag& tag) {
  const auto space = [](char c) { return isspace(static_cast<unsigned char>(c)) != 0; };
  tag.attributeCount = 0;
  tag.closing = false;
  ++at;
  if (end - at >= 3 && !memcmp(at, "!--", 3)) {
    tag.name = at;
    tag.nameLength = 0;
    const auto* close = static_cast<const char*>(memmem(at, end - at, "-->", 3));
    return close ? close + 3 : end;
  }
  if (at < end && *at == '/') {
    tag.closing = true;
    ++at;
  }
  if (at >= end || (!isalpha(static_cast<unsigned char>(*at)) && *at != '!' && *at != '?')) return nullptr;
  tag.name = at;
  while (at < end && !space(*at) && *at != '>' && *at != '/') ++at;
  tag.nameLength = at - tag.name;
  while (true) {
    while (at < end && (space(*at) || *at == '/')) ++at;
    if (at >= end) return end;
    if (*at == '>') return at + 1;
    Attribute attribute{};
    attribute.name = at;
    while (at < end && !space(*at) && *at != '=' && *at != '>') ++at;
    attribute.nameLength = at - attribute.name;
    while (at < end && space(*at)) ++at;
    attribute.value = at;
    if (at < end && *at == '=') {
      ++at;
      while (at < end && space(*at)) ++at;
      if (at < end && (*at == '"' || *at == '\'')) {
        const char quote = *at++;
        attribute.value = at;
        while (at < end && *at != quote) ++at;
        attribute.valueLength = at - attribute.value;
        if (at < end) ++at;
      } else {
        attribute.value = at;
        while (at < end && !space(*at) && *at != '>') ++at;
        attribute.valueLength = at - attribute.value;
      }
    }
    if (attribute.nameLength && tag.attributeCount < sizeof(tag.attributes) / sizeof(tag.attributes[0])) {
      tag.attributes[tag.attributeCount++] = attribute;
    }
    if (!attribute.nameLength && at < end) ++at;
  }
}

void decode(const char* text, size_t bytes, const cpm::Encoding* encoding, Text& out) {
  const char* at = text;
  const char* end = text + bytes;
  const auto copy = [&](const char* from, const char* to) {
    if (!encoding) {
      if (to > from) cpm::cleanUtf8(from, to - from, out);
      return;
    }
    for (; from < to; ++from) {
      const auto c = static_cast<uint8_t>(*from);
      out.addUtf8(c >= 0x80 ? encoding->upper[c - 0x80] : c < 0x20 && !isspace(c) ? ' ' : c);
    }
  };
  const char* plain = at;
  while (at < end) {
    if (*at != '&') {
      ++at;
      continue;
    }
    const char* close = at + 1;
    while (close < end && close - at < 12 && *close != ';' && *close != '&' && !isspace(static_cast<uint8_t>(*close))) {
      ++close;
    }
    if (close >= end || *close != ';') {
      ++at;
      continue;
    }
    uint32_t codepoint = 0;
    const char* value = nullptr;
    if (at[1] == '#') {
      codepoint = at[2] == 'x' || at[2] == 'X' ? strtoul(at + 3, nullptr, 16) : strtoul(at + 2, nullptr, 10);
      if (codepoint >= 0x80 && codepoint < 0xA0) codepoint = cpm::findEncoding("windows-1252")->upper[codepoint - 0x80];
    } else {
      value = lookupHtmlEntity(at, close + 1 - at);
    }
    if (!codepoint && !value) {
      ++at;
      continue;
    }
    copy(plain, at);
    if (value) {
      out.add(value);
    } else {
      out.addUtf8(codepoint);
    }
    plain = at = close + 1;
  }
  copy(plain, end);
}

void write(const char* begin, const char* end, const Options& options) {
  Writer writer{options, {}, 0, 0, false, {}, {}};
  auto* tag = static_cast<Tag*>(malloc(sizeof(Tag)));
  const char* at = begin;
  while (at < end) {
    const auto* open = static_cast<const char*>(memchr(at, '<', end - at));
    const char* next = open ? parseTag(open, end, *tag) : end;
    if (open && !next) {  // a stray '<' is text
      writer.text(at, open + 1, options.position + (at - begin));
      at = open + 1;
      continue;
    }
    const char* textEnd = open ? open : end;
    writer.text(at, textEnd, options.position + (at - begin));
    at = next;
    if (!open) break;
    writer.passAnchors(options.position + (next - begin));
    const Element* element = findElement(*tag);
    if (!element) continue;
    if (element->kind == DROP_CONTENT) {
      if (tag->closing) continue;
      char closing[16];
      const int length = snprintf(closing, sizeof(closing), "</%s", element->name);
      for (const char* close = at; close + length <= end; ++close) {
        if (*close == '<' && !strncasecmp(close, closing, length)) {
          at = close;
          break;
        }
      }
      writer.passAnchors(options.position + (at - begin));
    } else if (tag->closing) {
      writer.endElement(*element);
    } else {
      writer.startElement(*tag, *element);
    }
  }
  writer.flushPendingId();
  while (writer.open.size) writer.closeTop();
  writer.open.release();
  writer.scratch.release();
  writer.style.release();
  free(tag);
}

}  // namespace html
