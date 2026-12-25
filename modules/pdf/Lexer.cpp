#include "Lexer.h"

namespace pdf {
namespace {

bool isSpace(char c) { return c == ' ' || (c >= '\t' && c <= '\r') || c == '\0'; }
bool isDelimiter(char c) {
  return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' ||
         c == '%';
}
int hexDigit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

}  // namespace

void Lexer::readName() {
  while (at < end && !isSpace(*at) && !isDelimiter(*at)) {
    if (*at == '#' && end - at > 2 && hexDigit(at[1]) >= 0 && hexDigit(at[2]) >= 0) {
      decoded.add(static_cast<char>(hexDigit(at[1]) << 4 | hexDigit(at[2])));
      at += 3;
    } else {
      decoded.add(*at++);
    }
  }
}

void Lexer::readString() {
  int depth = 1;
  while (at < end) {
    char c = *at++;
    if (c == '(') ++depth;
    if (c == ')' && !--depth) return;
    if (c == '\\' && at < end) {
      c = *at++;
      if (c >= '0' && c <= '7') {
        int value = c - '0';
        for (int i = 0; i < 2 && at < end && *at >= '0' && *at <= '7'; i++) value = value * 8 + (*at++ - '0');
        c = static_cast<char>(value);
      } else if (c == '\r' || c == '\n') {
        if (c == '\r' && at < end && *at == '\n') ++at;
        continue;
      } else {
        const char* escapes = "n\nr\rt\tb\bf\f";
        for (const char* escape = escapes; *escape; escape += 2) {
          if (*escape == c) {
            c = escape[1];
            break;
          }
        }
      }
    }
    decoded.add(c);
  }
}

void Lexer::readHexString() {
  int high = -1;
  while (at < end) {
    const char c = *at++;
    if (c == '>') break;
    const int digit = hexDigit(c);
    if (digit < 0) continue;
    if (high < 0) {
      high = digit;
    } else {
      decoded.add(static_cast<char>(high << 4 | digit));
      high = -1;
    }
  }
  if (high >= 0) decoded.add(static_cast<char>(high << 4));
}

bool Lexer::next(Token& token) {
  while (at < end) {
    if (*at == '%') {
      while (at < end && *at != '\n' && *at != '\r') ++at;
    } else if (isSpace(*at)) {
      ++at;
    } else {
      break;
    }
  }
  if (at >= end) return false;
  decoded.clear();
  token.number = 0;
  const char c = *at;
  if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.') {
    bool negative = false;
    while (at < end && (*at == '-' || *at == '+')) negative = *at++ == '-';
    float value = 0;
    for (; at < end && *at >= '0' && *at <= '9'; ++at) value = value * 10 + (*at - '0');
    if (at < end && *at == '.') {
      float unit = 0.1f;
      for (++at; at < end && *at >= '0' && *at <= '9'; ++at, unit /= 10) value += (*at - '0') * unit;
    }
    while (at < end && !isSpace(*at) && !isDelimiter(*at)) ++at;  // such as "0.0.1" or "12-3"
    token.kind = Token::Number;
    token.number = negative ? -value : value;
    return true;
  }
  ++at;
  token.text = at - 1;
  token.length = 1;
  switch (c) {
    case '/':
      token.kind = Token::Name;
      readName();
      break;
    case '(':
      token.kind = Token::String;
      readString();
      break;
    case '[':
      token.kind = Token::ArrayBegin;
      return true;
    case ']':
      token.kind = Token::ArrayEnd;
      return true;
    case '<':
      if (at < end && *at == '<') {
        ++at;
        token.kind = Token::DictBegin;
        return true;
      }
      token.kind = Token::String;
      readHexString();
      break;
    case '>':
      if (at < end && *at == '>') ++at;
      token.kind = Token::DictEnd;
      return true;
    default:
      token.kind = Token::Operator;
      if (!isDelimiter(c)) {
        while (at < end && !isSpace(*at) && !isDelimiter(*at)) ++at;
      }
      token.length = at - token.text;
      return true;
  }
  token.text = decoded.str();
  token.length = decoded.size;
  return true;
}

}  // namespace pdf
