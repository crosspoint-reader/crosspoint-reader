#pragma once

namespace piccoTlsMemory {

class HttpsScope final {
 public:
  explicit HttpsScope(bool usePsram);
  ~HttpsScope();
  HttpsScope(const HttpsScope&) = delete;
  HttpsScope& operator=(const HttpsScope&) = delete;

 private:
  const bool previous;
};

}  // namespace piccoTlsMemory
