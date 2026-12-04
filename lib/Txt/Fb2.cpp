#include "Fb2.h"

#include <FsHelpers.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <XmlParserUtils.h>
#include <strings.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

#include "Fb2Encodings.h"

namespace {

// Single-byte encodings older FB2 files use (windows-1251 and KOI8-R are the common Russian ones); expat itself
// only knows UTF-8, UTF-16 and Latin-1.
bool encodingNameMatches(const char* names, const char* wanted) {
  const size_t n = strlen(wanted);
  for (const char* p = names; *p;) {
    const char* end = strchr(p, ' ');
    const size_t len = end ? static_cast<size_t>(end - p) : strlen(p);
    if (len == n && strncasecmp(p, wanted, n) == 0) return true;
    if (!end) break;
    p = end + 1;
  }
  return false;
}

int XMLCALL unknownEncoding(void*, const XML_Char* name, XML_Encoding* info) {
  for (const auto& enc : fb2enc::kEncodings) {
    if (!encodingNameMatches(enc.names, name)) continue;
    for (int i = 0; i < 128; ++i) info->map[i] = i;
    for (int i = 0; i < 128; ++i) info->map[0x80 + i] = enc.upper[i] != 0 ? enc.upper[i] : -1;
    info->data = nullptr;
    info->convert = nullptr;
    info->release = nullptr;
    return XML_STATUS_OK;
  }
  return XML_STATUS_ERROR;
}

constexpr int kMaxDepth = 64;
constexpr int kMaxSectionDepth = 32;
constexpr size_t kReadChunk = 4096;
constexpr size_t kSniffBytes = 2048;  // must not exceed kReadChunk
constexpr size_t kFlushSize = 4096;
constexpr uint32_t kChunkBytes = 24 * 1024;  // source bytes per chunk, rounded up to the next section start
constexpr size_t kMaxLinkIds = 8000;
constexpr const char* kIdFile = "/fb2ids.txt";
constexpr const char* kImageFile = "/fb2img.txt";  // "id<TAB>ext<TAB>offset<TAB>length" per picture
constexpr size_t kMaxImages = 4000;

// FB2 headings are centred.
constexpr const char* kHeadOpen[6] = {"<h1 style=\"text-align:center\">", "<h2 style=\"text-align:center\">",
                                      "<h3 style=\"text-align:center\">", "<h4 style=\"text-align:center\">",
                                      "<h5 style=\"text-align:center\">", "<h6 style=\"text-align:center\">"};
constexpr const char* kHeadClose[6] = {"</h1>", "</h2>", "</h3>", "</h4>", "</h5>", "</h6>"};

enum class Mode : uint8_t { Scan, Emit };

enum Kind : uint8_t {
  K_OTHER,
  K_DESCRIPTION,
  K_TITLE_INFO,
  K_CAPTURE,  // text goes to Parser::cap
  K_AUTHOR,
  K_COVERPAGE,
  K_ANNOTATION,
  K_BINARY,
  K_BODY,
  K_SECTION,
  K_TITLE,
  K_TEXT,  // element whose character data is book text
};

struct Frame {
  Kind kind;
  const char* close;
};

int base64Value(const char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+' || c == '-') return 62;
  if (c == '/' || c == '_') return 63;
  return -1;
}

std::string collapseSpace(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  bool pendingSpace = false;
  for (const char c : in) {
    if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
      pendingSpace = !out.empty();
    } else {
      if (pendingSpace) out.push_back(' ');
      pendingSpace = false;
      out.push_back(c);
    }
  }
  return out;
}

const char* attrValue(const char** atts, const char* key) {
  for (int i = 0; atts[i]; i += 2) {
    if (strcmp(atts[i], key) == 0) return atts[i + 1];
  }
  return nullptr;
}

// href, l:href and xlink:href all count.
const char* hrefValue(const char** atts) {
  for (int i = 0; atts[i]; i += 2) {
    if (strcmp(xmlLocalName(atts[i]), "href") == 0) return atts[i + 1];
  }
  return nullptr;
}

class Fb2Parser {
 public:
  Fb2Parser(const Mode mode, Print* out, const std::string* cachePath, Fb2::Info* info)
      : mode(mode), out(out), cachePath(cachePath), info(info) {}

  bool run(HalFile& src);

  void setTargetChunk(const int target) { targetChunk = target; }

  void writeHeader(const char* versionTag, const std::string& stem) {
    framing = true;
    put("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n");
    put(versionTag);
    put("\n<!DOCTYPE html>\n<html>\n<head><title>");
    putEscaped(stem.data(), stem.size());
    put("</title></head>\n<body>\n");
    framing = false;
  }

  void writeFooter() {
    framing = true;
    put("\n</body>\n</html>\n");
    framing = false;
    flush();
  }

  bool outputOk = true;

 private:
  const Mode mode;
  Print* const out;
  const std::string* const cachePath;
  Fb2::Info* const info;

  Frame stack[kMaxDepth];
  int depth = 0;
  int overflow = 0;  // elements opened beyond kMaxDepth

  bool inDescription = false;
  bool inTitleInfo = false;
  bool titleInfoSeen = false;
  bool inCoverpage = false;
  bool inAnnotation = false;
  std::string* sink = nullptr;  // redirects output while the annotation is buffered
  std::string annotationHtml;
  std::string seriesNumber;
  bool inBinary = false;
  int bodyDepth = 0;
  bool notesBody = false;
  int textDepth = 0;
  int sectionDepth = 0;
  int sectionCount = 0;
  std::string sectionAnchorNames[kMaxSectionDepth];
  bool inTitle = false;
  int titleParagraphs = 0;
  std::string titleText;

  std::string* cap = nullptr;
  std::string first, middle, last, nick;
  std::string coverId;

  HalFile coverFile;
  bool coverOpen = false;
  std::string coverTmpPath;
  uint32_t b64Acc = 0;
  int b64Bits = 0;
  uint8_t coverBuf[256];
  size_t coverBufLen = 0;
  size_t coverBytes = 0;

  std::string outBuf;

  XML_Parser xmlParser = nullptr;
  int chunk = 0;
  uint32_t chunkStart = 0;
  int targetChunk = -1;  // Emit: the one chunk to write; -1 writes everything
  bool framing = false;  // writing the HTML head/foot, which every chunk carries
  HalFile idFile;
  HalFile imageFile;
  bool imageFileOpen = false;
  std::string imageBuf;
  std::string binaryId;
  const char* binaryExt = nullptr;                        // set while inside a picture <binary> during a scan
  uint32_t binaryContent = 0;                             // byte offset where its base64 text starts
  std::unordered_map<std::string, std::string> imageExt;  // Emit: extension of each picture
  bool idFileOpen = false;
  std::string idBuf;
  std::unordered_map<std::string, uint16_t> idChunk;  // Emit: chunk holding each linkable id

  bool emitting() const { return mode == Mode::Emit && (framing || targetChunk < 0 || chunk == targetChunk); }

  void put(const char* s) {
    if (!emitting() || !s) return;
    (sink ? *sink : outBuf).append(s);
    maybeFlush();
  }

  void putEscaped(const char* s, const size_t len) {
    if (!emitting()) return;
    std::string& dst = sink ? *sink : outBuf;
    for (size_t i = 0; i < len; ++i) {
      const char c = s[i];
      switch (c) {
        case '&':
          dst.append("&amp;");
          break;
        case '<':
          dst.append("&lt;");
          break;
        case '>':
          dst.append("&gt;");
          break;
        case '"':
          dst.append("&quot;");
          break;
        default:
          if (static_cast<unsigned char>(c) >= 0x20 || c == '\n' || c == '\t') dst.push_back(c);
          break;
      }
    }
    maybeFlush();
  }

  void maybeFlush() {
    if (outBuf.size() >= kFlushSize) flush();
  }

  void flush() {
    if (outBuf.empty() || !out) return;
    const size_t written = out->write(reinterpret_cast<const uint8_t*>(outBuf.data()), outBuf.size());
    outputOk = outputOk && written == outBuf.size();
    outBuf.clear();
  }

  void push(const Kind kind, const char* close) {
    if (depth < kMaxDepth) {
      stack[depth++] = Frame{kind, close};
    } else {
      ++overflow;
    }
  }

  void startBody(const char* name, const char** atts);
  void startChunkIfDue();
  void openIdFile();
  void recordId(const char* id);
  void closeIdFile();
  void recordImage(uint32_t contentEnd);
  void loadIdMap();
  void writeLink(const char* href);
  void startDescription(const char* name, const char** atts);
  void startBinary(const char** atts);
  void endFrame(const Frame& f);
  void decodeBase64(const char* s, int len);
  void finishCover();
  void flushCoverBuf();
  static const char* coverExtension(const char* type, const char* id);

  static void XMLCALL onStart(void* ud, const XML_Char* name, const XML_Char** atts) {
    static_cast<Fb2Parser*>(ud)->start(name, atts);
  }
  static void XMLCALL onEnd(void* ud, const XML_Char*) { static_cast<Fb2Parser*>(ud)->end(); }
  static void XMLCALL onChars(void* ud, const XML_Char* s, int len) { static_cast<Fb2Parser*>(ud)->chars(s, len); }

  void start(const char* name, const char** atts);
  void end();
  void chars(const char* s, int len);
  void closeOpenFrames();
};

// A new chunk starts at the first section once the current one holds enough source bytes. Sections add no
// wrapper tags, so no element is open at that point and each chunk is well formed on its own.
void Fb2Parser::startChunkIfDue() {
  if (!xmlParser) return;
  const auto offset = static_cast<uint32_t>(XML_GetCurrentByteIndex(xmlParser));
  if (offset < chunkStart + kChunkBytes) return;
  ++chunk;
  chunkStart = offset;
  if (mode == Mode::Scan) {
    info->chunkStarts.push_back(offset);
  } else if (targetChunk >= 0 && chunk > targetChunk) {
    XML_StopParser(xmlParser, XML_FALSE);  // everything wanted has been written
  }
}

void Fb2Parser::openIdFile() {
  if (mode != Mode::Scan || !cachePath) return;
  idFileOpen = Storage.openFileForWrite("FB2", *cachePath + kIdFile, idFile);
  // Always created, even for a book without pictures: its presence marks a cache built with picture support.
  imageFileOpen = Storage.openFileForWrite("FB2", *cachePath + kImageFile, imageFile);
}

// Called as the </binary> tag starts: the base64 text runs from binaryContent up to there.
void Fb2Parser::recordImage(const uint32_t contentEnd) {
  if (!imageFileOpen || !binaryExt || binaryId.empty() || contentEnd <= binaryContent) return;
  imageBuf += binaryId;
  imageBuf.push_back('\t');
  imageBuf += binaryExt;
  imageBuf.push_back('\t');
  imageBuf += std::to_string(binaryContent);
  imageBuf.push_back('\t');
  imageBuf += std::to_string(contentEnd - binaryContent);
  imageBuf.push_back('\n');
  if (imageBuf.size() >= 2048) {
    imageFile.write(reinterpret_cast<const uint8_t*>(imageBuf.data()), imageBuf.size());
    imageBuf.clear();
  }
}

// One "chunk<TAB>id" line per linkable id, so later chunks can point links at the right file.
void Fb2Parser::recordId(const char* id) {
  if (!idFileOpen) return;
  idBuf += std::to_string(chunk);
  idBuf.push_back('\t');
  idBuf += id;
  idBuf.push_back('\n');
  if (idBuf.size() >= 2048) {
    idFile.write(reinterpret_cast<const uint8_t*>(idBuf.data()), idBuf.size());
    idBuf.clear();
  }
}

void Fb2Parser::closeIdFile() {
  if (imageFileOpen) {
    if (!imageBuf.empty()) imageFile.write(reinterpret_cast<const uint8_t*>(imageBuf.data()), imageBuf.size());
    imageFile.close();
    imageFileOpen = false;
  }
  if (!idFileOpen) return;
  if (!idBuf.empty()) idFile.write(reinterpret_cast<const uint8_t*>(idBuf.data()), idBuf.size());
  idFile.close();
  idFileOpen = false;
}

void Fb2Parser::loadIdMap() {
  if (mode != Mode::Emit || !cachePath) return;
  HalFile images;
  if (Storage.openFileForRead("FB2", *cachePath + kImageFile, images)) {
    char buf[512];
    std::string line;
    int n;
    while ((n = images.read(buf, sizeof(buf))) > 0) {
      for (int i = 0; i < n; ++i) {
        if (buf[i] != '\n') {
          line.push_back(buf[i]);
          continue;
        }
        const size_t firstTab = line.find('\t');
        const size_t secondTab = firstTab == std::string::npos ? firstTab : line.find('\t', firstTab + 1);
        if (secondTab != std::string::npos && imageExt.size() < kMaxImages) {
          imageExt.emplace(line.substr(0, firstTab), line.substr(firstTab + 1, secondTab - firstTab - 1));
        }
        line.clear();
      }
    }
    images.close();
  }
  HalFile f;
  if (!Storage.openFileForRead("FB2", *cachePath + kIdFile, f)) return;
  char buf[512];
  std::string line;
  int n;
  while ((n = f.read(buf, sizeof(buf))) > 0) {
    for (int i = 0; i < n; ++i) {
      if (buf[i] != '\n') {
        line.push_back(buf[i]);
        continue;
      }
      const size_t tab = line.find('\t');
      if (tab != std::string::npos && idChunk.size() < kMaxLinkIds) {
        idChunk.emplace(line.substr(tab + 1), static_cast<uint16_t>(atoi(line.c_str())));
      }
      line.clear();
    }
  }
  f.close();
}

// Internal links name an id; the reader needs the file that holds it when that is another chunk.
void Fb2Parser::writeLink(const char* href) {
  if (href[0] == '#') {
    const auto it = idChunk.find(href + 1);
    if (it != idChunk.end() && it->second != chunk) {
      put(Fb2::chunkHref(it->second).c_str());
    }
  }
  putEscaped(href, strlen(href));
}

void Fb2Parser::start(const char* name, const char** atts) {
  if (inBinary || overflow > 0) {
    push(K_OTHER, nullptr);
    return;
  }
  if (bodyDepth > 0 || inAnnotation) {
    startBody(name, atts);
  } else if (strcmp(name, "body") == 0) {
    ++bodyDepth;
    const char* bodyName = attrValue(atts, "name");
    notesBody = bodyName && strcmp(bodyName, "notes") == 0;
    push(K_BODY, nullptr);
  } else if (strcmp(name, "binary") == 0) {
    startBinary(atts);
  } else {
    startDescription(name, atts);
  }
}

void Fb2Parser::startDescription(const char* name, const char** atts) {
  if (strcmp(name, "description") == 0) {
    inDescription = true;
    push(K_DESCRIPTION, nullptr);
    return;
  }
  if (!inDescription) {
    push(K_OTHER, nullptr);
    return;
  }
  if (!inTitleInfo) {
    // The first <title-info> describes the book; <src-title-info> and <document-info> describe other things.
    if (strcmp(name, "title-info") == 0 && !titleInfoSeen) {
      inTitleInfo = true;
      titleInfoSeen = true;
      push(K_TITLE_INFO, nullptr);
    } else {
      push(K_OTHER, nullptr);
    }
    return;
  }
  if (strcmp(name, "book-title") == 0) {
    cap = &info->title;
    push(K_CAPTURE, nullptr);
  } else if (strcmp(name, "lang") == 0) {
    cap = &info->language;
    push(K_CAPTURE, nullptr);
  } else if (strcmp(name, "author") == 0) {
    first.clear();
    middle.clear();
    last.clear();
    nick.clear();
    push(K_AUTHOR, nullptr);
  } else if (strcmp(name, "first-name") == 0 || strcmp(name, "middle-name") == 0 || strcmp(name, "last-name") == 0 ||
             strcmp(name, "nickname") == 0) {
    cap = name[0] == 'f' ? &first : name[0] == 'm' ? &middle : name[0] == 'l' ? &last : &nick;
    push(K_CAPTURE, nullptr);
  } else if (strcmp(name, "sequence") == 0) {
    const char* seq = attrValue(atts, "name");
    if (seq && info->series.empty()) {
      info->series = seq;
      const char* number = attrValue(atts, "number");
      seriesNumber = number ? number : "";
    }
    push(K_OTHER, nullptr);
  } else if (strcmp(name, "annotation") == 0) {
    inAnnotation = true;
    sink = &annotationHtml;
    put("<div>");
    push(K_ANNOTATION, nullptr);
  } else if (strcmp(name, "coverpage") == 0) {
    inCoverpage = true;
    push(K_COVERPAGE, nullptr);
  } else if (inCoverpage && strcmp(name, "image") == 0) {
    const char* href = hrefValue(atts);
    if (href && coverId.empty()) coverId = href[0] == '#' ? href + 1 : href;
    push(K_OTHER, nullptr);
  } else {
    push(K_OTHER, nullptr);
  }
}

const char* Fb2Parser::coverExtension(const char* type, const char* id) {
  if (type && (strstr(type, "jpeg") || strstr(type, "jpg"))) return ".jpg";
  if (type && strstr(type, "png")) return ".png";
  const size_t n = id ? strlen(id) : 0;
  if (n > 4 && strcasecmp(id + n - 4, ".jpg") == 0) return ".jpg";
  if (n > 5 && strcasecmp(id + n - 5, ".jpeg") == 0) return ".jpg";
  if (n > 4 && strcasecmp(id + n - 4, ".png") == 0) return ".png";
  return nullptr;
}

void Fb2Parser::startBinary(const char** atts) {
  push(K_BINARY, nullptr);
  inBinary = true;
  if (mode != Mode::Scan || !cachePath) return;
  const char* id = attrValue(atts, "id");
  binaryExt = id ? coverExtension(attrValue(atts, "content-type"), id) : nullptr;
  if (binaryExt) {
    binaryId = id;
    binaryContent = static_cast<uint32_t>(XML_GetCurrentByteIndex(xmlParser) + XML_GetCurrentByteCount(xmlParser));
  }
  if (coverId.empty() || !info->coverPath.empty()) return;
  if (!id || coverId != id) return;
  const char* ext = coverExtension(attrValue(atts, "content-type"), id);
  if (!ext) return;
  const std::string path = *cachePath + "/cover" + ext;
  if (!Storage.openFileForWrite("FB2", path, coverFile)) {
    LOG_ERR("FB2", "Could not open cover for writing: %s", path.c_str());
    return;
  }
  coverOpen = true;
  coverTmpPath = path;
  b64Acc = 0;
  b64Bits = 0;
  coverBufLen = 0;
  coverBytes = 0;
}

void Fb2Parser::decodeBase64(const char* s, const int len) {
  for (int i = 0; i < len; ++i) {
    const int v = base64Value(s[i]);
    if (v < 0) continue;  // whitespace and '=' padding
    b64Acc = (b64Acc << 6) | static_cast<uint32_t>(v);
    b64Bits += 6;
    if (b64Bits >= 8) {
      b64Bits -= 8;
      coverBuf[coverBufLen++] = static_cast<uint8_t>((b64Acc >> b64Bits) & 0xFF);
      b64Acc &= (1u << b64Bits) - 1;
      if (coverBufLen == sizeof(coverBuf)) flushCoverBuf();
    }
  }
}

void Fb2Parser::flushCoverBuf() {
  if (coverBufLen == 0) return;
  if (coverFile.write(coverBuf, coverBufLen) != coverBufLen) {
    LOG_ERR("FB2", "Cover write failed");
    coverBytes = 0;
    coverOpen = false;
    coverFile.close();
    Storage.remove(coverTmpPath.c_str());
  } else {
    coverBytes += coverBufLen;
  }
  coverBufLen = 0;
}

void Fb2Parser::finishCover() {
  if (!coverOpen) return;
  flushCoverBuf();
  if (!coverOpen) return;  // write error already cleaned up
  coverFile.close();
  coverOpen = false;
  if (coverBytes > 0) {
    info->coverPath = coverTmpPath;
  } else {
    Storage.remove(coverTmpPath.c_str());
  }
}

void Fb2Parser::startBody(const char* name, const char** atts) {
  const char* idAttr = attrValue(atts, "id");

  if (strcmp(name, "section") == 0) {
    startChunkIfDue();
    if (idAttr && idAttr[0]) recordId(idAttr);
    ++sectionCount;
    std::string anchor = idAttr && idAttr[0] ? std::string(idAttr) : "s" + std::to_string(sectionCount);
    if (sectionDepth < kMaxSectionDepth) sectionAnchorNames[sectionDepth] = anchor;
    ++sectionDepth;
    put("<div id=\"");
    putEscaped(anchor.data(), anchor.size());
    put("\"></div>");
    push(K_SECTION, nullptr);
  } else if (strcmp(name, "title") == 0) {
    const int level = sectionDepth == 0 ? 0 : (sectionDepth < 5 ? sectionDepth : 5);
    inTitle = true;
    titleParagraphs = 0;
    titleText.clear();
    put(kHeadOpen[level]);
    push(K_TITLE, kHeadClose[level]);
  } else if (strcmp(name, "p") == 0) {
    if (inTitle) {
      if (titleParagraphs++ > 0) {
        put("<br />");
        titleText.push_back(' ');
      }
      ++textDepth;
      push(K_TEXT, nullptr);
    } else {
      if (idAttr && idAttr[0]) {
        recordId(idAttr);
        put("<p id=\"");
        putEscaped(idAttr, strlen(idAttr));
        put("\">");
      } else {
        put("<p>");
      }
      ++textDepth;
      push(K_TEXT, "</p>");
    }
  } else if (strcmp(name, "v") == 0) {
    put("<p style=\"text-indent:0;margin-left:1.5em\">");
    ++textDepth;
    push(K_TEXT, "</p>");
  } else if (strcmp(name, "subtitle") == 0) {
    put("<p style=\"text-align:center;font-weight:bold\">");
    ++textDepth;
    push(K_TEXT, "</p>");
  } else if (strcmp(name, "text-author") == 0) {
    put("<p style=\"text-align:right;font-style:italic\">");
    ++textDepth;
    push(K_TEXT, "</p>");
  } else if (strcmp(name, "epigraph") == 0) {
    put("<blockquote style=\"margin-left:2em;font-style:italic\">");
    push(K_OTHER, "</blockquote>");
  } else if (strcmp(name, "cite") == 0) {
    put("<blockquote style=\"margin-left:1.5em\">");
    push(K_OTHER, "</blockquote>");
  } else if (strcmp(name, "stanza") == 0) {
    put("<div style=\"margin-bottom:0.6em\">");
    push(K_OTHER, "</div>");
  } else if (strcmp(name, "poem") == 0 || strcmp(name, "annotation") == 0 || strcmp(name, "table") == 0) {
    put("<div>");
    push(K_OTHER, "</div>");
  } else if (strcmp(name, "emphasis") == 0) {
    put("<em>");
    push(K_OTHER, "</em>");
  } else if (strcmp(name, "strong") == 0) {
    put("<strong>");
    push(K_OTHER, "</strong>");
  } else if (strcmp(name, "strikethrough") == 0) {
    put("<s>");
    push(K_OTHER, "</s>");
  } else if (strcmp(name, "sub") == 0) {
    put("<sub>");
    push(K_OTHER, "</sub>");
  } else if (strcmp(name, "sup") == 0) {
    put("<sup>");
    push(K_OTHER, "</sup>");
  } else if (strcmp(name, "code") == 0) {
    put("<code>");
    push(K_OTHER, "</code>");
  } else if (strcmp(name, "style") == 0) {
    put("<span>");
    push(K_OTHER, "</span>");
  } else if (strcmp(name, "a") == 0) {
    const char* href = hrefValue(atts);
    if (href) {
      put("<a href=\"");
      writeLink(href);
      put("\">");
    } else {
      put("<a>");
    }
    push(K_OTHER, "</a>");
  } else if (strcmp(name, "empty-line") == 0) {
    put("<br />");
    push(K_OTHER, nullptr);
  } else if (strcmp(name, "tr") == 0) {
    put("<p>");
    push(K_OTHER, "</p>");
  } else if (strcmp(name, "td") == 0 || strcmp(name, "th") == 0) {
    ++textDepth;
    push(K_TEXT, " ");
  } else if (strcmp(name, "image") == 0) {
    // A picture in the text: the reader fetches it through Fb2::streamImage when the page needs it.
    const char* href = hrefValue(atts);
    if (href && bodyDepth > 0 && !inTitle) {
      const std::string id = href[0] == '#' ? href + 1 : href;
      const auto it = imageExt.find(id);
      if (it != imageExt.end()) {
        put("<img src=\"");
        put(Fb2::imagePrefix);
        putEscaped(id.data(), id.size());
        putEscaped(it->second.data(), it->second.size());
        put("\" alt=\"\" />");
      }
    }
    push(K_OTHER, nullptr);
  } else {
    push(K_OTHER, nullptr);  // nested body markup we do not render
  }
}

void Fb2Parser::end() {
  if (overflow > 0) {
    --overflow;
    return;
  }
  if (depth == 0) return;
  const Frame f = stack[--depth];
  endFrame(f);
}

void Fb2Parser::endFrame(const Frame& f) {
  switch (f.kind) {
    case K_DESCRIPTION:
      inDescription = false;
      // Title page ahead of the first section.
      if (mode == Mode::Emit && !info->title.empty()) {
        put(kHeadOpen[0]);
        putEscaped(info->title.data(), info->title.size());
        put("</h1>");
        if (!info->author.empty()) {
          put("<p style=\"text-align:center\">");
          putEscaped(info->author.data(), info->author.size());
          put("</p>");
        }
        if (!info->series.empty()) {
          put("<p style=\"text-align:center;font-style:italic\">");
          putEscaped(info->series.data(), info->series.size());
          if (!seriesNumber.empty()) {
            put(", #");
            putEscaped(seriesNumber.data(), seriesNumber.size());
          }
          put("</p>");
        }
        put(annotationHtml.c_str());
      }
      annotationHtml.clear();
      break;
    case K_ANNOTATION:
      put("</div>");
      sink = nullptr;
      inAnnotation = false;
      break;
    case K_TITLE_INFO:
      inTitleInfo = false;
      break;
    case K_CAPTURE:
      cap = nullptr;
      break;
    case K_AUTHOR: {
      std::string name;
      for (const std::string* part : {&first, &middle, &last}) {
        const std::string trimmed = collapseSpace(*part);
        if (trimmed.empty()) continue;
        if (!name.empty()) name.push_back(' ');
        name += trimmed;
      }
      if (name.empty()) name = collapseSpace(nick);
      if (!name.empty()) {
        if (!info->author.empty()) info->author += ", ";
        info->author += name;
      }
      break;
    }
    case K_COVERPAGE:
      inCoverpage = false;
      break;
    case K_BINARY:
      inBinary = false;
      if (mode == Mode::Scan && xmlParser) recordImage(static_cast<uint32_t>(XML_GetCurrentByteIndex(xmlParser)));
      binaryExt = nullptr;
      finishCover();
      break;
    case K_BODY:
      --bodyDepth;
      if (bodyDepth == 0) notesBody = false;
      break;
    case K_SECTION:
      --sectionDepth;
      break;
    case K_TITLE: {
      inTitle = false;
      if (mode == Mode::Scan && sectionDepth > 0 && !notesBody && sectionDepth <= kMaxSectionDepth) {
        std::string title = collapseSpace(titleText);
        if (!title.empty()) {
          info->toc.push_back(Fb2::TocItem{std::move(title), sectionAnchorNames[sectionDepth - 1],
                                           static_cast<uint8_t>(sectionDepth - 1), static_cast<uint16_t>(chunk)});
        }
      }
      break;
    }
    case K_TEXT:
      --textDepth;
      break;
    default:
      break;
  }
  put(f.close);
}

void Fb2Parser::chars(const char* s, const int len) {
  if (cap) {
    cap->append(s, len);
    return;
  }
  if (inBinary) {
    if (coverOpen) decodeBase64(s, len);
    return;
  }
  if ((bodyDepth == 0 && !inAnnotation) || textDepth == 0) return;
  if (mode == Mode::Scan) {
    if (inTitle) titleText.append(s, len);
    return;
  }
  putEscaped(s, len);
}

// A truncated or malformed file ends mid-element: close what is open so the HTML stays well formed.
void Fb2Parser::closeOpenFrames() {
  while (depth > 0) {
    const Frame f = stack[--depth];
    put(f.close);
    if (f.kind == K_BINARY) finishCover();
  }
}

bool Fb2Parser::run(HalFile& src) {
  // The first block decides the encoding, then it is fed to the parser ahead of the rest of the file.
  std::string head(kSniffBytes, '\0');
  const int headLen = src.read(head.data(), head.size());
  if (headLen < 0) {
    LOG_ERR("FB2", "Read error");
    return false;
  }
  const char* forcedEncoding = Fb2::sniffEncoding(reinterpret_cast<const uint8_t*>(head.data()), headLen);
  if (forcedEncoding) LOG_DBG("FB2", "Undeclared or wrong encoding, using %s", forcedEncoding);

  XML_Parser parser = XML_ParserCreate(forcedEncoding);
  if (!parser) {
    LOG_ERR("FB2", "Could not allocate XML parser");
    return false;
  }
  xmlParser = parser;
  openIdFile();
  loadIdMap();
  XML_SetUserData(parser, this);
  XML_SetElementHandler(parser, onStart, onEnd);
  XML_SetCharacterDataHandler(parser, onChars);
  XML_SetUnknownEncodingHandler(parser, unknownEncoding, nullptr);

  bool ok = true;
  bool firstBlock = true;
  for (;;) {
    void* buf = XML_GetBuffer(parser, kReadChunk);
    if (!buf) {
      LOG_ERR("FB2", "Could not allocate parse buffer");
      ok = false;
      break;
    }
    int n;
    if (firstBlock) {
      firstBlock = false;
      n = headLen;
      memcpy(buf, head.data(), n);
    } else {
      n = src.read(buf, kReadChunk);
    }
    if (n < 0) {
      LOG_ERR("FB2", "Read error");
      ok = false;
      break;
    }
    if (XML_ParseBuffer(parser, n, n == 0) == XML_STATUS_ERROR) {
      // An abort is the normal end of a chunk. Any other error keeps what was parsed: a book cut short by one
      // bad byte is still readable.
      if (XML_GetErrorCode(parser) != XML_ERROR_ABORTED) {
        LOG_ERR("FB2", "Parse error at line %lu: %s", static_cast<unsigned long>(XML_GetCurrentLineNumber(parser)),
                XML_ErrorString(XML_GetErrorCode(parser)));
      }
      break;
    }
    if (n == 0) break;
  }
  destroyXmlParser(parser);
  xmlParser = nullptr;
  closeOpenFrames();
  closeIdFile();
  flush();
  return ok;
}

}  // namespace

bool Fb2::scan(const std::string& filepath, const std::string& cachePath, Info& info) {
  HalFile src;
  if (!Storage.openFileForRead("FB2", filepath, src)) {
    LOG_ERR("FB2", "Failed to open %s", filepath.c_str());
    return false;
  }
  auto parser = makeUniqueNoThrow<Fb2Parser>(Mode::Scan, nullptr, &cachePath, &info);
  if (!parser) {
    LOG_ERR("FB2", "OOM: FB2 scan parser");
    return false;
  }
  info.chunkStarts.assign(1, 0);
  info.sourceSize = static_cast<uint32_t>(src.size());
  const bool ok = parser->run(src);
  src.close();
  info.title = collapseSpace(info.title);
  info.language = collapseSpace(info.language);
  return ok;
}

bool Fb2::streamHtml(const std::string& filepath, const std::string& cachePath, const char* versionTag, const int chunk,
                     Print& out) {
  HalFile src;
  if (!Storage.openFileForRead("FB2", filepath, src)) {
    LOG_ERR("FB2", "Failed to open %s", filepath.c_str());
    return false;
  }
  Info info;
  auto parser = makeUniqueNoThrow<Fb2Parser>(Mode::Emit, &out, &cachePath, &info);
  if (!parser) {
    LOG_ERR("FB2", "OOM: FB2 stream parser");
    return false;
  }
  parser->setTargetChunk(chunk);
  parser->writeHeader(versionTag, FsHelpers::getFileNameWithoutExtension(filepath));
  const bool ok = parser->run(src);
  parser->writeFooter();
  src.close();
  return ok && parser->outputOk;
}

bool Fb2::hasImageIndex(const std::string& cachePath) { return Storage.exists((cachePath + kImageFile).c_str()); }

bool Fb2::streamImage(const std::string& filepath, const std::string& cachePath, const std::string& href, Print& out,
                      const bool allowEarlyStop) {
  const std::string name = href.substr(strlen(imagePrefix));

  // Find the picture's byte range in the index.
  uint32_t offset = 0;
  uint32_t length = 0;
  bool found = false;
  {
    HalFile index;
    if (!Storage.openFileForRead("FB2", cachePath + kImageFile, index)) return false;
    char buf[512];
    std::string line;
    int n;
    while (!found && (n = index.read(buf, sizeof(buf))) > 0) {
      for (int i = 0; i < n && !found; ++i) {
        if (buf[i] != '\n') {
          line.push_back(buf[i]);
          continue;
        }
        const size_t t1 = line.find('\t');
        const size_t t2 = t1 == std::string::npos ? t1 : line.find('\t', t1 + 1);
        const size_t t3 = t2 == std::string::npos ? t2 : line.find('\t', t2 + 1);
        if (t3 != std::string::npos && name == line.substr(0, t1) + line.substr(t1 + 1, t2 - t1 - 1)) {
          offset = static_cast<uint32_t>(strtoul(line.c_str() + t2 + 1, nullptr, 10));
          length = static_cast<uint32_t>(strtoul(line.c_str() + t3 + 1, nullptr, 10));
          found = true;
        }
        line.clear();
      }
    }
    index.close();
  }
  if (!found || length == 0) return false;

  HalFile src;
  if (!Storage.openFileForRead("FB2", filepath, src)) return false;
  if (!src.seek(offset)) {
    src.close();
    return false;
  }

  // Decode the base64 text in blocks and hand the bytes to the sink.
  std::string in(1024, '\0');
  std::string decoded;
  decoded.reserve(800);
  uint32_t acc = 0;
  int bits = 0;
  uint32_t remaining = length;
  bool ok = true;
  const auto flush = [&]() {
    if (decoded.empty()) return true;
    const size_t written = out.write(reinterpret_cast<const uint8_t*>(decoded.data()), decoded.size());
    const bool all = written == decoded.size();
    decoded.clear();
    return all;
  };
  while (remaining > 0 && ok) {
    const int n = src.read(in.data(), remaining < in.size() ? remaining : in.size());
    if (n <= 0) {
      ok = false;
      break;
    }
    remaining -= static_cast<uint32_t>(n);
    for (int i = 0; i < n; ++i) {
      const int v = base64Value(in[i]);
      if (v < 0) continue;  // whitespace and '=' padding
      acc = (acc << 6) | static_cast<uint32_t>(v);
      bits += 6;
      if (bits >= 8) {
        bits -= 8;
        decoded.push_back(static_cast<char>((acc >> bits) & 0xFF));
        acc &= (1u << bits) - 1;
      }
    }
    if (decoded.size() >= 768 && !flush()) {
      src.close();
      return allowEarlyStop;  // the sink stopped taking bytes
    }
  }
  if (ok && !flush()) ok = allowEarlyStop;
  src.close();
  return ok;
}

std::string Fb2::chunkHref(const int chunk) { return "c" + std::to_string(chunk) + ".html"; }

int Fb2::parseChunkHref(const std::string& href) {
  int chunk = 0;
  char tail = 0;
  if (sscanf(href.c_str(), "c%d.htm%c", &chunk, &tail) == 2 && tail == 'l' && chunk >= 0) return chunk;
  return 0;
}

const char* Fb2::sniffEncoding(const uint8_t* data, const size_t len) {
  if (len >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF) return nullptr;  // UTF-8 BOM
  if (len >= 2 && ((data[0] == 0xFF && data[1] == 0xFE) || (data[0] == 0xFE && data[1] == 0xFF))) return nullptr;

  // A declaration naming anything but UTF-8 is trusted.
  const std::string prefix(reinterpret_cast<const char*>(data), len < 200 ? len : 200);
  const size_t decl = prefix.find("encoding=");
  if (decl != std::string::npos && decl + 9 < prefix.size()) {
    const char quote = prefix[decl + 9];
    const size_t end = prefix.find(quote, decl + 10);
    if (end != std::string::npos && (quote == '"' || quote == '\'')) {
      const std::string name = prefix.substr(decl + 10, end - decl - 10);
      if (strcasecmp(name.c_str(), "utf-8") != 0 && strcasecmp(name.c_str(), "utf8") != 0) return nullptr;
    }
  }

  // Valid UTF-8 (a sequence cut off by the end of the block counts as valid) keeps the declared encoding.
  size_t highBytes = 0;
  size_t cyrillicLower1251 = 0;  // 0xE0-0xFF is lower-case Cyrillic in windows-1251 ...
  size_t cyrillicLowerKoi = 0;   // ... and 0xC0-0xDF in KOI8-R
  size_t cyrillicAny = 0;
  bool validUtf8 = true;
  for (size_t i = 0; i < len;) {
    const uint8_t b = data[i];
    if (b < 0x80) {
      ++i;
      continue;
    }
    ++highBytes;
    const size_t follow = (b & 0xE0) == 0xC0 ? 1 : (b & 0xF0) == 0xE0 ? 2 : (b & 0xF8) == 0xF0 ? 3 : 0;
    bool sequenceOk = follow > 0;
    for (size_t k = 1; sequenceOk && k <= follow && i + k < len; ++k) sequenceOk = (data[i + k] & 0xC0) == 0x80;
    if (!sequenceOk) validUtf8 = false;
    if (b >= 0xC0) {
      ++cyrillicAny;
      if (b >= 0xE0) ++cyrillicLower1251;
      if (b < 0xE0) ++cyrillicLowerKoi;
    }
    i += sequenceOk ? follow + 1 : 1;
  }
  if (validUtf8 || highBytes == 0) return nullptr;

  if (cyrillicAny * 2 < highBytes) return "windows-1252";  // accented Latin text, not Cyrillic
  return cyrillicLowerKoi > cyrillicLower1251 ? "koi8-r" : "windows-1251";
}

std::string Fb2::findCachedCover(const std::string& cachePath) {
  for (const char* ext : {".jpg", ".png"}) {
    const std::string path = cachePath + "/cover" + ext;
    if (Storage.exists(path.c_str())) return path;
  }
  return "";
}
