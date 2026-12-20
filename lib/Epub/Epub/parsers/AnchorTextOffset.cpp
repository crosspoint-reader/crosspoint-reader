#include "AnchorTextOffset.h"

#include <HalStorage.h>
#include <Logging.h>
#include <Utf8.h>
#include <XmlParserUtils.h>
#include <expat.h>
#include <strings.h>

#include <cstring>

#include "Epub/VisibleTextUtils.h"
#include "Epub/htmlEntities.h"

namespace {

constexpr int READ_SIZE = 1024;

struct Finder {
  XML_Parser parser;
  const char* anchor;
  uint32_t offset = 0;
  uint16_t nonVisibleDepth = 0;
  bool insideBody = false;
  bool anchorSeen = false;
  bool done = false;
};

void XMLCALL onStart(void* userData, const XML_Char* name, const XML_Char** atts) {
  auto& f = *static_cast<Finder*>(userData);
  if (strcasecmp(name, "body") == 0) f.insideBody = true;
  if (!f.insideBody) return;
  if (f.nonVisibleDepth > 0 || VisibleTextUtils::isNonVisibleElement(name)) f.nonVisibleDepth++;
  for (int i = 0; !f.anchorSeen && atts[i]; i += 2) {
    f.anchorSeen = strcmp(atts[i], "id") == 0 && strcmp(atts[i + 1], f.anchor) == 0;
  }
}

void XMLCALL onEnd(void* userData, const XML_Char* name) {
  auto& f = *static_cast<Finder*>(userData);
  if (f.nonVisibleDepth > 0) f.nonVisibleDepth--;
  if (strcasecmp(name, "body") == 0) f.insideBody = false;
}

void XMLCALL onText(void* userData, const XML_Char* text, const int len) {
  auto& f = *static_cast<Finder*>(userData);
  if (!f.insideBody || f.nonVisibleDepth > 0 || f.done) return;
  const auto* ptr = reinterpret_cast<const unsigned char*>(text);
  const auto* const end = ptr + len;
  while (ptr < end) {
    // A page starts at its first drawn character, so skipped text would resolve to the page before.
    const uint32_t cp = utf8NextCodepoint(&ptr);
    const bool drawn = cp != ' ' && cp != '\t' && cp != '\r' && cp != '\n' && cp != 0xFEFF;
    if (f.anchorSeen && drawn) {
      f.done = true;
      XML_StopParser(f.parser, XML_FALSE);
      return;
    }
    f.offset++;
  }
}

void XMLCALL onDefault(void* userData, const XML_Char* text, const int len) {
  if (len < 3 || text[0] != '&' || text[len - 1] != ';') return;
  const char* value = lookupHtmlEntity(text, static_cast<size_t>(len));
  onText(userData, value ? value : text, value ? static_cast<int>(strlen(value)) : len);
}

}  // namespace

std::optional<uint32_t> findAnchorTextOffset(const std::string& htmlPath, const std::string& anchor) {
  HalFile file;
  if (!Storage.openFileForRead("ATO", htmlPath, file)) return std::nullopt;

  XML_Parser parser = XML_ParserCreate(nullptr);
  if (!parser) {
    LOG_ERR("ATO", "OOM: XML parser");
    return std::nullopt;
  }
  Finder finder{parser, anchor.c_str()};
  XML_SetUserData(parser, &finder);
  XML_SetElementHandler(parser, onStart, onEnd);
  XML_SetCharacterDataHandler(parser, onText);
  XML_SetDefaultHandlerExpand(parser, onDefault);

  while (!finder.done && file.available() > 0) {
    void* const buffer = XML_GetBuffer(parser, READ_SIZE);
    const int len = buffer ? static_cast<int>(file.read(buffer, READ_SIZE)) : 0;
    if (len <= 0 || XML_ParseBuffer(parser, len, file.available() == 0) != XML_STATUS_OK) break;
  }
  destroyXmlParser(parser);
  return finder.done ? std::optional<uint32_t>(finder.offset) : std::nullopt;
}
