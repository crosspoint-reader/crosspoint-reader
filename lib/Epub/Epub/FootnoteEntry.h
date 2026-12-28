#pragma once

#include <cstdint>
#include <cstring>

#define FOOTNOTE_NUMBER_LEN 32
#define FOOTNOTE_HREF_LEN 256
// ponytail: bumped from 96 to 256; calibre-generated EPUBs with long filenames
// and URL-encoded characters routinely exceed 96 chars (e.g.
// "Author-Title_split_NNN.html#_ftnN" encoded is ~150 chars).

struct FootnoteEntry {
  char number[FOOTNOTE_NUMBER_LEN];
  char href[FOOTNOTE_HREF_LEN];
  // Only used during layout, not stored.
  int16_t y = 0;           // top of the line where the reference starts
  uint16_t reference = 0;  // the <a> element, to complete an entry added before its link was closed

  FootnoteEntry() {
    number[0] = '\0';
    href[0] = '\0';
  }
};
