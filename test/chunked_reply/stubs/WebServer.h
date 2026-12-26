#pragma once

#include <cstddef>
#include <string>

#define CONTENT_LENGTH_UNKNOWN (static_cast<size_t>(-1))

class WebServer {
 public:
  void setContentLength(size_t) {}
  void send(int, const char*, const char*) {}
  void sendContent(const char* s) { body += s; }
  void sendContent(const char* s, size_t len) { body.append(s, len); }

  std::string body;
};
