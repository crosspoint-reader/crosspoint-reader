#include "EpubSearch.h"

#ifdef ARDUINO
#include <Arduino.h>
#include <esp_timer.h>
#endif

#include <Epub.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <Print.h>

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "VisibleTextUtils.h"
#include "htmlEntities.h"

namespace {

size_t encodeUtf8Codepoint(const uint32_t cp, char out[4]) {
  if (cp <= 0x7F) {
    out[0] = static_cast<char>(cp);
    return 1;
  }
  if (cp <= 0x7FF) {
    out[0] = static_cast<char>(0xC0 | (cp >> 6));
    out[1] = static_cast<char>(0x80 | (cp & 0x3F));
    return 2;
  }
  if (cp <= 0xFFFF) {
    out[0] = static_cast<char>(0xE0 | (cp >> 12));
    out[1] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out[2] = static_cast<char>(0x80 | (cp & 0x3F));
    return 3;
  }
  if (cp <= 0x10FFFF) {
    out[0] = static_cast<char>(0xF0 | (cp >> 18));
    out[1] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    out[2] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out[3] = static_cast<char>(0x80 | (cp & 0x3F));
    return 4;
  }
  return 0;
}

size_t countUtf8Codepoints(const std::string_view text) {
  size_t count = 0;
  for (const char ch : text) {
    if ((static_cast<uint8_t>(ch) & 0xC0) != 0x80) {
      ++count;
    }
  }
  return count;
}

size_t trimTrailingIncompleteUtf8(const char* buf, const size_t len) {
  if (len == 0) return 0;
  const size_t maxBack = std::min<size_t>(len, 4);
  for (size_t k = 1; k <= maxBack; ++k) {
    const uint8_t b = static_cast<uint8_t>(buf[len - k]);
    if ((b & 0xC0) == 0x80) {
      continue;
    }
    if ((b & 0x80) == 0) {
      return len;
    }
    size_t expected = 1;
    if ((b & 0xE0) == 0xC0) {
      expected = 2;
    } else if ((b & 0xF0) == 0xE0) {
      expected = 3;
    } else if ((b & 0xF8) == 0xF0) {
      expected = 4;
    }
    return (k < expected) ? (len - k) : len;
  }
  return 0;
}

class EpubSearchStreamer final : public Print {
 public:
  EpubSearchStreamer(const std::string_view lowerQuery, const uint32_t queryCodepoints,
                     std::vector<EpubSearchResult>& results, const size_t maxResults)
      : lowerQuery(lowerQuery), queryCodepoints(queryCodepoints), results(results), maxResults(maxResults) {}

  void reset(const int newSpineIndex, const uint32_t newMinVisibleOffset = 0,
             const uint32_t newMaxVisibleOffset = UINT32_MAX) {
    spineIndex = newSpineIndex;
    minVisibleOffset = newMinVisibleOffset;
    maxVisibleOffset = newMaxVisibleOffset;

    tagState = TAG_NONE;
    tagIsClose = false;
    tagSelfClose = false;
    inAttrQuote = false;
    attrQuoteChar = 0;
    tagNameLen = 0;
    sawDocumentRoot = false;
    insideBody = false;
    nonVisibleDepth = 0;

    inEntity = false;
    entityLen = 0;
    prevCR = false;
    pendingC2 = false;

    visibleTextOffset = 0;
    matchIndex = 0;
    finished = false;
    hitLimit = false;
    abortedStream = false;
    pastUpperBound = false;
#ifdef ARDUINO
    bytesSinceYield = 0;
#endif

    recentCharsStart = 0;
    recentCharsLen = 0;
    collectingTrailing = false;
    pendingMatchOffset = 0;
    pendingLeadingLen = 0;
    pendingMatchedLen = 0;
    trailingCharsLen = 0;
  }

  size_t write(const uint8_t b) override {
    if (finished || results.size() >= maxResults) {
      abortedStream = true;
      finished = true;
      return 0;  // Signal early stop to zip streamer
    }
    if (pastUpperBound) {
      return 0;
    }

    const char c = static_cast<char>(b);

    if (inEntity) {
      if (entityLen + 1 < sizeof(entityBuffer)) {
        entityBuffer[entityLen++] = c;
      } else {
        flushEntityAsLiteral();
        inEntity = false;
        entityLen = 0;
      }
      if (inEntity) {
        if (c == ';') {
          finishEntity();
        } else if (c == '<' || c == ' ' || c == '\t' || c == '\n' || c == '\r') {
          const bool startsTag = (c == '<');
          if (startsTag) {
            --entityLen;
          }
          flushEntityAsLiteral();
          inEntity = false;
          entityLen = 0;
          if (startsTag) {
            beginTag();
          }
        }
      }
      return 1;
    }

    if (tagState != TAG_NONE) {
      processByteInTag(b);
      return 1;
    }

    if (c == '<') {
      prevCR = false;
      flushPendingC2();
      beginTag();
      return 1;
    }

    if ((sawDocumentRoot && !insideBody) || nonVisibleDepth > 0) {
      prevCR = false;
      pendingC2 = false;
      return 1;
    }

    if (c == '&') {
      prevCR = false;
      flushPendingC2();
      inEntity = true;
      entityBuffer[0] = '&';
      entityLen = 1;
      return 1;
    }

    // XML 1.0 line-ending normalization: collapse CRLF to a single LF so visibleTextOffset matches Expat's page LUT.
    const bool afterCR = prevCR;
    prevCR = (c == '\r');
    if (c == '\n' && afterCR) {
      return 1;
    }

    processVisibleByte(b);
    return 1;
  }

  size_t write(const uint8_t* buffer, const size_t size) override {
    if (!buffer || size == 0) return 0;
    if (finished || results.size() >= maxResults) {
      abortedStream = true;
      finished = true;
      return 0;
    }
    if (pastUpperBound) {
      return 0;
    }
    for (size_t i = 0; i < size; ++i) {
      if (write(buffer[i]) == 0) {
        return i;
      }
#ifdef ARDUINO
      if (++bytesSinceYield >= YIELD_BYTE_INTERVAL) {
        bytesSinceYield = 0;
        delay(1);
      }
#endif
    }
    return size;
  }

  void finishPending() {
    if (inEntity) {
      flushEntityAsLiteral();
      inEntity = false;
      entityLen = 0;
    }
    flushPendingC2();
    if (collectingTrailing) {
      finalizePendingMatch();
    }
  }

  bool wasTruncated() const { return hitLimit; }
  bool stoppedEarly() const { return abortedStream; }

 private:
  enum TagState : uint8_t { TAG_NONE, TAG_START, TAG_NAME, TAG_ATTRS, TAG_COMMENT_OR_DECL };

  void beginTag() {
    tagState = TAG_START;
    tagNameLen = 0;
    tagIsClose = false;
    tagSelfClose = false;
    inAttrQuote = false;
    attrQuoteChar = 0;
  }

  void processByteInTag(const uint8_t b) {
    const char c = static_cast<char>(b);
    switch (tagState) {
      case TAG_START:
        if (c == '/') {
          tagIsClose = true;
          tagState = TAG_NAME;
        } else if (c == '!' || c == '?') {
          tagState = TAG_COMMENT_OR_DECL;
        } else if (c == '>') {
          tagState = TAG_NONE;
        } else {
          tagName[0] = c;
          tagNameLen = 1;
          tagState = TAG_NAME;
        }
        break;
      case TAG_NAME:
        if (c == '>' || c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '/') {
          if (c == '/' && !tagIsClose) {
            tagSelfClose = true;
          }
          if (c == '>') {
            finishTag();
            tagState = TAG_NONE;
          } else {
            tagState = TAG_ATTRS;
          }
        } else if (tagNameLen + 1 < sizeof(tagName)) {
          tagName[tagNameLen++] = c;
        }
        break;
      case TAG_ATTRS:
        if (!inAttrQuote) {
          if (c == '"' || c == '\'') {
            inAttrQuote = true;
            attrQuoteChar = c;
          } else if (c == '/' && !tagIsClose) {
            tagSelfClose = true;
          } else if (c == '>') {
            finishTag();
            tagState = TAG_NONE;
          }
        } else if (c == attrQuoteChar) {
          inAttrQuote = false;
          attrQuoteChar = 0;
        }
        break;
      case TAG_COMMENT_OR_DECL:
        if (c == '>') {
          tagState = TAG_NONE;
        }
        break;
      case TAG_NONE:
        break;
    }
  }

  void finishTag() {
    const std::string_view name(tagName, tagNameLen);
    if (!tagIsClose) {
      if (VisibleTextUtils::equalsTag(name, "html") || VisibleTextUtils::equalsTag(name, "head")) {
        sawDocumentRoot = true;
      } else if (VisibleTextUtils::equalsTag(name, "body")) {
        sawDocumentRoot = true;
        insideBody = true;
        nonVisibleDepth = 0;
      }
      if (!tagSelfClose && VisibleTextUtils::isNonVisibleElement(name)) {
        ++nonVisibleDepth;
      }
    } else {
      if (VisibleTextUtils::equalsTag(name, "body")) {
        insideBody = false;
      } else if (nonVisibleDepth > 0 && VisibleTextUtils::isNonVisibleElement(name)) {
        --nonVisibleDepth;
      }
    }
  }

  void flushEntityAsLiteral() {
    for (size_t i = 0; i < entityLen && !finished && !pastUpperBound; ++i) {
      processVisibleByte(static_cast<uint8_t>(entityBuffer[i]));
    }
  }

  void finishEntity() {
    entityBuffer[entityLen] = '\0';
    inEntity = false;
    const size_t len = entityLen;
    entityLen = 0;

    if (const char* resolved = lookupHtmlEntity(entityBuffer, len)) {
      for (const char* p = resolved; *p != '\0' && !finished && !pastUpperBound; ++p) {
        processVisibleByte(static_cast<uint8_t>(*p));
      }
      return;
    }

    if (len >= 4 && entityBuffer[1] == '#' && entityBuffer[len - 1] == ';') {
      char* endPtr = nullptr;
      unsigned long cp = 0;
      if (entityBuffer[2] == 'x' || entityBuffer[2] == 'X') {
        cp = std::strtoul(entityBuffer + 3, &endPtr, 16);
      } else {
        cp = std::strtoul(entityBuffer + 2, &endPtr, 10);
      }
      if (endPtr == entityBuffer + len - 1 && cp > 0 && cp <= 0x10FFFF) {
        char utf8[4];
        const size_t utf8Len = encodeUtf8Codepoint(static_cast<uint32_t>(cp), utf8);
        for (size_t i = 0; i < utf8Len && !finished && !pastUpperBound; ++i) {
          processVisibleByte(static_cast<uint8_t>(utf8[i]));
        }
        return;
      }
    }

    for (size_t i = 0; i < len && !finished && !pastUpperBound; ++i) {
      processVisibleByte(static_cast<uint8_t>(entityBuffer[i]));
    }
  }

  void pushRecentChar(const char ch) {
    if (recentCharsLen < MAX_CONTEXT_CHARS) {
      recentChars[(recentCharsStart + recentCharsLen) % MAX_CONTEXT_CHARS] = ch;
      ++recentCharsLen;
    } else {
      recentChars[recentCharsStart] = ch;
      recentCharsStart = (recentCharsStart + 1) % MAX_CONTEXT_CHARS;
    }
  }

  char recentCharAt(const size_t idx) const { return recentChars[(recentCharsStart + idx) % MAX_CONTEXT_CHARS]; }

  void flushPendingC2() {
    if (!pendingC2) return;
    pendingC2 = false;
    emitVisibleByte(0xC2);
  }

  void processVisibleByte(const uint8_t b) {
    if (finished || pastUpperBound) return;

    if (pendingC2) {
      pendingC2 = false;
      if (b == 0xA0) {
        // Normalize UTF-8 U+00A0 (NBSP) to ASCII space; offset advances by 1 codepoint.
        emitVisibleByte(' ');
        return;
      }
      emitVisibleByte(0xC2);
      if (finished || pastUpperBound) return;
    }
    if (b == 0xC2) {
      pendingC2 = true;
      return;
    }

    emitVisibleByte(b);
  }

  void emitVisibleByte(const uint8_t b) {
    if (finished || pastUpperBound) return;

    if ((b & 0xC0) != 0x80) {
      ++visibleTextOffset;
    }

    const char c = static_cast<char>(b);
    char normalizedChar = c;
    if (c == '\r' || c == '\n' || c == '\t') {
      normalizedChar = ' ';
    }

    pushRecentChar(normalizedChar);

    if (collectingTrailing) {
      if (trailingCharsLen < sizeof(trailingChars)) {
        trailingChars[trailingCharsLen++] = normalizedChar;
      }
      if (trailingCharsLen >= TRAILING_CONTEXT_CHARS || normalizedChar == '.') {
        finalizePendingMatch();
        if (finished) return;
      }
    }

    if (maxVisibleOffset != UINT32_MAX && visibleTextOffset >= maxVisibleOffset + queryCodepoints &&
        !collectingTrailing) {
      pastUpperBound = true;
      return;
    }

    const char lowercasedChar = static_cast<char>(std::tolower(static_cast<unsigned char>(normalizedChar)));
    if (lowercasedChar == lowerQuery[matchIndex]) {
      if (matchIndex < sizeof(matchedSource)) {
        matchedSource[matchIndex] = normalizedChar;
      }
      ++matchIndex;
      if (matchIndex == lowerQuery.length()) {
        if (collectingTrailing) {
          finalizePendingMatch();
          if (finished) {
            hitLimit = true;
            return;
          }
        }

        const uint32_t candidateOffset =
            (visibleTextOffset >= queryCodepoints) ? (visibleTextOffset - queryCodepoints) : 0;
        if (candidateOffset < minVisibleOffset) {
          matchIndex = 0;
          return;
        }
        if (candidateOffset >= maxVisibleOffset) {
          if (!collectingTrailing) {
            pastUpperBound = true;
          }
          matchIndex = 0;
          return;
        }
        if (results.size() >= maxResults) {
          hitLimit = true;
          finished = true;
          return;
        }

        pendingMatchOffset = candidateOffset;
        pendingLeadingLen = 0;
        const size_t contextToTake =
            (recentCharsLen > lowerQuery.length()) ? (recentCharsLen - lowerQuery.length()) : 0;
        size_t startIdx = (contextToTake > LEADING_CONTEXT_CHARS) ? (contextToTake - LEADING_CONTEXT_CHARS) : 0;
        while (startIdx < contextToTake && (static_cast<uint8_t>(recentCharAt(startIdx)) & 0xC0) == 0x80) {
          ++startIdx;
        }
        for (size_t i = startIdx; i < contextToTake && pendingLeadingLen < sizeof(pendingLeading); ++i) {
          pendingLeading[pendingLeadingLen++] = recentCharAt(i);
        }

        pendingMatchedLen = std::min(matchIndex, sizeof(pendingMatched));
        std::memcpy(pendingMatched, matchedSource, pendingMatchedLen);

        trailingCharsLen = 0;
        collectingTrailing = true;
        matchIndex = 0;
      }
    } else if (matchIndex > 0) {
      if (matchIndex < sizeof(matchedSource)) {
        matchedSource[matchIndex] = normalizedChar;
      }
      const size_t candidateTotal = std::min(matchIndex + 1, sizeof(matchedSource));
      size_t newLen = 0;
      for (size_t len = std::min(matchIndex, lowerQuery.length()); len >= 1; --len) {
        const size_t offset = candidateTotal - len;
        bool prefixMatch = true;
        for (size_t k = 0; k < len; ++k) {
          const char lc = static_cast<char>(std::tolower(static_cast<unsigned char>(matchedSource[offset + k])));
          if (lc != lowerQuery[k]) {
            prefixMatch = false;
            break;
          }
        }
        if (prefixMatch) {
          newLen = len;
          std::memmove(matchedSource, matchedSource + offset, len);
          break;
        }
      }
      matchIndex = newLen;
    }
  }

  void finalizePendingMatch() {
    collectingTrailing = false;

    if (results.size() >= maxResults) {
      hitLimit = true;
      finished = true;
      return;
    }

    const size_t safeTrailingLen = trimTrailingIncompleteUtf8(trailingChars, trailingCharsLen);
    EpubSearchResult result;
    result.spineIndex = spineIndex;
    result.visibleTextOffset = pendingMatchOffset;
    result.preContext.assign(pendingLeading, pendingLeadingLen);
    result.match.assign(pendingMatched, pendingMatchedLen);
    result.postContext.assign(trailingChars, safeTrailingLen);

    results.push_back(std::move(result));
    if (results.size() >= maxResults) {
      finished = true;
    }
  }

  static constexpr size_t MAX_CONTEXT_CHARS = 88;
  static constexpr size_t LEADING_CONTEXT_CHARS = 24;
  static constexpr size_t TRAILING_CONTEXT_CHARS = 24;
  static constexpr size_t MAX_MATCH_CHARS = 64;
#ifdef ARDUINO
  static constexpr size_t YIELD_BYTE_INTERVAL = 16384;
#endif

  std::string_view lowerQuery;
  uint32_t queryCodepoints = 0;
  int spineIndex = 0;
  std::vector<EpubSearchResult>& results;
  size_t maxResults = EpubSearch::DEFAULT_MAX_RESULTS;
  uint32_t minVisibleOffset = 0;
  uint32_t maxVisibleOffset = UINT32_MAX;

  TagState tagState = TAG_NONE;
  bool tagIsClose = false;
  bool tagSelfClose = false;
  bool inAttrQuote = false;
  char attrQuoteChar = 0;
  char tagName[16] = {0};
  size_t tagNameLen = 0;
  bool sawDocumentRoot = false;
  bool insideBody = false;
  uint8_t nonVisibleDepth = 0;

  bool inEntity = false;
  char entityBuffer[16] = {0};
  size_t entityLen = 0;
  bool prevCR = false;
  bool pendingC2 = false;

  uint32_t visibleTextOffset = 0;
  size_t matchIndex = 0;
  bool finished = false;
  bool hitLimit = false;
  bool abortedStream = false;
  bool pastUpperBound = false;
#ifdef ARDUINO
  size_t bytesSinceYield = 0;
#endif

  char recentChars[MAX_CONTEXT_CHARS] = {0};
  size_t recentCharsStart = 0;
  size_t recentCharsLen = 0;
  bool collectingTrailing = false;
  uint32_t pendingMatchOffset = 0;
  char pendingLeading[LEADING_CONTEXT_CHARS] = {0};
  size_t pendingLeadingLen = 0;
  char matchedSource[MAX_MATCH_CHARS] = {0};
  char pendingMatched[MAX_MATCH_CHARS] = {0};
  size_t pendingMatchedLen = 0;
  char trailingChars[TRAILING_CONTEXT_CHARS] = {0};
  size_t trailingCharsLen = 0;
};

uint16_t resolveChapterTitleIndex(const Epub& epub, const int spineIndex, std::vector<std::string>& chapterTitles) {
  const int tocIdx = epub.getTocIndexForSpineIndex(spineIndex);
  std::string title = (tocIdx != -1) ? epub.getTocItem(tocIdx).title : "";
  if (title.empty()) {
    char sectionBuf[32];
    snprintf(sectionBuf, sizeof(sectionBuf), "%s%d", tr(STR_SECTION_PREFIX), spineIndex + 1);
    title = sectionBuf;
  }
  for (size_t k = 0; k < chapterTitles.size(); ++k) {
    if (chapterTitles[k] == title) {
      return static_cast<uint16_t>(k);
    }
  }
  chapterTitles.push_back(std::move(title));
  return static_cast<uint16_t>(chapterTitles.size() - 1);
}

void scanSpineRange(const Epub& epub, EpubSearchStreamer& streamer, const int spineIndex,
                    const uint32_t minVisibleOffset, const uint32_t maxVisibleOffset, EpubSearchOutput& output,
                    const size_t maxResults, const uint16_t* knownTitleIdx, bool* outHasTitle, uint16_t* outTitleIdx) {
  const std::string href = epub.getSpineItem(spineIndex).href;
  if (href.empty()) return;

  const size_t countBefore = output.results.size();
  streamer.reset(spineIndex, minVisibleOffset, maxVisibleOffset);
  const bool completedStream = epub.readItemContentsToStream(href, streamer, 2048, /*allowEarlyStop=*/true);
  streamer.finishPending();

  if (streamer.wasTruncated() || streamer.stoppedEarly()) {
    output.truncated = true;
  } else if (!completedStream) {
    LOG_ERR("SRCH", "Failed to read spine item %d (%s)", spineIndex, href.c_str());
  }

  if (output.results.size() > countBefore) {
    const uint16_t titleIdx =
        knownTitleIdx ? *knownTitleIdx : resolveChapterTitleIndex(epub, spineIndex, output.chapterTitles);
    for (size_t j = countBefore; j < output.results.size(); ++j) {
      output.results[j].chapterTitleIndex = titleIdx;
    }
    if (outHasTitle && outTitleIdx) {
      *outHasTitle = true;
      *outTitleIdx = titleIdx;
    }
  }
  (void)maxResults;
}

std::string normalizeLowerQuery(const std::string_view query) {
  const std::string_view clipped = query.substr(0, std::min<size_t>(query.size(), 64));
  std::string out;
  out.reserve(clipped.size());
  for (size_t i = 0; i < clipped.size(); ++i) {
    const uint8_t b = static_cast<uint8_t>(clipped[i]);
    if (b == 0xC2 && i + 1 < clipped.size() && static_cast<uint8_t>(clipped[i + 1]) == 0xA0) {
      out.push_back(' ');
      ++i;
    } else if (b == '\r' || b == '\n' || b == '\t') {
      out.push_back(' ');
    } else {
      out.push_back(static_cast<char>(std::tolower(b)));
    }
  }
  return out;
}

}  // namespace

bool EpubSearch::searchHtml(const std::string_view html, const std::string_view query, const int spineIndex,
                            std::vector<EpubSearchResult>& results, const size_t maxResults) {
  if (query.empty() || maxResults == 0) return false;

  const std::string lowerQuery = normalizeLowerQuery(query);
  const uint32_t queryCodepoints = static_cast<uint32_t>(countUtf8Codepoints(lowerQuery));

  auto streamer = makeUniqueNoThrow<EpubSearchStreamer>(lowerQuery, queryCodepoints, results, maxResults);
  if (!streamer) {
    LOG_ERR("SRCH", "OOM: EpubSearchStreamer (%zu B)", sizeof(EpubSearchStreamer));
    return false;
  }
  streamer->reset(spineIndex);
  const size_t before = results.size();
  streamer->write(reinterpret_cast<const uint8_t*>(html.data()), html.size());
  streamer->finishPending();
  return results.size() > before;
}

bool EpubSearch::search(const Epub& epub, const std::string& query, EpubSearchOutput& output, const int startSpineIndex,
                        const uint32_t startVisibleTextOffset, const size_t maxResults) {
  output.results.clear();
  output.chapterTitles.clear();
  output.truncated = false;

  if (query.empty() || maxResults == 0) return false;

  const int spineCount = epub.getSpineItemsCount();
  if (spineCount <= 0) return false;

  const std::string lowerQuery = normalizeLowerQuery(query);
  const uint32_t queryCodepoints = static_cast<uint32_t>(countUtf8Codepoints(lowerQuery));

  const int clampedStart = std::clamp(startSpineIndex, 0, spineCount - 1);
  output.results.reserve(std::min<size_t>(maxResults, 32));
  output.chapterTitles.reserve(16);

  auto streamer = makeUniqueNoThrow<EpubSearchStreamer>(lowerQuery, queryCodepoints, output.results, maxResults);
  if (!streamer) {
    LOG_ERR("SRCH", "OOM: EpubSearchStreamer (%zu B)", sizeof(EpubSearchStreamer));
    return false;
  }

#ifdef ARDUINO
  const int64_t searchStartUs = esp_timer_get_time();
#endif

  bool hasStartChapterTitle = false;
  uint16_t startChapterTitleIdx = 0;

  // Scan the current chapter first (from current page forward, then earlier in the same chapter),
  // then expand outward alternating next/previous chapters (nearest-first).
  scanSpineRange(epub, *streamer, clampedStart, startVisibleTextOffset, UINT32_MAX, output, maxResults, nullptr,
                 &hasStartChapterTitle, &startChapterTitleIdx);
#ifdef ARDUINO
  delay(1);
#endif

  if (startVisibleTextOffset > 0) {
    if (output.results.size() >= maxResults) {
      output.truncated = true;
    } else {
      scanSpineRange(epub, *streamer, clampedStart, 0, startVisibleTextOffset, output, maxResults,
                     hasStartChapterTitle ? &startChapterTitleIdx : nullptr, nullptr, nullptr);
#ifdef ARDUINO
      delay(1);
#endif
    }
  }

  for (int dist = 1;; ++dist) {
    const int fwd = clampedStart + dist;
    const int back = clampedStart - dist;
    if (fwd >= spineCount && back < 0) break;

    for (const int idx : {fwd, back}) {
      if (idx < 0 || idx >= spineCount) continue;
      if (output.results.size() >= maxResults) {
        output.truncated = true;
        break;
      }
      scanSpineRange(epub, *streamer, idx, 0, UINT32_MAX, output, maxResults, nullptr, nullptr, nullptr);
#ifdef ARDUINO
      delay(1);
#endif
    }
  }

#ifdef ARDUINO
  const int64_t elapsedMs = (esp_timer_get_time() - searchStartUs) / 1000;
  LOG_INF("SRCH", "Search for \"%s\" from spine %d+%u across %d spine items: %lld ms, %zu result(s)%s", query.c_str(),
          clampedStart, static_cast<unsigned>(startVisibleTextOffset), spineCount, elapsedMs, output.results.size(),
          output.truncated ? " (truncated)" : "");
#endif

  return !output.results.empty();
}
