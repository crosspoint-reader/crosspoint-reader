#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct CodepointInfo {
  uint32_t value;
  size_t byteOffset;
};

bool isLatinLetter(uint32_t cp);
bool isCyrillicLetter(uint32_t cp);

bool isAlphabetic(uint32_t cp);
bool isPunctuation(uint32_t cp);
bool isAsciiDigit(uint32_t cp);
bool isApostrophe(uint32_t cp);
bool isExplicitHyphen(uint32_t cp);
bool isSoftHyphen(uint32_t cp);
void trimSurroundingPunctuationAndFootnote(std::vector<CodepointInfo>& cps);
// Expects NFC text: ParsedText::addWord() composes every word before layout.
std::vector<CodepointInfo> collectCodepoints(const std::string& word);
