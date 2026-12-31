#pragma once

#include <Logging.h>
#include <Memory.h>
#include <Print.h>
#include <WebServer.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>

// Collects a streamed JSON reply into ~1 KB chunks. Each sendContent() is three
// socket writes; hundreds of tiny writes fill lwIP's send queue (errno 11) and
// stall the single-threaded server for seconds while other requests wait.
// A Print, so serializeJson() writes straight into the chunk buffer.
class ChunkedReply final : public Print {
 public:
  explicit ChunkedReply(WebServer& server) : server_(server) {}
  // Sends the success headers, or a 503 and returns false if the buffer does not fit in memory.
  bool begin() {
    buffer_ = makeUniqueNoThrow<char[]>(BUFFER_SIZE);
    if (!buffer_) {
      LOG_ERR("WEB", "OOM: %u byte reply buffer", static_cast<unsigned>(BUFFER_SIZE));
      server_.send(503, "application/json", "{\"error\":\"out of memory\"}");
      return false;
    }
    server_.setContentLength(CONTENT_LENGTH_UNKNOWN);
    server_.send(200, "application/json", "");
    return true;
  }
  using Print::write;
  // ArduinoJson writes string characters one at a time and leaves most control
  // characters raw, which browsers reject as invalid JSON.
  size_t write(uint8_t c) override {
    if (c >= 0x20) return write(&c, 1);
    char escaped[7];
    snprintf(escaped, sizeof(escaped), "\\u%04x", static_cast<unsigned>(c));
    write(reinterpret_cast<const uint8_t*>(escaped), sizeof(escaped) - 1);
    return 1;
  }
  size_t write(const uint8_t* data, size_t len) override {
    if (used_ + len > BUFFER_SIZE) flush();
    if (len >= BUFFER_SIZE) {
      server_.sendContent(reinterpret_cast<const char*>(data), len);
      return len;
    }
    memcpy(buffer_.get() + used_, data, len);
    used_ += len;
    return len;
  }
  void flush() override {
    if (used_ == 0) return;
    server_.sendContent(buffer_.get(), used_);
    used_ = 0;
  }
  // Ends the chunked stream after the buffered data.
  void end() {
    flush();
    server_.sendContent("");
  }

 private:
  static constexpr size_t BUFFER_SIZE = 1024;
  WebServer& server_;
  std::unique_ptr<char[]> buffer_;
  size_t used_ = 0;
};
