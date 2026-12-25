// FictionBook 2 to XHTML. The file is indexed once; each chapter is converted when it is asked for.

#include <stdio.h>

#include "Fb2Index.h"

using cpm::Vec;
using fb2::book;

namespace {

constexpr const char* IMAGE_EXTENSIONS[] = {"jpg", "png", "gif"};
constexpr char XML_HEADER[] = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<html><head><title></title></head><body>\n";

// What an FB2 element becomes. `open` ends before the '>' so that an id can follow.
struct Mapping {
  const char* name;
  const char* open;
  const char* close;
};
constexpr Mapping MAPPINGS[] = {
    {"p", "<p", "</p>"},
    {"v", "<p", "</p>"},
    {"emphasis", "<em", "</em>"},
    {"strong", "<strong", "</strong>"},
    {"strikethrough", "<del", "</del>"},
    {"sub", "<sub", "</sub>"},
    {"sup", "<sup", "</sup>"},
    {"subtitle", "<h4", "</h4>"},
    {"section", "<div", "</div>"},
    {"poem", "<div style=\"margin: 1em 0 1em 2em\"", "</div>"},
    {"stanza", "<div style=\"margin-bottom: 1em\"", "</div>"},
    {"cite", "<blockquote", "</blockquote>"},
    {"epigraph", "<blockquote style=\"font-style: italic\"", "</blockquote>"},
    {"annotation", "<blockquote", "</blockquote>"},
    {"text-author", "<p style=\"text-align: right; font-style: italic\"", "</p>"},
    {"date", "<p style=\"text-align: right\"", "</p>"},
    {"table", "<table", "</table>"},
    {"tr", "<tr", "</tr>"},
    {"td", "<td", "</td>"},
    {"th", "<th", "</th>"},
};

struct Conversion {
  Vec<const char*> closers;  // null for an element that is dropped
  uint32_t level = 1;
  uint32_t titleDepth = 0;
  bool titleHasLine = false;
};

void put(const char* text) { cpm::put(text); }

void putId(const char* id) {
  if (!id) return;
  put(" id=\"");
  cpm::putEscaped(id, strlen(id));
  put("\"");
}

void itemName(char (&name)[24], uint32_t index) { snprintf(name, sizeof(name), "section%u.xhtml", unsigned(index)); }

void putImage(const char* link) {
  const int index = link && *link == '#' ? fb2::findImage(link + 1) : -1;
  if (index < 0) return;
  char tag[64];
  snprintf(tag, sizeof(tag), "<img src=\"image%d.%s\" alt=\"\"/>", index, IMAGE_EXTENSIONS[book.images[index].type]);
  put(tag);
}

void startElement(void* user, const char* name, const char** attributes) {
  Conversion& state = *static_cast<Conversion*>(user);
  if (const char* colon = strchr(name, ':')) name = colon + 1;
  const char* id = fb2::attribute(attributes, "id");
  const char* close = nullptr;

  if (!strcmp(name, "title")) {
    static constexpr const char* CLOSERS[] = {"</h1>", "</h2>", "</h3>"};
    const uint32_t level = state.level < 3 ? state.level : 2;
    put(level == 0 ? "<h1" : level == 1 ? "<h2" : "<h3");
    putId(id);
    put(">");
    close = CLOSERS[level < 2 ? level : 2];
    state.titleDepth = state.closers.size + 1;
    state.titleHasLine = false;
  } else if (state.titleDepth && (!strcmp(name, "p") || !strcmp(name, "empty-line"))) {
    if (state.titleHasLine) put("<br/>");
    state.titleHasLine = true;
  } else if (!strcmp(name, "empty-line")) {
    put("<p>\xC2\xA0</p>");
  } else if (!strcmp(name, "image")) {
    putImage(fb2::attribute(attributes, "href"));
  } else if (!strcmp(name, "a")) {
    const char* link = fb2::attribute(attributes, "href");
    const char* type = fb2::attribute(attributes, "type");
    const bool note = type && !strcmp(type, "note");
    if (link) {
      put(note ? "<sup><a href=\"" : "<a href=\"");
      if (*link == '#') {
        if (const fb2::Anchor* anchor = fb2::findAnchor(link + 1)) {
          char target[24];
          itemName(target, anchor->item);
          put(target);
        }
      }
      cpm::putEscaped(link, strlen(link));
      put("\"");
      putId(id);
      put(">");
      close = note ? "</a></sup>" : "</a>";
    }
  } else {
    for (const Mapping& mapping : MAPPINGS) {
      if (strcmp(mapping.name, name)) continue;
      put(mapping.open);
      putId(id);
      for (const char* span : {"colspan", "rowspan"}) {
        const char* value = fb2::attribute(attributes, span);
        if (!value) continue;
        char text[32];
        snprintf(text, sizeof(text), " %s=\"%d\"", span, atoi(value));
        put(text);
      }
      put(">");
      close = mapping.close;
      break;
    }
  }
  state.closers.push(close);
}

void endElement(void* user, const char*) {
  Conversion& state = *static_cast<Conversion*>(user);
  if (state.titleDepth == state.closers.size) state.titleDepth = 0;
  if (const char* close = state.closers.back()) put(close);
  --state.closers.size;
}

void characters(void*, const char* text, int length) { cpm::putEscaped(text, length); }

void skippedEntity(void*, const char* name, int) {
  if (!strcmp(name, "nbsp")) put("\xC2\xA0");
}

void feed(XML_Parser parser, const char* text) {
  if (!book.utf16) {
    XML_Parse(parser, text, strlen(text), 0);
    return;
  }
  Vec<char> wide;
  for (; *text; ++text) {
    const bool little = book.utf16 == 0xFF;
    wide.push(little ? *text : 0);
    wide.push(little ? 0 : *text);
  }
  XML_Parse(parser, wide.data, wide.size, 0);
  wide.release();
}

void convert(const fb2::Item& item) {
  auto* state = cpm::create<Conversion>();
  state->level = item.level;
  XML_Parser parser = fb2::createParser();
  XML_SetUserData(parser, state);
  if (book.utf16) {
    const char mark[2] = {static_cast<char>(book.utf16), static_cast<char>(book.utf16 == 0xFF ? 0xFE : 0xFF)};
    XML_Parse(parser, mark, 2, 0);
  } else if (book.encoding[0]) {
    XML_SetEncoding(parser, book.encoding);
  }
  feed(parser, "<x>");
  XML_SetElementHandler(parser, startElement, endElement);
  XML_SetCharacterDataHandler(parser, characters);
  XML_SetSkippedEntityHandler(parser, skippedEntity);
  char buffer[2048];
  for (uint32_t at = item.start; at < item.end && !cpm::stopped();) {
    const uint32_t part = item.end - at < sizeof(buffer) ? item.end - at : sizeof(buffer);
    cpm::readSource(at, buffer, part);
    if (XML_Parse(parser, buffer, part, 0) != XML_STATUS_OK) {
      cpm::logf("FB2 chapter: %s", XML_ErrorString(XML_GetErrorCode(parser)));
      break;
    }
    at += part;
  }
  while (state->closers.size) endElement(state, "");
  XML_ParserFree(parser);
  state->closers.release();
  free(state);
}

void writeImage(const fb2::Image& image) {
  uint32_t bits = 0;
  int count = 0;
  char buffer[2048];
  for (uint32_t at = image.start; at < image.end && !cpm::stopped();) {
    const uint32_t part = image.end - at < sizeof(buffer) ? image.end - at : sizeof(buffer);
    cpm::readSource(at, buffer, part);
    at += part;
    for (uint32_t i = 0; i < part; i++) {
      const char c = buffer[i];
      int value;
      if (c >= 'A' && c <= 'Z') {
        value = c - 'A';
      } else if (c >= 'a' && c <= 'z') {
        value = c - 'a' + 26;
      } else if (c >= '0' && c <= '9') {
        value = c - '0' + 52;
      } else if (c == '+') {
        value = 62;
      } else if (c == '/') {
        value = 63;
      } else {
        continue;  // white space and padding
      }
      bits = bits << 6 | value;
      count += 6;
      if (count >= 8) {
        count -= 8;
        const char byte = static_cast<char>(bits >> count);
        cpm::put(&byte, 1);
      }
    }
  }
}

CpmStatus open() {
  fb2::loadIndex();
  return CPM_OK;
}

CpmStatus describe(const CpmBookSink& sink) {
  char name[32];
  const char* title = book.title ? fb2::text(book.title) : cpm::source().title;
  sink.metadata(sink.ctx, CPM_TITLE, title);
  if (book.author) sink.metadata(sink.ctx, CPM_AUTHOR, fb2::text(book.author));
  if (book.language) sink.metadata(sink.ctx, CPM_LANGUAGE, fb2::text(book.language));
  const int cover = book.cover ? fb2::findImage(fb2::text(book.cover)) : -1;
  if (cover >= 0) {
    snprintf(name, sizeof(name), "image%d.%s", cover, IMAGE_EXTENSIONS[book.images[cover].type]);
    sink.metadata(sink.ctx, CPM_COVER_HREF, name);
  }
  const bool front = cover >= 0 || book.annotation.end > book.annotation.start;
  if (front) sink.spine(sink.ctx, "front.xhtml", book.annotation.end - book.annotation.start + 1);
  for (size_t i = 0; i < book.items.size; i++) {
    char item[24];
    itemName(item, i);
    sink.spine(sink.ctx, item, book.items[i].end - book.items[i].start);
  }
  bool listed = false;
  for (size_t i = 0; i < book.items.size; i++) {
    const fb2::Item& item = book.items[i];
    if (!item.title) continue;
    char target[24];
    itemName(target, i);
    sink.toc(sink.ctx, fb2::text(item.title), target, "", item.level ? item.level : 1);
    listed = true;
  }
  if (!listed) sink.toc(sink.ctx, title, "section0.xhtml", "", 1);
  return CPM_OK;
}

CpmStatus readItem(const char* href) {
  unsigned index;
  if (sscanf(href, "image%u.", &index) == 1) {
    if (index >= book.images.size) return CPM_NOT_FOUND;
    writeImage(book.images[index]);
    return CPM_OK;
  }
  const bool front = !strcmp(href, "front.xhtml");
  if (!front && (sscanf(href, "section%u.xhtml", &index) != 1 || index >= book.items.size)) return CPM_NOT_FOUND;
  put(XML_HEADER);
  if (front) {
    if (book.cover) {
      Vec<char> link;
      link.push('#');
      link.append(fb2::text(book.cover), strlen(fb2::text(book.cover)) + 1);
      put("<div style=\"text-align: center\">");
      putImage(link.data);
      put("</div>\n");
      link.release();
    }
    convert(book.annotation);
  } else {
    const fb2::Item& item = book.items[index];
    if (item.id) {
      put("<div");
      putId(fb2::text(item.id));
      put(">");
    }
    convert(item);
    if (item.id) put("</div>");
  }
  put("\n</body></html>\n");
  return CPM_OK;
}

}  // namespace

const CpmFormat cpmFormat = {open, describe, readItem, nullptr, nullptr, nullptr};
