#include "Utf8.h"

#include <cstring>

#include "Utf8ComposeTable.h"

namespace {
// Look up canonical composition, including algorithmic Hangul LV / LVT pairs.
uint32_t utf8ComposePair(const uint32_t base, const uint32_t mark) {
  if (base >= 0x1100 && base <= 0x1112 && mark >= 0x1161 && mark <= 0x1175) {
    return 0xAC00 + (base - 0x1100) * 588 + (mark - 0x1161) * 28;
  }
  if (base >= 0xAC00 && base <= 0xD7A3 && (base - 0xAC00) % 28 == 0 && mark >= 0x11A8 && mark <= 0x11C2) {
    return base + mark - 0x11A7;
  }
  if (!utf8IsCombiningMark(mark) || base > 0xFFFF || mark > 0xFFFF) return 0;
  int lo = 0;
  int hi = kUtf8ComposeTableSize - 1;
  while (lo <= hi) {
    const int mid = (lo + hi) / 2;
    const Utf8ComposeEntry& e = kUtf8ComposeTable[mid];
    if (e.base < base || (e.base == base && e.mark < mark)) {
      lo = mid + 1;
    } else if (e.base > base || (e.base == base && e.mark > mark)) {
      hi = mid - 1;
    } else {
      return e.composed;
    }
  }
  return 0;
}
}  // namespace

uint32_t utf8DecomposedBase(const uint32_t cp) {
  if (cp < 0x00C0) return 0;  // no precomposed Latin letter below this
  for (const auto& e : kUtf8ComposeTable) {
    if (e.composed == cp) return e.base;
  }
  return 0;
}

std::string utf8ComposeNfc(const std::string& in, bool (*onAbsorbed)(uint32_t, void*), void* context) {
  // Fast path: NFC composition can only change text that contains a combining
  // diacritical mark U+0300-036F (UTF-8 lead byte 0xCC or 0xCD) or conjoining
  // Hangul jamo U+1100-11FF (E1 84..87). Plain ASCII and already-precomposed
  // (NFC) text -- the vast majority of words -- have neither, so return them
  // untouched without walking codepoints or allocating. Matching the jamo block
  // on both bytes keeps unrelated U+1xxx scripts (Georgian, Cherokee) on the
  // fast path.
  bool maybeHasMarks = false;
  for (size_t i = 0; i < in.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(in[i]);
    if (c == 0xCC || c == 0xCD) {
      maybeHasMarks = true;
      break;
    }
    if (c == 0xE1 && i + 1 < in.size()) {
      const unsigned char next = static_cast<unsigned char>(in[i + 1]);
      if (next >= 0x84 && next <= 0x87) {
        maybeHasMarks = true;
        break;
      }
    }
  }
  if (!maybeHasMarks) return in;

  std::string out;
  out.reserve(in.size());
  const unsigned char* p = reinterpret_cast<const unsigned char*>(in.c_str());
  uint32_t base = 0;
  bool haveBase = false;
  uint32_t sourceOffset = 0;
  while (*p) {
    const uint32_t cp = utf8NextCodepoint(&p);
    if (cp == 0) break;
    const uint32_t currentOffset = sourceOffset++;
    const uint32_t composed = haveBase ? utf8ComposePair(base, cp) : 0;
    if (composed) {
      if (onAbsorbed && !onAbsorbed(currentOffset, context)) return {};
      base = composed;  // keep accumulating marks or trailing jamo
      continue;
    }
    if (utf8IsCombiningMark(cp)) {
      // No composition: flush the pending base, then emit the mark unchanged.
      if (haveBase) {
        utf8AppendCodepoint(base, out);
        haveBase = false;
      }
      utf8AppendCodepoint(cp, out);
    } else {
      if (haveBase) {
        utf8AppendCodepoint(base, out);
      }
      base = cp;
      haveBase = true;
    }
  }
  if (haveBase) utf8AppendCodepoint(base, out);
  return out;
}

void utf8ComposeNfcInPlace(char* buffer) {
  const auto* read = reinterpret_cast<const unsigned char*>(buffer);
  char* write = buffer;
  char* baseStart = buffer;
  uint32_t base = 0;
  while (*read) {
    const auto* start = read;
    const uint32_t cp = utf8NextCodepoint(&read);
    const uint32_t composed = utf8ComposePair(base, cp);
    if (composed) {
      // All supported compositions are BMP codepoints and fit within the
      // consumed pair's bytes, so rewriting the base cannot overtake read.
      write = baseStart;
      if (composed < 0x800) {
        *write++ = static_cast<char>(0xC0 | (composed >> 6));
      } else {
        *write++ = static_cast<char>(0xE0 | (composed >> 12));
        *write++ = static_cast<char>(0x80 | ((composed >> 6) & 0x3F));
      }
      *write++ = static_cast<char>(0x80 | (composed & 0x3F));
      base = composed;
    } else {
      baseStart = write;
      const size_t length = read - start;
      // Preserve uncomposed bytes, including malformed UTF-8: replacement
      // characters could expand the buffer. Earlier compositions may overlap.
      memmove(write, start, length);
      write += length;
      base = utf8IsCombiningMark(cp) ? 0 : cp;
    }
  }
  *write = '\0';
}

uint32_t utf8NextCodepoint(const unsigned char** string) {
  if (**string == 0) {
    return 0;
  }

  const unsigned char lead = **string;
  const int bytes = static_cast<int>(utf8CharLength(lead));
  const uint8_t* chr = *string;

  // Invalid lead byte (stray continuation byte 0x80-0xBF, or 0xFE/0xFF)
  if (bytes == 1 && lead >= 0x80) {
    (*string)++;
    return REPLACEMENT_GLYPH;
  }

  if (bytes == 1) {
    (*string)++;
    return chr[0];
  }

  // Validate continuation bytes before consuming them
  for (int i = 1; i < bytes; i++) {
    if ((chr[i] & 0xC0) != 0x80) {
      // Missing or invalid continuation byte — skip all bytes consumed so far
      *string += i;
      return REPLACEMENT_GLYPH;
    }
  }

  uint32_t cp = chr[0] & ((1 << (7 - bytes)) - 1);  // mask header bits

  for (int i = 1; i < bytes; i++) {
    cp = (cp << 6) | (chr[i] & 0x3F);
  }

  // Reject overlong encodings, surrogates, and out-of-range values
  const bool overlong = (bytes == 2 && cp < 0x80) || (bytes == 3 && cp < 0x800) || (bytes == 4 && cp < 0x10000);
  const bool surrogate = (cp >= 0xD800 && cp <= 0xDFFF);
  if (overlong || surrogate || cp > 0x10FFFF) {
    (*string)++;
    return REPLACEMENT_GLYPH;
  }

  *string += bytes;

  return cp;
}

int utf8EncodeCodepoint(uint32_t cp, char out[5]) {
  int n = 0;
  if (cp < 0x80) {
    out[n++] = static_cast<char>(cp);
  } else if (cp < 0x800) {
    out[n++] = static_cast<char>(0xC0 | (cp >> 6));
    out[n++] = static_cast<char>(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out[n++] = static_cast<char>(0xE0 | (cp >> 12));
    out[n++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out[n++] = static_cast<char>(0x80 | (cp & 0x3F));
  } else {
    out[n++] = static_cast<char>(0xF0 | (cp >> 18));
    out[n++] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    out[n++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out[n++] = static_cast<char>(0x80 | (cp & 0x3F));
  }
  out[n] = '\0';
  return n;
}

void utf8AppendCodepoint(uint32_t cp, std::string& out) {
  char buf[5];
  const int n = utf8EncodeCodepoint(cp, buf);
  out.append(buf, static_cast<size_t>(n));
}

int utf8SafeTruncateBuffer(const char* buf, int len) {
  if (len <= 0) return 0;

  // Walk back past continuation bytes (10xxxxxx) to find the lead byte
  int leadPos = len - 1;
  while (leadPos > 0 && (static_cast<uint8_t>(buf[leadPos]) & 0xC0) == 0x80) {
    leadPos--;
  }

  // Determine expected length of the sequence starting at leadPos
  int expectedLen = static_cast<int>(utf8CharLength(static_cast<unsigned char>(buf[leadPos])));
  int actualLen = len - leadPos;

  if (actualLen < expectedLen && leadPos > 0) {
    // Incomplete UTF-8 sequence at the end — exclude it
    return leadPos;
  }
  return len;
}

size_t utf8RemoveLastChar(std::string& str) {
  if (str.empty()) return 0;
  size_t pos = str.size() - 1;
  while (pos > 0 && (static_cast<unsigned char>(str[pos]) & 0xC0) == 0x80) {
    --pos;
  }
  str.resize(pos);
  return pos;
}
