#include "AnchorTextOffset.h"

#include <HalStorage.h>
#include <Logging.h>
#include <XmlParserUtils.h>
#include <expat.h>

#include <cstring>

#include "Epub/VisibleTextUtils.h"

namespace {

constexpr int READ_SIZE = 1024;

struct Finder {
  XML_Parser parser;
  const char* anchor;
  uint32_t offset = 0;
  VisibleTextUtils::Scope scope{};
  bool anchorSeen = false;
  bool done = false;
};

void XMLCALL onStart(void* userData, const XML_Char* name, const XML_Char** atts) {
  auto& f = *static_cast<Finder*>(userData);
  f.scope.enterElement(name);
  if (!f.scope.inBody()) return;
  for (int i = 0; !f.anchorSeen && atts[i]; i += 2) {
    f.anchorSeen = strcmp(atts[i], "id") == 0 && strcmp(atts[i + 1], f.anchor) == 0;
  }
}

void XMLCALL onEnd(void* userData, const XML_Char* name) {
  auto& f = *static_cast<Finder*>(userData);
  f.scope.leaveElement(name);
}

void XMLCALL onText(void* userData, const XML_Char* text, const int len) {
  auto& f = *static_cast<Finder*>(userData);
  if (!f.scope.counts() || f.done) return;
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
  const auto value = VisibleTextUtils::entityText(text, len);
  if (!value.empty()) onText(userData, value.data(), static_cast<int>(value.size()));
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
  XML_SetSkipUndeclaredEntities(parser, XML_TRUE);

  while (!finder.done && file.available() > 0) {
    void* const buffer = XML_GetBuffer(parser, READ_SIZE);
    const int len = buffer ? static_cast<int>(file.read(buffer, READ_SIZE)) : 0;
    if (len <= 0 || XML_ParseBuffer(parser, len, file.available() == 0) != XML_STATUS_OK) break;
  }
  destroyXmlParser(parser);
  return finder.done ? std::optional<uint32_t>(finder.offset) : std::nullopt;
}
