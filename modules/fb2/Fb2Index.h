#pragma once

#include <Runtime.h>
#include <expat.h>

namespace fb2 {

// A chapter is a byte range of the source that holds complete elements, so it can be parsed alone.
struct Item {
  uint32_t start;
  uint32_t end;
  uint32_t id;     // offset in `strings`, 0 for none
  uint32_t title;  // offset in `strings`, 0 for none
  uint32_t level;  // section depth, 1 for a chapter
};

struct Anchor {
  uint32_t hash;
  uint32_t item;
};

enum ImageType : uint32_t { JPEG, PNG, GIF };

// Base64 text of a <binary> element.
struct Image {
  uint32_t id;
  uint32_t start;
  uint32_t end;
  ImageType type;
};

struct Index {
  char encoding[32];  // empty for UTF-8
  uint32_t utf16;     // 0, or the byte that starts the byte order mark
  uint32_t title;
  uint32_t author;
  uint32_t language;
  uint32_t cover;  // image id
  Item annotation;
  cpm::Vec<Item> items;
  cpm::Vec<Anchor> anchors;
  cpm::Vec<Image> images;
  cpm::Text strings;
};

extern Index book;

// Reads the index of an earlier open, or scans the file and stores one.
void loadIndex();

const char* text(uint32_t offset);
const Anchor* findAnchor(const char* id);
int findImage(const char* id);
uint32_t hashText(const char* text);

const char* attribute(const char** attributes, const char* name);  // ignores a namespace prefix
XML_Parser createParser();

}  // namespace fb2
