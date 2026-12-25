#pragma once

#include <Encodings.h>
#include <Runtime.h>

// HTML of any quality to well-formed XHTML: the firmware's parser accepts nothing else.

namespace html {

struct Attribute {
  const char* name;
  const char* value;
  uint32_t nameLength;
  uint32_t valueLength;
};

struct Tag {
  const char* name;
  uint32_t nameLength;
  bool closing;
  uint32_t attributeCount;
  Attribute attributes[24];

  bool is(const char* expected) const;
  const Attribute* find(const char* attributeName) const;
};

// Parses the tag at `at` (a '<') and returns the position after it, or null if there is no tag there.
const char* parseTag(const char* at, const char* end, Tag& tag);

// Appends text with its entities and encoding resolved. A null encoding is UTF-8.
void decode(const char* text, size_t bytes, const cpm::Encoding* encoding, cpm::Text& out);

struct Options {
  const cpm::Encoding* encoding;
  // Positions that need an id, sorted; `position` is that of the first byte. The id is "p<position>".
  const uint32_t* anchors;
  size_t anchorCount;
  uint32_t position;
  // Fill `out` with the target, or leave it empty to drop the link or image.
  void (*link)(const Tag& tag, cpm::Text& out);
  void (*image)(const Tag& tag, cpm::Text& out);
};

// Writes the content of <body> with cpm::put().
void write(const char* begin, const char* end, const Options& options);

}  // namespace html
