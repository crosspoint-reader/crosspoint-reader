#pragma once

#include "IndicScripts.h"
#include "RtlMarks.h"

struct Utf8TextScan {
  bool rtl = false;
  bool indic = false;
  bool complexScript = false;  // text the shaper may rewrite: Indic, or Hebrew and Arabic with marks
  bool tokenPlanes = false;
};

// Byte-level prechecks shared by bidi resolution and complex-script layout.
inline Utf8TextScan utf8ScanText(const char* text) {
  Utf8TextScan scan;
  if (text == nullptr) return scan;
  for (const auto* p = reinterpret_cast<const unsigned char*>(text); *p; ++p) {
    if (*p >= 0xD6 && *p <= 0xDB) {
      scan.rtl = true;
      scan.complexScript = scan.complexScript || rtlmarks::startsMark(p);
    } else if (*p == 0xE0) {
      scan.indic = scan.indic || indic::startsIndic(p);
    } else if (*p == 0xF4 || (*p == 0xF3 && p[1] >= 0xB0)) {
      scan.tokenPlanes = true;
    }
  }
  scan.complexScript = scan.complexScript || scan.indic;
  return scan;
}
