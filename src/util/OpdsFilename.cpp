#include "OpdsFilename.h"

#include <strings.h>

#include <cstring>

#include "StringUtils.h"

namespace {

constexpr char EPUB_EXT[] = ".epub";
constexpr size_t EPUB_EXT_LEN = sizeof(EPUB_EXT) - 1;

bool hasEpubExt(const char* b, const char* e) {
  return static_cast<size_t>(e - b) >= EPUB_EXT_LEN && strncasecmp(e - EPUB_EXT_LEN, EPUB_EXT, EPUB_EXT_LEN) == 0;
}

int hexValue(const char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool isBlank(const char c) { return c == ' ' || c == '\t'; }

enum class Decode : uint8_t { None, Quoted, Percent };

// Decodes [b, e) and keeps only its last path part; "" when nothing but
// spaces and dots remains, or when `requireEpub` and the decoded name is not
// an EPUB, so the caller can fall back.
std::string finishName(const char* b, const char* e, const Decode decode, const bool requireEpub = false) {
  std::string name;
  for (const char* p = b; p < e; ++p) {
    char c = *p;
    if (decode == Decode::Quoted && c == '\\' && p + 1 < e) {
      c = *++p;
    } else if (decode == Decode::Percent && c == '%' && e - p > 2) {
      // %XX escapes only; '+' stays literal (not form encoding).
      const int hi = hexValue(p[1]);
      const int lo = hexValue(p[2]);
      if (hi >= 0 && lo >= 0) {
        c = static_cast<char>((hi << 4) | lo);
        p += 2;
      }
    }
    if (c == '/' || c == '\\') {
      name.clear();  // drop any directory part a server put in the name
    } else {
      name += c;
    }
  }
  if (hasEpubExt(name.data(), name.data() + name.size())) {
    name.resize(name.size() - EPUB_EXT_LEN);
  } else if (requireEpub) {
    return "";
  }
  if (strspn(name.c_str(), " .") == name.size()) return "";
  return StringUtils::sanitizeFilename(name) + EPUB_EXT;
}

}  // namespace

std::string opdsBookFilename(const std::string& author, const std::string& title, OpdsFilenameFormat format) {
  std::string base;
  switch (format) {
    case OpdsFilenameFormat::TitleAuthor:
      base = author.empty() ? title : title + " - " + author;
      break;
    case OpdsFilenameFormat::TitleOnly:
      base = title;
      break;
    case OpdsFilenameFormat::AuthorTitle:
    case OpdsFilenameFormat::ServerFilename:  // fallback until the response names the file
    default:
      base = author.empty() ? title : author + " - " + title;
      break;
  }
  // sanitizeFilename caps at 100 bytes and never returns empty (falls back to
  // "book"); ".epub" is appended after so the extension is never truncated —
  // identical treatment to the previous inline construction.
  return StringUtils::sanitizeFilename(base) + EPUB_EXT;
}

std::string opdsServerFilename(const std::string& contentDisposition, const std::string& url) {
  // Content-Disposition parameters: filename* (RFC 5987) wins over filename.
  const char* extB = nullptr;
  const char* extE = nullptr;
  const char* plainB = nullptr;
  const char* plainE = nullptr;
  bool plainQuoted = false;
  const char* end = contentDisposition.c_str() + contentDisposition.size();
  for (const char* p = strchr(contentDisposition.c_str(), ';'); p;) {  // skip the disposition type
    const char* name = p + 1;
    const char* eq = strchr(name, '=');
    if (!eq) break;
    while (isBlank(*name)) ++name;
    const char* nameEnd = eq;
    while (nameEnd > name && isBlank(nameEnd[-1])) --nameEnd;
    const char* v = eq + 1;
    while (isBlank(*v)) ++v;
    const char* vEnd;
    const bool quoted = *v == '"';
    if (quoted) {
      for (vEnd = ++v; *vEnd && *vEnd != '"'; ++vEnd) {
        if (*vEnd == '\\' && vEnd[1]) ++vEnd;
      }
      p = strchr(vEnd, ';');
    } else {
      p = strchr(v, ';');
      vEnd = p ? p : end;
      while (vEnd > v && isBlank(vEnd[-1])) --vEnd;
    }
    const size_t nameLen = nameEnd - name;
    if (nameLen == 9 && strncasecmp(name, "filename*", 9) == 0) {
      // charset'language'value; the bytes are kept as-is (UTF-8 in practice).
      const char* q1 = static_cast<const char*>(memchr(v, '\'', vEnd - v));
      const char* q2 = q1 ? static_cast<const char*>(memchr(q1 + 1, '\'', vEnd - q1 - 1)) : nullptr;
      if (q2) {
        extB = q2 + 1;
        extE = vEnd;
      }
    } else if (nameLen == 8 && strncasecmp(name, "filename", 8) == 0) {
      plainB = v;
      plainE = vEnd;
      plainQuoted = quoted;
    }
  }
  std::string name;
  if (extB) name = finishName(extB, extE, Decode::Percent);
  if (name.empty() && plainB) name = finishName(plainB, plainE, plainQuoted ? Decode::Quoted : Decode::None);
  if (!name.empty()) return name;

  // Else the URL's last path segment, when it names an EPUB.
  const char* u = url.c_str();
  const char* uEnd = u + strcspn(u, "?#");
  const char* scheme = strstr(u, "://");
  const char* path = scheme ? strchr(scheme + 3, '/') : u;
  if (!path || path >= uEnd) return "";
  const char* seg = uEnd;
  while (seg > u && seg[-1] != '/') --seg;
  return finishName(seg, uEnd, Decode::Percent, true);
}
