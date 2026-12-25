#pragma once

#include <Runtime.h>

namespace pdf {

struct Token {
  enum Kind : uint8_t { Number, Name, String, ArrayBegin, ArrayEnd, DictBegin, DictEnd, Operator };
  Kind kind;
  float number;
  const char* text;  // valid until the next token; not terminated
  uint32_t length;

  bool is(const char* word) const { return strlen(word) == length && !memcmp(word, text, length); }
};

// Tokens of a content stream or a CMap.
class Lexer {
 public:
  Lexer(const uint8_t* data, size_t bytes)
      : at(reinterpret_cast<const char*>(data)), end(reinterpret_cast<const char*>(data) + bytes) {}
  ~Lexer() { decoded.release(); }
  Lexer(const Lexer&) = delete;
  Lexer& operator=(const Lexer&) = delete;

  bool next(Token& token);

  const char* at;
  const char* end;

 private:
  void readName();
  void readString();
  void readHexString();

  cpm::Text decoded;
};

}  // namespace pdf
