#include "OpdsFilename.h"

#include <cctype>
#include <initializer_list>

#include "StringUtils.h"

namespace {

constexpr char EPUB_EXT[] = ".epub";
constexpr size_t EPUB_EXT_LEN = sizeof(EPUB_EXT) - 1;

bool equalsIgnoreCase(const std::string& a, const char* b) {
  size_t i = 0;
  for (; i < a.size() && b[i] != '\0'; ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
  }
  return i == a.size() && b[i] == '\0';
}

bool endsWithEpub(const std::string& name) {
  return name.size() >= EPUB_EXT_LEN && equalsIgnoreCase(name.substr(name.size() - EPUB_EXT_LEN), EPUB_EXT);
}

int hexValue(const char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// %XX escapes only; '+' stays literal (not form encoding).
std::string percentDecode(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] == '%' && i + 2 < in.size()) {
      const int hi = hexValue(in[i + 1]);
      const int lo = hexValue(in[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out += static_cast<char>((hi << 4) | lo);
        i += 2;
        continue;
      }
    }
    out += in[i];
  }
  return out;
}

void trim(std::string& s) {
  const size_t first = s.find_first_not_of(" \t");
  if (first == std::string::npos) {
    s.clear();
    return;
  }
  s = s.substr(first, s.find_last_not_of(" \t") - first + 1);
}

// Reads the filename* and filename parameters of a Content-Disposition value.
void parseDisposition(const std::string& value, std::string& extended, std::string& plain) {
  size_t pos = value.find(';');  // skip the disposition type
  while (pos != std::string::npos && pos < value.size()) {
    ++pos;
    const size_t eq = value.find('=', pos);
    if (eq == std::string::npos) return;
    std::string name = value.substr(pos, eq - pos);
    trim(name);
    size_t cur = eq + 1;
    while (cur < value.size() && (value[cur] == ' ' || value[cur] == '\t')) ++cur;
    std::string param;
    if (cur < value.size() && value[cur] == '"') {
      for (++cur; cur < value.size() && value[cur] != '"'; ++cur) {
        if (value[cur] == '\\' && cur + 1 < value.size()) ++cur;
        param += value[cur];
      }
      pos = value.find(';', cur);
    } else {
      pos = value.find(';', cur);
      param = value.substr(cur, pos == std::string::npos ? std::string::npos : pos - cur);
      trim(param);
    }
    if (equalsIgnoreCase(name, "filename*")) {
      // charset'language'value; the bytes are kept as-is (UTF-8 in practice).
      const size_t q1 = param.find('\'');
      const size_t q2 = q1 == std::string::npos ? std::string::npos : param.find('\'', q1 + 1);
      if (q2 != std::string::npos) extended = percentDecode(param.substr(q2 + 1));
    } else if (equalsIgnoreCase(name, "filename")) {
      plain = param;
    }
  }
}

// Drops any directory part a server put in the name.
std::string baseName(const std::string& name) {
  const size_t slash = name.find_last_of("/\\");
  return slash == std::string::npos ? name : name.substr(slash + 1);
}

std::string lastUrlSegment(const std::string& url) {
  size_t end = url.find_first_of("?#");
  if (end == std::string::npos) end = url.size();
  const size_t scheme = url.find("://");
  const size_t pathStart = scheme == std::string::npos ? 0 : url.find('/', scheme + 3);
  if (pathStart == std::string::npos || pathStart >= end) return "";
  const size_t slash = url.rfind('/', end - 1);
  return percentDecode(url.substr(slash + 1, end - slash - 1));
}

// Empty when nothing but spaces and dots remains, so the caller can fall back.
std::string finishName(const std::string& raw) {
  std::string stem = baseName(raw);
  if (endsWithEpub(stem)) stem.resize(stem.size() - EPUB_EXT_LEN);
  if (stem.find_first_not_of(" .") == std::string::npos) return "";
  return StringUtils::sanitizeFilename(stem) + EPUB_EXT;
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
  std::string extended;
  std::string plain;
  parseDisposition(contentDisposition, extended, plain);
  for (const std::string* candidate : {&extended, &plain}) {
    std::string name = finishName(*candidate);
    if (!name.empty()) return name;
  }
  const std::string segment = lastUrlSegment(url);
  return endsWithEpub(segment) ? finishName(segment) : std::string();
}
