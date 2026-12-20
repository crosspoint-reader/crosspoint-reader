#include "ChapterXPathResolver.h"

#include <Epub/VisibleTextUtils.h>
#include <Logging.h>
#include <Print.h>
#include <Utf8.h>
#include <XmlParserUtils.h>
#include <expat.h>
#include <strings.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {
std::string stripPrefix(const XML_Char* name) {
  if (!name) {
    return "";
  }

  const char* local = std::strrchr(name, ':');
  return local ? std::string(local + 1) : std::string(name);
}

struct NameCounter {
  std::string name;
  int count;
};

// Mirrors crengine's IsEmptySpace(): only these four count as empty space.
bool isWhitespaceOnly(const XML_Char* data, const int len) {
  for (int i = 0; i < len; i++) {
    const char c = data[i];
    if (c != ' ' && c != '\r' && c != '\n' && c != '\t') {
      return false;
    }
  }
  return true;
}

struct ParentState {
  std::vector<NameCounter> children;

  int nextIndex(const std::string& name) {
    for (auto& child : children) {
      if (child.name == name) {
        child.count++;
        return child.count;
      }
    }

    children.push_back({name, 1});
    return 1;
  }
};

struct PathSegment {
  std::string name;
  int index;
};

std::string buildParagraphXPath(const int spineIndex, const std::vector<PathSegment>& path, const int textNodeIndex,
                                const size_t charOffset) {
  std::string xpath = "/body/DocFragment[" + std::to_string(spineIndex + 1) + "]/body";
  for (const auto& segment : path) {
    xpath += "/" + segment.name + "[" + std::to_string(segment.index) + "]";
  }
  if (textNodeIndex > 0) {
    xpath += "/text()[" + std::to_string(textNodeIndex) + "]." + std::to_string(charOffset);
  }
  return xpath;
}

class ParagraphTextCounter final : public Print {
 public:
  ParagraphTextCounter() {
    parser = XML_ParserCreate(nullptr);
    if (!parser) {
      LOG_ERR("KOX", "Failed to create XML parser");
      return;
    }

    XML_SetUserData(parser, this);
    XML_SetElementHandler(parser, &ParagraphTextCounter::startElement, &ParagraphTextCounter::endElement);
    XML_SetCharacterDataHandler(parser, &ParagraphTextCounter::characterData);
    XML_SetDefaultHandlerExpand(parser, &ParagraphTextCounter::defaultData);
  }

  ~ParagraphTextCounter() override { destroyXmlParser(parser); }

  bool ok() const { return parser != nullptr && parseOk; }

  bool finish() {
    if (!parser || !parseOk || stopped) {
      return parseOk;
    }

    if (XML_Parse(parser, "", 0, XML_TRUE) == XML_STATUS_ERROR) {
      LOG_ERR("KOX", "Final XML parse error: %s", XML_ErrorString(XML_GetErrorCode(parser)));
      parseOk = false;
    }
    return parseOk;
  }

  size_t write(uint8_t c) override { return write(&c, 1); }

  size_t write(const uint8_t* buffer, size_t size) override {
    if (!parser || !parseOk || stopped) {
      return size;
    }

    if (XML_Parse(parser, reinterpret_cast<const char*>(buffer), static_cast<int>(size), XML_FALSE) != XML_STATUS_OK) {
      const enum XML_Error error = XML_GetErrorCode(parser);
      if (error != XML_ERROR_ABORTED) {
        LOG_ERR("KOX", "XML parse error: %s", XML_ErrorString(error));
        parseOk = false;
      }
    }

    return size;
  }

  // Visible codepoints up to the end of the last non-whitespace run. Trailing formatting
  // whitespace is excluded so a 100% target still resolves inside real text.
  size_t totalVisibleChars() const { return lastTextEndChars; }

 private:
  static void XMLCALL startElement(void* userData, const XML_Char* name, const XML_Char**) {
    static_cast<ParagraphTextCounter*>(userData)->scope.enterElement(name);
  }

  static void XMLCALL endElement(void* userData, const XML_Char* name) {
    static_cast<ParagraphTextCounter*>(userData)->scope.leaveElement(name);
  }

  static void XMLCALL characterData(void* userData, const XML_Char* data, const int len) {
    auto* self = static_cast<ParagraphTextCounter*>(userData);
    self->onCharacterData(data, len);
  }

  static void XMLCALL defaultData(void* userData, const XML_Char* data, const int len) {
    const auto text = VisibleTextUtils::entityText(data, len);
    if (!text.empty()) characterData(userData, text.data(), static_cast<int>(text.size()));
  }

  void onCharacterData(const XML_Char* data, const int len) {
    if (!scope.counts() || len <= 0) {
      return;
    }

    visibleChars += VisibleTextUtils::countCodepoints(data, len);
    if (!isWhitespaceOnly(data, len)) {
      // Trailing whitespace inside this run is single-byte, so bytes equal codepoints here.
      int trailing = 0;
      while (trailing < len && isWhitespaceOnly(data + len - 1 - trailing, 1)) {
        trailing++;
      }
      lastTextEndChars = visibleChars - static_cast<size_t>(trailing);
    }
  }

 private:
  XML_Parser parser = nullptr;
  bool parseOk = true;
  bool stopped = false;
  VisibleTextUtils::Scope scope;
  size_t visibleChars = 0;
  size_t lastTextEndChars = 0;
};

class XPathParagraphResolver final : public Print {
 public:
  explicit XPathParagraphResolver(const int targetParagraph) : targetParagraph(targetParagraph) {
    parser = XML_ParserCreate(nullptr);
    if (!parser) {
      LOG_ERR("KOX", "Failed to create XML parser");
      return;
    }

    XML_SetUserData(parser, this);
    XML_SetElementHandler(parser, &XPathParagraphResolver::startElement, &XPathParagraphResolver::endElement);
  }

  ~XPathParagraphResolver() override { destroyXmlParser(parser); }

  bool ok() const { return parser != nullptr && parseOk; }

  bool finish() {
    if (!parser || !parseOk || stopped) {
      return parseOk;
    }

    if (XML_Parse(parser, "", 0, XML_TRUE) == XML_STATUS_ERROR) {
      LOG_ERR("KOX", "Final XML parse error: %s", XML_ErrorString(XML_GetErrorCode(parser)));
      parseOk = false;
    }
    return parseOk;
  }

  bool hasMatch() const { return !xpath.empty(); }
  const std::string& getXPath() const { return xpath; }

  size_t write(uint8_t c) override { return write(&c, 1); }

  // A short write after the match asks the zip reader to stop inflating the rest of the chapter.
  size_t write(const uint8_t* buffer, size_t size) override {
    if (stopped) {
      return 0;
    }
    if (!parser || !parseOk) {
      return size;
    }

    if (XML_Parse(parser, reinterpret_cast<const char*>(buffer), static_cast<int>(size), XML_FALSE) != XML_STATUS_OK) {
      const enum XML_Error error = XML_GetErrorCode(parser);
      if (error != XML_ERROR_ABORTED) {
        LOG_ERR("KOX", "XML parse error: %s", XML_ErrorString(error));
        parseOk = false;
      }
    }

    return stopped ? 0 : size;
  }

  int spineIndex = 0;

 private:
  static void XMLCALL startElement(void* userData, const XML_Char* name, const XML_Char**) {
    auto* self = static_cast<XPathParagraphResolver*>(userData);
    self->onStartElement(name);
  }

  static void XMLCALL endElement(void* userData, const XML_Char* name) {
    auto* self = static_cast<XPathParagraphResolver*>(userData);
    self->onEndElement(name);
  }

  void onStartElement(const XML_Char* rawName) {
    const std::string name = stripPrefix(rawName);

    if (!insideBody) {
      if (name == "body") {
        insideBody = true;
        bodyDepth = depth;
        parentStates.emplace_back();
      }
      depth++;
      return;
    }

    const int siblingIndex = parentStates.back().nextIndex(name);
    path.push_back({name, siblingIndex});
    parentStates.emplace_back();

    // Count both <p> and <li> as paragraph-like positions, matching how the section
    // layout tracks them (xpathParagraphIndex and xpathListItemIndex). This ensures
    // KOReader progress in list items maps to the correct XPath.
    if (name == "p") {
      paragraphCount++;
    } else if (name == "li") {
      paragraphCount++;
    }
    if (paragraphCount == targetParagraph) {
      xpath = buildParagraphXPath(spineIndex, path, 0, 0);
      stopped = true;
      XML_StopParser(parser, XML_FALSE);
    }

    depth++;
  }

  void onEndElement(const XML_Char* rawName) {
    const std::string name = stripPrefix(rawName);

    depth--;
    if (!insideBody) {
      return;
    }

    if (depth == bodyDepth && name == "body") {
      insideBody = false;
      parentStates.clear();
      path.clear();
      return;
    }

    if (!path.empty()) {
      path.pop_back();
    }
    if (!parentStates.empty()) {
      parentStates.pop_back();
    }
  }

  XML_Parser parser = nullptr;
  const int targetParagraph;
  bool parseOk = true;
  bool insideBody = false;
  bool stopped = false;
  int depth = 0;
  int bodyDepth = -1;
  int paragraphCount = 0;
  std::vector<ParentState> parentStates;
  std::vector<PathSegment> path;
  std::string xpath;
};

// Walks body markup the way KOReader indexes it: element paths with per-name sibling indices,
// and text()[N] numbering only non-empty runs, which elements, comments, PIs and CDATA split.
// Visible offsets follow VisibleTextUtils::Scope, so they match the page LUT.
class XhtmlPathWalker : public Print {
 public:
  XhtmlPathWalker() {
    parser = XML_ParserCreate(nullptr);
    if (!parser) {
      LOG_ERR("KOX", "Failed to create XML parser");
      return;
    }

    XML_SetUserData(parser, this);
    XML_SetElementHandler(parser, &XhtmlPathWalker::startElement, &XhtmlPathWalker::endElement);
    XML_SetCharacterDataHandler(parser, &XhtmlPathWalker::characterData);
    XML_SetDefaultHandlerExpand(parser, &XhtmlPathWalker::defaultData);
    XML_SetCommentHandler(parser, &XhtmlPathWalker::comment);
    XML_SetProcessingInstructionHandler(parser, &XhtmlPathWalker::processingInstruction);
    XML_SetCdataSectionHandler(parser, &XhtmlPathWalker::cdataBoundary, &XhtmlPathWalker::cdataBoundary);
  }

  ~XhtmlPathWalker() override { destroyXmlParser(parser); }

  bool ok() const { return parser != nullptr && parseOk; }

  bool finish() {
    if (!parser || !parseOk || stopped) {
      return parseOk;
    }

    if (XML_Parse(parser, "", 0, XML_TRUE) == XML_STATUS_ERROR) {
      LOG_ERR("KOX", "Final XML parse error: %s", XML_ErrorString(XML_GetErrorCode(parser)));
      parseOk = false;
    }
    return parseOk;
  }

  size_t write(uint8_t c) override { return write(&c, 1); }

  // A short write after the match asks the zip reader to stop inflating the rest of the chapter.
  size_t write(const uint8_t* buffer, size_t size) override {
    if (stopped) {
      return 0;
    }
    if (!parser || !parseOk) {
      return size;
    }

    if (XML_Parse(parser, reinterpret_cast<const char*>(buffer), static_cast<int>(size), XML_FALSE) != XML_STATUS_OK) {
      const enum XML_Error error = XML_GetErrorCode(parser);
      if (error != XML_ERROR_ABORTED) {
        LOG_ERR("KOX", "XML parse error: %s", XML_ErrorString(error));
        parseOk = false;
      }
    }

    return stopped ? 0 : size;
  }

 protected:
  // The body or an element in it opened; path already includes it (empty for the body).
  virtual void onEnter(const XML_Char* /*rawName*/, const XML_Char** /*atts*/) {}
  // The body or an element in it is about to close; path still includes it.
  virtual void onLeave() {}
  // A visible run of `count` codepoints in the current text node, starting at visibleChars.
  virtual void onText(const XML_Char* data, int len, size_t count) = 0;

  void stop() {
    stopped = true;
    XML_StopParser(parser, XML_FALSE);
  }

  VisibleTextUtils::Scope scope;
  std::vector<PathSegment> path;
  std::vector<int> textNodeIndexStack;  // text()[N] of the current node, per open element
  size_t visibleChars = 0;
  size_t textNodeStartChars = 0;

 private:
  static void XMLCALL startElement(void* userData, const XML_Char* name, const XML_Char** atts) {
    static_cast<XhtmlPathWalker*>(userData)->onStartElement(name, atts);
  }

  static void XMLCALL endElement(void* userData, const XML_Char* name) {
    static_cast<XhtmlPathWalker*>(userData)->onEndElement(name);
  }

  static void XMLCALL characterData(void* userData, const XML_Char* data, const int len) {
    static_cast<XhtmlPathWalker*>(userData)->onCharacterData(data, len);
  }

  static void XMLCALL defaultData(void* userData, const XML_Char* data, const int len) {
    const auto text = VisibleTextUtils::entityText(data, len);
    if (!text.empty()) characterData(userData, text.data(), static_cast<int>(text.size()));
  }

  static void XMLCALL comment(void* userData, const XML_Char*) {
    static_cast<XhtmlPathWalker*>(userData)->onMarkupBoundary();
  }

  static void XMLCALL processingInstruction(void* userData, const XML_Char*, const XML_Char*) {
    static_cast<XhtmlPathWalker*>(userData)->onMarkupBoundary();
  }

  static void XMLCALL cdataBoundary(void* userData) { static_cast<XhtmlPathWalker*>(userData)->onMarkupBoundary(); }

  void onStartElement(const XML_Char* rawName, const XML_Char** atts) {
    const bool wasInBody = scope.inBody();
    scope.enterElement(rawName);
    if (!wasInBody) {
      if (scope.inBody()) {
        parentStates.emplace_back();
        textNodeIndexStack.push_back(0);
        onEnter(rawName, atts);
      }
      return;
    }

    const std::string name = stripPrefix(rawName);
    pendingTextNode = true;
    const int siblingIndex = parentStates.back().nextIndex(name);
    path.push_back({name, siblingIndex});
    parentStates.emplace_back();
    textNodeIndexStack.push_back(0);
    onEnter(rawName, atts);
  }

  void onEndElement(const XML_Char* rawName) {
    const bool wasInBody = scope.inBody();
    if (wasInBody && !stopped) onLeave();
    scope.leaveElement(rawName);
    if (!wasInBody) {
      return;
    }

    if (!scope.inBody()) {
      parentStates.clear();
      path.clear();
      textNodeIndexStack.clear();
      return;
    }

    pendingTextNode = true;
    if (!textNodeIndexStack.empty()) {
      textNodeIndexStack.pop_back();
    }
    if (!path.empty()) {
      path.pop_back();
    }
    if (!parentStates.empty()) {
      parentStates.pop_back();
    }
  }

  void onCharacterData(const XML_Char* data, const int len) {
    if (!scope.counts() || len <= 0 || stopped) {
      return;
    }

    const size_t codepointCount = VisibleTextUtils::countCodepoints(data, len);
    if (codepointCount == 0) {
      return;
    }

    // Start a new text node on first non-empty content after any structural boundary.
    // Only counting non-empty nodes matches KOReader's text()[N] indexing behavior,
    // which skips empty text nodes created by bare <a id="anchor"/> anchors. crengine
    // also drops a whitespace-only run that is the first child of a block element, but
    // "block" there comes from the computed style (display, white-space), which this
    // walker does not see, so such a run is counted here like any other.
    if (pendingTextNode) {
      if (!textNodeIndexStack.empty()) {
        textNodeIndexStack.back()++;
      }
      textNodeStartChars = visibleChars;
      pendingTextNode = false;
    }

    onText(data, len, codepointCount);
    visibleChars += codepointCount;
  }

  void onMarkupBoundary() {
    if (!scope.counts() || stopped) {
      return;
    }

    pendingTextNode = true;
  }

  XML_Parser parser = nullptr;
  bool parseOk = true;
  bool stopped = false;
  bool pendingTextNode = true;
  std::vector<ParentState> parentStates;
};

// Visible offset -> KOReader XPath.
class XPathProgressResolver final : public XhtmlPathWalker {
 public:
  enum class BoundaryMode { Exclusive, Inclusive };

  explicit XPathProgressResolver(const size_t targetVisibleChar,
                                 const BoundaryMode boundaryMode = BoundaryMode::Exclusive)
      : targetVisibleChar(targetVisibleChar), boundaryMode(boundaryMode) {}

  bool hasMatch() const { return !xpath.empty(); }
  const std::string& getXPath() const { return xpath; }

  int spineIndex = 0;

 private:
  void onText(const XML_Char* data, const int len, const size_t count) override {
    // Whitespace-only runs are never used as anchors: a target that falls inside one is
    // carried forward and resolves at the start of the next text run instead.
    const size_t nextVisibleChars = visibleChars + count;
    const bool targetReached = boundaryMode == BoundaryMode::Inclusive ? targetVisibleChar <= nextVisibleChars
                                                                       : targetVisibleChar < nextVisibleChars;
    if (targetReached && !isWhitespaceOnly(data, len)) {
      const size_t delta = targetVisibleChar > visibleChars ? targetVisibleChar - visibleChars : 0;
      const int texNode = textNodeIndexStack.empty() ? 0 : textNodeIndexStack.back();
      const size_t charOff = visibleChars - textNodeStartChars + delta;
      xpath = buildParagraphXPath(spineIndex, path, texNode, charOff);
      stop();
    }
  }

  const size_t targetVisibleChar;
  const BoundaryMode boundaryMode;
  std::string xpath;
};

// One step of an XPath ancestry, such as li[4]. A sibling index of 0 matches any sibling.
struct XPathStep {
  char tag[12];
  int siblingIndex;
};

constexpr int MAX_XPATH_DEPTH = 16;

// KOReader XPath -> visible offset: the inverse of XPathProgressResolver.
class XPathTextLocator final : public XhtmlPathWalker {
 public:
  enum class Target {
    Path,         // the element named by the steps, the first one a child of the body
    RelaxedPath,  // the same, the first step at any depth (a wrapper was left out)
    BodyText,     // text directly in the body
    Paragraph,    // the Nth <p> of the body, for XPaths whose steps do not parse
  };

  XPathTextLocator(const Target target, const XPathStep* steps, const int stepCount, const int paragraph,
                   const bool namesTextNode, const int textNode, const int charOffset)
      : target(target),
        steps(steps),
        stepCount(stepCount),
        paragraph(paragraph),
        namesTextNode(namesTextNode),
        textNode(textNode),
        charOffset(charOffset) {}

  bool found() const { return located; }
  size_t offset() const { return locatedOffset; }
  int paragraphAtMatch() const { return paragraphAtTarget; }
  int listItemAtMatch() const { return listItemAtTarget; }
  const std::string& anchorId() const { return targetAnchorId; }

 private:
  bool isTarget(const XML_Char* rawName) const {
    switch (target) {
      case Target::BodyText:
        return path.empty();
      case Target::Paragraph:
        return VisibleTextUtils::equalsTag(rawName, "p") && paragraphCount >= paragraph;
      case Target::Path:
      case Target::RelaxedPath:
        break;
    }
    const int depth = static_cast<int>(path.size());
    if (stepCount == 0 || depth < stepCount || (target == Target::Path && depth != stepCount)) return false;
    for (int i = 0; i < stepCount; ++i) {
      const PathSegment& segment = path[depth - stepCount + i];
      if (strcasecmp(steps[i].tag, segment.name.c_str()) != 0) return false;
      if (steps[i].siblingIndex != 0 && steps[i].siblingIndex != segment.index) return false;
    }
    return true;
  }

  static const char* idAttribute(const XML_Char** atts) {
    for (int i = 0; atts && atts[i]; i += 2) {
      if (strcmp(atts[i], "id") == 0) return atts[i + 1];
    }
    return "";
  }

  void settle(const size_t visibleOffset, const bool exact) {
    located = true;
    locatedExactly = exact;
    locatedOffset = visibleOffset;
  }

  void onEnter(const XML_Char* rawName, const XML_Char** atts) override {
    if (!scope.counts()) return;
    const bool namesElement = target == Target::Path || target == Target::RelaxedPath;
    // A link target inside the element refines its page through the anchor map.
    if (namesElement && targetDepth >= 0 && targetAnchorId.empty() && VisibleTextUtils::equalsTag(rawName, "a")) {
      targetAnchorId = idAttribute(atts);
    }
    if (located) return;
    if (VisibleTextUtils::equalsTag(rawName, "p")) paragraphCount++;
    if (VisibleTextUtils::equalsTag(rawName, "li")) listItemCount++;
    if (targetDepth >= 0 || !isTarget(rawName)) return;

    targetDepth = static_cast<int>(path.size());
    paragraphAtTarget = paragraphCount;
    listItemAtTarget = listItemCount;
    targetAnchorId = namesElement ? idAttribute(atts) : "";
    // With no text() step the element start is exact; otherwise it is a fallback until the named text node is reached.
    if (charOffset <= 0 && textNode <= 1) settle(visibleChars, !namesTextNode);
  }

  void onLeave() override {
    if (targetDepth != static_cast<int>(path.size())) return;
    targetDepth = -1;
    if (located) stop();
  }

  void onText(const XML_Char*, int, const size_t count) override {
    if (locatedExactly || targetDepth != static_cast<int>(path.size()) || textNodeIndexStack.back() != textNode) {
      return;
    }
    const size_t wanted = static_cast<size_t>(std::max(charOffset, 0));
    if (visibleChars - textNodeStartChars + count >= wanted) settle(textNodeStartChars + wanted, true);
  }

  const Target target;
  const XPathStep* const steps;
  const int stepCount;
  const int paragraph;
  const bool namesTextNode;
  const int textNode;
  const int charOffset;
  int targetDepth = -1;  // path depth of the current candidate element, or -1
  int paragraphCount = 0;
  int listItemCount = 0;
  int paragraphAtTarget = 0;
  int listItemAtTarget = 0;
  std::string targetAnchorId;
  bool located = false;
  bool locatedExactly = false;
  size_t locatedOffset = 0;
};

int parseIndex(const std::string& xpath, const char* prefix, bool last = false) {
  const size_t prefixLen = strlen(prefix);
  const size_t pos = last ? xpath.rfind(prefix) : xpath.find(prefix);
  if (pos == std::string::npos) return -1;
  const size_t numStart = pos + prefixLen;
  const size_t numEnd = xpath.find(']', numStart);
  if (numEnd == std::string::npos || numEnd == numStart) return -1;
  int val = 0;
  for (size_t i = numStart; i < numEnd; i++) {
    if (xpath[i] < '0' || xpath[i] > '9') return -1;
    val = val * 10 + (xpath[i] - '0');
  }
  return val;
}

int parseCharOffset(const std::string& xpath) {
  const size_t textPos = xpath.rfind("text()");
  const size_t dotPos = (textPos != std::string::npos) ? xpath.find('.', textPos) : xpath.rfind('.');
  if (dotPos == std::string::npos || dotPos + 1 >= xpath.size()) return 0;
  int val = 0;
  for (size_t i = dotPos + 1; i < xpath.size(); i++) {
    if (xpath[i] < '0' || xpath[i] > '9') return 0;
    val = val * 10 + (xpath[i] - '0');
  }
  return val;
}

// Parse the N from text()[N] in the XPath (1-based; defaults to 1 if absent or invalid).
int parseTextNodeIndex(const std::string& xpath) {
  const size_t textPos = xpath.rfind("text()[");
  if (textPos == std::string::npos) return 1;
  const size_t numStart = textPos + 7;  // strlen("text()[")
  const size_t numEnd = xpath.find(']', numStart);
  if (numEnd == std::string::npos || numEnd == numStart) return 1;
  int val = 0;
  for (size_t i = numStart; i < numEnd; i++) {
    if (xpath[i] < '0' || xpath[i] > '9') return 1;
    val = val * 10 + (xpath[i] - '0');
  }
  return val > 0 ? val : 1;
}

bool isChapterStartXPath(const std::string& xpath) {
  if (xpath.find("/p[") != std::string::npos || xpath.find("/li[") != std::string::npos) {
    return false;
  }

  static constexpr char kDocFragment[] = "/body/DocFragment[";
  const size_t docFragPos = xpath.find(kDocFragment);
  if (docFragPos == std::string::npos) {
    return false;
  }
  const size_t docFragEnd = xpath.find(']', docFragPos + strlen(kDocFragment));
  if (docFragEnd == std::string::npos) {
    return false;
  }
  if (docFragEnd + 1 == xpath.size()) {
    return true;
  }
  if (xpath[docFragEnd + 1] == '.') {
    if (docFragEnd + 2 >= xpath.size()) {
      return false;
    }
    for (size_t i = docFragEnd + 2; i < xpath.size(); i++) {
      if (xpath[i] != '0') return false;
    }
    return true;
  }

  static constexpr char kDocBody[] = "]/body";
  const size_t docBodyPos = xpath.find(kDocBody);
  if (docBodyPos == std::string::npos) {
    return false;
  }
  size_t bodyContentStart = docBodyPos + strlen(kDocBody);
  if (bodyContentStart == xpath.size() || xpath.compare(bodyContentStart, std::string::npos, ".0") == 0) {
    return true;
  }
  if (xpath[bodyContentStart] != '/') {
    return false;
  }
  bodyContentStart++;
  if (bodyContentStart == xpath.size()) {
    return true;
  }

  const size_t dotPos = xpath.rfind('.');
  if (dotPos == std::string::npos || dotPos <= bodyContentStart || dotPos + 1 >= xpath.size()) {
    return false;
  }
  size_t terminalEnd = dotPos;
  static constexpr char kTextNode[] = "/text()";
  const size_t textNodePos = xpath.rfind(kTextNode, dotPos);
  if (textNodePos != std::string::npos && textNodePos >= bodyContentStart) {
    terminalEnd = textNodePos;
  }
  if (xpath.find('/', bodyContentStart) < terminalEnd) {
    return false;
  }

  for (size_t i = dotPos + 1; i < xpath.size(); i++) {
    if (xpath[i] != '0') return false;
  }
  return parseTextNodeIndex(xpath) <= 1;
}

bool isBodyTextXPath(const std::string& xpath) {
  static constexpr char kBodyFrag[] = "/body/DocFragment[";
  const size_t fragPos = xpath.find(kBodyFrag);
  if (fragPos == std::string::npos) return false;
  const size_t afterBracket = xpath.find(']', fragPos + strlen(kBodyFrag));
  if (afterBracket == std::string::npos) return false;
  static constexpr char kBody[] = "/body/";
  if (xpath.compare(afterBracket + 1, strlen(kBody), kBody) != 0) return false;
  const size_t contentPos = afterBracket + 1 + strlen(kBody);
  return xpath.compare(contentPos, strlen("text()"), "text()") == 0;
}

// Parse the XPath segment between /body/DocFragment[N]/body/ and the terminal position
// into an ordered sequence of steps. Returns step count, 0 on failure.
// Example input: "/body/DocFragment[1]/body/div[1]/ul/li[4]/text()[1].51"
// Fills steps with: {div,1}, {ul,0}, {li,4}
int parseXPathSteps(const std::string& xpath, XPathStep steps[MAX_XPATH_DEPTH]) {
  static const char kBodyFrag[] = "/body/DocFragment[";
  const size_t fragPos = xpath.find(kBodyFrag);
  if (fragPos == std::string::npos) return 0;
  const size_t afterBracket = xpath.find(']', fragPos + strlen(kBodyFrag));
  if (afterBracket == std::string::npos) return 0;
  static const char kBody[] = "/body/";
  if (xpath.compare(afterBracket + 1, strlen(kBody), kBody) != 0) return 0;
  size_t pos = afterBracket + 1 + strlen(kBody);

  size_t stepsEnd = xpath.rfind("/text()");
  if (stepsEnd == std::string::npos) {
    stepsEnd = xpath.rfind('.');
    if (stepsEnd == std::string::npos || stepsEnd <= pos || stepsEnd + 1 >= xpath.size()) return 0;
    for (size_t i = stepsEnd + 1; i < xpath.size(); i++) {
      if (xpath[i] < '0' || xpath[i] > '9') return 0;
    }
  }
  if (stepsEnd <= pos) return 0;

  int count = 0;
  while (pos < stepsEnd && count < MAX_XPATH_DEPTH) {
    const size_t slash = xpath.find('/', pos);
    const size_t segEnd = (slash < stepsEnd) ? slash : stepsEnd;

    XPathStep& step = steps[count];
    const size_t bracket = xpath.find('[', pos);
    const size_t nameEnd = (bracket != std::string::npos && bracket < segEnd) ? bracket : segEnd;
    const size_t nameLen = nameEnd - pos;
    if (nameLen == 0 || nameLen >= sizeof(step.tag)) return 0;
    memcpy(step.tag, xpath.c_str() + pos, nameLen);
    step.tag[nameLen] = '\0';

    if (bracket != std::string::npos && bracket < segEnd) {
      const size_t closeBracket = xpath.find(']', bracket + 1);
      if (closeBracket == std::string::npos || closeBracket > segEnd) return 0;
      int idx = 0;
      for (size_t i = bracket + 1; i < closeBracket; i++) {
        if (xpath[i] < '0' || xpath[i] > '9') return 0;
        idx = idx * 10 + (xpath[i] - '0');
      }
      step.siblingIndex = idx;
    } else {
      step.siblingIndex = 0;
    }

    count++;
    pos = (slash < stepsEnd) ? slash + 1 : stepsEnd;
  }
  return count;
}

}  // namespace

std::string ChapterXPathResolver::findXPathForParagraph(const std::shared_ptr<Epub>& epub, const int spineIndex,
                                                        const uint16_t paragraphIndex) {
  if (!epub || paragraphIndex == 0 || spineIndex < 0 || spineIndex >= epub->getSpineItemsCount()) {
    return "";
  }

  const auto href = epub->getSpineItem(spineIndex).href;
  if (href.empty()) {
    return "";
  }

  XPathParagraphResolver resolver(paragraphIndex);
  if (!resolver.ok()) {
    return "";
  }

  resolver.spineIndex = spineIndex;
  if (!epub->readItemContentsToStream(href, resolver, 1024, true) || !resolver.finish()) {
    return "";
  }

  if (resolver.hasMatch()) {
    LOG_DBG("KOX", "Resolved paragraph %u in spine %d -> %s", paragraphIndex, spineIndex, resolver.getXPath().c_str());
    return resolver.getXPath();
  }

  LOG_DBG("KOX", "Paragraph %u not found in spine %d", paragraphIndex, spineIndex);
  return "";
}

std::string ChapterXPathResolver::findXPathForVisibleTextOffset(const std::shared_ptr<Epub>& epub, const int spineIndex,
                                                                const uint32_t visibleTextOffset) {
  if (!epub || spineIndex < 0 || spineIndex >= epub->getSpineItemsCount()) {
    return "";
  }

  const auto href = epub->getSpineItem(spineIndex).href;
  if (href.empty()) {
    return "";
  }

  XPathProgressResolver resolver(visibleTextOffset);
  if (!resolver.ok()) {
    return "";
  }

  resolver.spineIndex = spineIndex;
  if (!epub->readItemContentsToStream(href, resolver, 1024, true) || !resolver.finish()) {
    return "";
  }

  if (resolver.hasMatch()) {
    LOG_DBG("KOX", "Resolved visible offset %u in spine %d -> %s", visibleTextOffset, spineIndex,
            resolver.getXPath().c_str());
    return resolver.getXPath();
  }

  LOG_DBG("KOX", "Visible offset %u not found in spine %d", visibleTextOffset, spineIndex);
  return "";
}

std::string ChapterXPathResolver::findXPathForProgress(const std::shared_ptr<Epub>& epub, const int spineIndex,
                                                       const float intraSpineProgress) {
  if (!epub || spineIndex < 0 || spineIndex >= epub->getSpineItemsCount()) {
    return "";
  }

  const auto href = epub->getSpineItem(spineIndex).href;
  if (href.empty()) {
    return "";
  }

  if (!(intraSpineProgress > 0.0f)) {
    return "/body/DocFragment[" + std::to_string(spineIndex + 1) + "]/body";
  }

  ParagraphTextCounter counter;
  if (!counter.ok() || !epub->readItemContentsToStream(href, counter, 1024) || !counter.finish()) {
    return "";
  }

  const size_t totalVisibleChars = counter.totalVisibleChars();
  if (totalVisibleChars == 0) {
    return "";
  }

  const float clamped = std::max(0.0f, std::min(1.0f, intraSpineProgress));
  const size_t targetVisibleChar =
      std::max<size_t>(1, std::min(totalVisibleChars, static_cast<size_t>(std::ceil(clamped * totalVisibleChars))));

  XPathProgressResolver resolver(targetVisibleChar, XPathProgressResolver::BoundaryMode::Inclusive);
  if (!resolver.ok()) {
    return "";
  }

  resolver.spineIndex = spineIndex;
  if (!epub->readItemContentsToStream(href, resolver, 1024, true) || !resolver.finish()) {
    return "";
  }

  if (resolver.hasMatch()) {
    LOG_DBG("KOX", "Resolved progress %.3f in spine %d -> %s", intraSpineProgress, spineIndex,
            resolver.getXPath().c_str());
    return resolver.getXPath();
  }

  LOG_DBG("KOX", "Could not resolve progress %.3f in spine %d", intraSpineProgress, spineIndex);
  return "";
}

std::optional<XPathTextPosition> ChapterXPathResolver::findVisibleTextOffsetForXPath(const std::shared_ptr<Epub>& epub,
                                                                                     const int spineIndex,
                                                                                     const std::string& xpath) {
  if (!epub || spineIndex < 0 || spineIndex >= epub->getSpineItemsCount()) return std::nullopt;
  const auto href = epub->getSpineItem(spineIndex).href;
  if (href.empty()) return std::nullopt;

  const int charOffset = parseCharOffset(xpath);
  const int textNode = parseTextNodeIndex(xpath);
  const bool namesTextNode = xpath.find("/text()") != std::string::npos;
  XPathStep steps[MAX_XPATH_DEPTH];
  const int stepCount = parseXPathSteps(xpath, steps);

  std::optional<XPathTextPosition> result;
  const auto locate = [&](const XPathTextLocator::Target target, const int paragraph = 0) {
    XPathTextLocator locator(target, steps, stepCount, paragraph, namesTextNode, textNode, charOffset);
    if (!locator.ok() || !epub->readItemContentsToStream(href, locator, 1024, true)) return false;
    locator.finish();
    if (!locator.found()) return false;
    XPathTextPosition& position = result.emplace();
    position.visibleTextOffset = static_cast<uint32_t>(std::min<size_t>(locator.offset(), UINT32_MAX));
    position.paragraphIndex = static_cast<uint16_t>(locator.paragraphAtMatch());
    if (stepCount > 0 && strcasecmp(steps[stepCount - 1].tag, "li") == 0) {
      position.listItemIndex = static_cast<uint16_t>(locator.listItemAtMatch());
    }
    position.anchorId = locator.anchorId();
    return true;
  };

  using Target = XPathTextLocator::Target;
  if (stepCount > 0) {
    // Some KOReader producers omit an unindexed wrapper from the ancestry.
    // Retry only after the exact path fails, allowing the first step at any body depth.
    if (!locate(Target::Path)) locate(Target::RelaxedPath);
  } else if (isBodyTextXPath(xpath)) {
    locate(Target::BodyText);
  } else if (const int paragraph = parseIndex(xpath, "/p[", true); paragraph > 0) {
    locate(Target::Paragraph, paragraph);
  }

  if (result) {
    LOG_DBG("KOX", "XPath %s in spine %d -> offset %u (p~%u li~%u anchor=%s)", xpath.c_str(), spineIndex,
            result->visibleTextOffset, result->paragraphIndex, result->listItemIndex,
            result->anchorId.empty() ? "none" : result->anchorId.c_str());
  } else {
    LOG_DBG("KOX", "XPath %s not found in spine %d", xpath.c_str(), spineIndex);
  }
  return result;
}

int ChapterXPathResolver::spineIndexForXPath(const std::string& xpath) {
  const int docFragment = parseIndex(xpath, "/body/DocFragment[");
  return docFragment >= 1 ? docFragment - 1 : -1;
}

bool ChapterXPathResolver::isChapterStart(const std::string& xpath) { return isChapterStartXPath(xpath); }

bool ChapterXPathResolver::targetsImage(const std::string& xpath) {
  XPathStep steps[MAX_XPATH_DEPTH];
  const int stepCount = parseXPathSteps(xpath, steps);
  return stepCount > 0 &&
         (strcasecmp(steps[stepCount - 1].tag, "img") == 0 || strcasecmp(steps[stepCount - 1].tag, "image") == 0);
}
