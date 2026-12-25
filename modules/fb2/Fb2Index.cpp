#include "Fb2Index.h"

#include <Encodings.h>
#include <ctype.h>

namespace fb2 {

Index book;

namespace {

using cpm::Text;
using cpm::Vec;

constexpr uint32_t INDEX_MAGIC = 0x31324246;  // "FB21"; change it with the layout
constexpr uint32_t MAX_CUT_DEPTH = 3;         // deeper sections stay inside their parent's chapter
constexpr uint32_t MAX_DEPTH = 256;
constexpr uint32_t READ_BYTES = 16 * 1024;

struct StoredIndex {
  uint32_t magic;
  uint32_t sourceSize;
  char encoding[32];
  uint32_t utf16;
  uint32_t title, author, language, cover;
  Item annotation;
  uint32_t items, anchors, images, strings;
};

struct Scan {
  XML_Parser parser;
  uint32_t depth = 0;
  uint32_t sections = 0;
  bool inBody = false;
  bool mainBody = false;  // the first one; the others hold notes
  bool open = false;      // `current` is collecting
  bool hasContent = false;
  Item current{};
  uint32_t titleDepth = 0;  // inside the title of the current item
  uint32_t capture = 0;     // depth of the element whose text goes to `text`
  Text text;
  bool inTitleInfo = false;
  bool inAuthor = false;
  bool inCover = false;
  Text authors;
  uint32_t annotationDepth = 0;
  bool inBinary = false;
};

const char* localName(const char* name) {
  const char* colon = strchr(name, ':');
  return colon ? colon + 1 : name;
}

bool is(const char* name, const char* expected) { return !strcmp(localName(name), expected); }

uint32_t eventStart(const Scan& scan) { return XML_GetCurrentByteIndex(scan.parser); }
uint32_t eventEnd(const Scan& scan) { return eventStart(scan) + XML_GetCurrentByteCount(scan.parser); }

uint32_t addString(const char* value) {
  if (!*value) return 0;
  const uint32_t offset = book.strings.size;
  book.strings.append(value, strlen(value) + 1);
  return offset;
}

// Collapses white space in place.
const char* tidy(Text& text) {
  size_t out = 0;
  bool space = false;
  for (const char c : text) {
    if (isspace(static_cast<unsigned char>(c))) {
      space = out > 0;
      continue;
    }
    if (space) text[out++] = ' ';
    space = false;
    text[out++] = c;
  }
  text.size = out;
  return text.str();
}

void beginItem(Scan& scan, uint32_t at, uint32_t id) {
  scan.current = {at, at, id, 0, scan.sections};
  scan.open = true;
  scan.hasContent = false;
}

void endItem(Scan& scan, uint32_t at) {
  if (scan.open && scan.hasContent) {
    scan.current.end = at;
    book.items.push(scan.current);
  }
  scan.open = false;
}

void addAnchor(const Scan& scan, const char* id) {
  // The item being collected gets the next index. An empty one passes its anchors on, which is close enough.
  if (id && scan.inBody) book.anchors.push({hashText(id), static_cast<uint32_t>(book.items.size)});
}

void startElement(void* user, const char* name, const char** attributes) {
  Scan& scan = *static_cast<Scan*>(user);
  if (++scan.depth > MAX_DEPTH) cpm::fail(CPM_DAMAGED, "FB2 elements are nested too deep");
  const char* id = attribute(attributes, "id");

  if (scan.inBody) {
    if (is(name, "section")) {
      ++scan.sections;
      if (scan.mainBody && scan.sections <= MAX_CUT_DEPTH) {
        endItem(scan, eventStart(scan));
        addAnchor(scan, id);
        beginItem(scan, eventEnd(scan), id ? addString(id) : 0);
        return;
      }
    }
    addAnchor(scan, id);
    if (!is(name, "section")) scan.hasContent = true;
    if (is(name, "title") && !scan.titleDepth && !scan.current.title &&
        (scan.sections <= MAX_CUT_DEPTH || !scan.mainBody)) {
      scan.titleDepth = scan.depth;
      scan.text.clear();
    }
    return;
  }

  if (is(name, "body")) {
    scan.inBody = true;
    scan.mainBody = book.items.size == 0;
    scan.sections = 0;
    addAnchor(scan, id);
    beginItem(scan, eventEnd(scan), id ? addString(id) : 0);
  } else if (is(name, "title-info")) {
    scan.inTitleInfo = true;
  } else if (is(name, "binary")) {
    const char* type = attribute(attributes, "content-type");
    Image image{};
    image.id = addString(id ? id : "");
    image.start = eventEnd(scan);
    const char* hint = type && strchr(type, '/') ? type : id ? id : "";
    image.type = strcasestr(hint, "png") ? PNG : strcasestr(hint, "gif") ? GIF : JPEG;
    book.images.push(image);
    scan.inBinary = true;
  } else if (scan.inTitleInfo) {
    if (is(name, "author")) {
      scan.inAuthor = true;
      scan.text.clear();
    } else if (is(name, "coverpage")) {
      scan.inCover = true;
    } else if (is(name, "annotation")) {
      scan.annotationDepth = scan.depth;
      book.annotation = {eventEnd(scan), 0, 0, 0, 0};
    } else if (scan.inCover && is(name, "image") && !book.cover) {
      const char* link = attribute(attributes, "href");
      if (link && *link == '#') book.cover = addString(link + 1);
    } else if (is(name, "book-title") || is(name, "lang")) {
      scan.capture = scan.depth;
      scan.text.clear();
    } else if (scan.inAuthor && (is(name, "first-name") || is(name, "middle-name") || is(name, "last-name"))) {
      scan.capture = scan.depth;
      scan.text.add(' ');
    }
  }
}

void endElement(void* user, const char* name) {
  Scan& scan = *static_cast<Scan*>(user);
  if (scan.inBody) {
    if (scan.titleDepth) {
      scan.text.add(' ');  // between the title's paragraphs
      if (scan.titleDepth == scan.depth) {
        scan.titleDepth = 0;
        scan.current.title = addString(tidy(scan.text));
      }
    }
    if (is(name, "section")) {
      if (scan.mainBody && scan.sections <= MAX_CUT_DEPTH) {
        endItem(scan, eventStart(scan));
        --scan.sections;
        beginItem(scan, eventEnd(scan), 0);  // anything between this section and the next one
      } else {
        --scan.sections;
      }
    } else if (is(name, "body")) {
      endItem(scan, eventStart(scan));
      scan.inBody = false;
    }
  } else if (scan.inBinary) {
    book.images.back().end = eventStart(scan);
    scan.inBinary = false;
  } else if (scan.inTitleInfo) {
    if (scan.annotationDepth == scan.depth) {
      book.annotation.end = eventStart(scan);
      scan.annotationDepth = 0;
    } else if (is(name, "author")) {
      const char* author = tidy(scan.text);
      if (*author) {
        if (scan.authors.size) scan.authors.add(", ");
        scan.authors.add(author);
      }
      scan.inAuthor = false;
    } else if (is(name, "coverpage")) {
      scan.inCover = false;
    } else if (is(name, "book-title") && !book.title) {
      book.title = addString(tidy(scan.text));
    } else if (is(name, "lang") && !book.language) {
      book.language = addString(tidy(scan.text));
    } else if (is(name, "title-info")) {
      scan.inTitleInfo = false;
    }
    if (scan.capture == scan.depth) scan.capture = 0;
  }
  --scan.depth;
}

void characters(void* user, const char* text, int length) {
  Scan& scan = *static_cast<Scan*>(user);
  if (scan.titleDepth || scan.capture) scan.text.append(text, length);
}

void declaration(void*, const char*, const char* encoding, int) {
  if (encoding) strlcpy(book.encoding, encoding, sizeof(book.encoding));
}

int unknownEncoding(void*, const char* name, XML_Encoding* info) {
  const cpm::Encoding* encoding = cpm::findEncoding(name);
  if (!encoding) return XML_STATUS_ERROR;
  for (int i = 0; i < 128; i++) {
    info->map[i] = i;
    info->map[i + 128] = encoding->upper[i];
  }
  info->data = nullptr;
  info->convert = nullptr;
  info->release = nullptr;
  return XML_STATUS_OK;
}

template <typename T>
bool loadPart(uint32_t& offset, cpm::Vec<T>& part, uint32_t count) {
  part.reserve(count);
  part.size = count;
  const uint32_t bytes = count * sizeof(T);
  const bool complete = cpm::store()->load(cpm::store()->ctx, offset, part.data, bytes) == bytes;
  offset += bytes;
  return complete;
}

bool loadStored() {
  StoredIndex stored;
  if (!cpm::store() || cpm::store()->load(cpm::store()->ctx, 0, &stored, sizeof(stored)) != sizeof(stored))
    return false;
  constexpr uint32_t MAX_COUNT = 1 << 20;
  if (stored.magic != INDEX_MAGIC || stored.sourceSize != cpm::source().size || stored.items > MAX_COUNT ||
      stored.anchors > MAX_COUNT || stored.images > MAX_COUNT || stored.strings > 4 * MAX_COUNT || !stored.strings) {
    return false;
  }
  memcpy(book.encoding, stored.encoding, sizeof(book.encoding));
  book.utf16 = stored.utf16;
  book.title = stored.title;
  book.author = stored.author;
  book.language = stored.language;
  book.cover = stored.cover;
  book.annotation = stored.annotation;
  uint32_t offset = sizeof(stored);
  return loadPart(offset, book.items, stored.items) && loadPart(offset, book.anchors, stored.anchors) &&
         loadPart(offset, book.images, stored.images) && loadPart(offset, book.strings, stored.strings);
}

void saveIndex() {
  if (!cpm::store()) return;
  StoredIndex stored{};
  stored.magic = INDEX_MAGIC;
  stored.sourceSize = cpm::source().size;
  memcpy(stored.encoding, book.encoding, sizeof(stored.encoding));
  stored.utf16 = book.utf16;
  stored.title = book.title;
  stored.author = book.author;
  stored.language = book.language;
  stored.cover = book.cover;
  stored.annotation = book.annotation;
  stored.items = book.items.size;
  stored.anchors = book.anchors.size;
  stored.images = book.images.size;
  stored.strings = book.strings.size;
  Vec<char> data;
  data.append(reinterpret_cast<const char*>(&stored), sizeof(stored));
  data.append(reinterpret_cast<const char*>(book.items.data), book.items.size * sizeof(Item));
  data.append(reinterpret_cast<const char*>(book.anchors.data), book.anchors.size * sizeof(Anchor));
  data.append(reinterpret_cast<const char*>(book.images.data), book.images.size * sizeof(Image));
  data.append(book.strings.data, book.strings.size);
  if (!cpm::store()->save(cpm::store()->ctx, data.data, data.size)) cpm::logf("Could not store the FB2 index");
  data.release();
}

void scanFile() {
  auto* scan = cpm::create<Scan>();
  scan->parser = createParser();
  XML_SetUserData(scan->parser, scan);
  XML_SetElementHandler(scan->parser, startElement, endElement);
  XML_SetCharacterDataHandler(scan->parser, characters);
  XML_SetXmlDeclHandler(scan->parser, declaration);
  const uint32_t size = cpm::source().size;
  uint32_t offset = 0;
  bool complete = true;
  while (offset < size && complete) {
    const uint32_t part = size - offset < READ_BYTES ? size - offset : READ_BYTES;
    void* buffer = XML_GetBuffer(scan->parser, part);
    if (!buffer) cpm::fail(CPM_NO_MEMORY, "XML buffer");
    cpm::readSource(offset, buffer, part);
    if (offset == 0 && part >= 2) {
      const auto* bytes = static_cast<const uint8_t*>(buffer);
      if ((bytes[0] == 0xFF && bytes[1] == 0xFE) || (bytes[0] == 0xFE && bytes[1] == 0xFF)) book.utf16 = bytes[0];
    }
    offset += part;
    complete = XML_ParseBuffer(scan->parser, part, offset == size) == XML_STATUS_OK;
  }
  if (!complete) {
    cpm::logf("FB2 line %lu: %s", static_cast<unsigned long>(XML_GetCurrentLineNumber(scan->parser)),
              XML_ErrorString(XML_GetErrorCode(scan->parser)));
    // Keep what was read before the error; the chapter with the error is shown up to it.
    if (scan->inBinary) --book.images.size;
    if (scan->inBody) endItem(*scan, size);
  }
  book.author = addString(scan->authors.str());
  XML_ParserFree(scan->parser);
}

}  // namespace

const char* text(uint32_t offset) { return offset < book.strings.size ? &book.strings[offset] : ""; }

uint32_t hashText(const char* text) {
  uint32_t hash = 2166136261u;
  for (; *text; ++text) hash = (hash ^ static_cast<uint8_t>(*text)) * 16777619u;
  return hash;
}

const Anchor* findAnchor(const char* id) {
  const uint32_t hash = hashText(id);
  for (const Anchor& anchor : book.anchors) {
    if (anchor.hash == hash) return &anchor;
  }
  return nullptr;
}

int findImage(const char* id) {
  for (size_t i = 0; i < book.images.size; i++) {
    if (!strcmp(text(book.images[i].id), id)) return i;
  }
  return -1;
}

const char* attribute(const char** attributes, const char* name) {
  for (; *attributes; attributes += 2) {
    if (is(attributes[0], name)) return attributes[1];
  }
  return nullptr;
}

XML_Parser createParser() {
  XML_Parser parser = XML_ParserCreate(nullptr);
  if (!parser) cpm::fail(CPM_NO_MEMORY, "XML parser");
  XML_SetUnknownEncodingHandler(parser, unknownEncoding, nullptr);
  XML_UseForeignDTD(parser, XML_TRUE);  // an undefined entity such as &nbsp; is skipped, not an error
  return parser;
}

void loadIndex() {
  book.strings.push('\0');  // offset 0 means no string
  if (loadStored()) return;
  book.items.clear();
  book.anchors.clear();
  book.images.clear();
  book.strings.clear();
  book.strings.push('\0');
  book.title = book.author = book.language = book.cover = book.utf16 = 0;
  book.annotation = {};
  book.encoding[0] = '\0';
  scanFile();
  if (!book.items.size) cpm::fail(CPM_DAMAGED, "FB2 file has no text");
  saveIndex();
}

}  // namespace fb2
