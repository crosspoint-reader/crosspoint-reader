#pragma once

#include <cstdint>

namespace piccoTlsMemory {

class HttpsScope final {
 public:
  explicit HttpsScope(bool usePsram);
  ~HttpsScope();
  HttpsScope(const HttpsScope&) = delete;
  HttpsScope& operator=(const HttpsScope&) = delete;

 private:
  const bool previous;
  uint32_t startedAt = 0;
};

}  // namespace piccoTlsMemory
