#pragma once
#include <OpdsTransport.h>

#include "network/HttpDownloader.h"

/**
 * Firmware implementation of the SDK OpdsClient's transport: streaming GET and
 * form POST over HttpDownloader, and URL joining through UrlUtils.
 */
class OpdsHttpTransport final : public freeink::opds::OpdsTransport {
 public:
  explicit OpdsHttpTransport(HttpDownloader::Route route) : route_(route) {}
  HttpDownloader::Route route() const { return route_; }

  freeink::opds::HttpResult get(const std::string& url, const freeink::opds::HttpAuth& auth, const char* accept,
                                const char* acceptLanguage, bool captureErrorBody,
                                const freeink::opds::OpdsDataSink& onChunk) override;

  bool postForm(const std::string& url, const std::string& body, std::string& outResponse, int& outStatus) override;

  std::string resolveUrl(const std::string& base, const std::string& ref) override;

 private:
  HttpDownloader::Route route_;
};
