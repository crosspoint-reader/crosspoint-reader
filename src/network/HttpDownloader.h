#pragma once
#include <HalStorage.h>

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

/**
 * HTTP client utility for fetching content and downloading files. Built on
 * esp_http_client: https is verified against the CA bundle, plain http is
 * used for local servers (transport is chosen from the URL scheme).
 */
class HttpDownloader {
 public:
  using ProgressCallback = std::function<void(size_t downloaded, size_t total)>;
  // Called with each body chunk as it arrives; return false to abort. Lets a
  // streaming parser consume the response without buffering the whole body.
  using DataCallback = std::function<bool(const uint8_t* data, size_t len)>;

  enum DownloadError {
    OK = 0,
    HTTP_ERROR,
    FILE_ERROR,
    ABORTED,
    UNAUTHORIZED,  // 401/403: callers holding a refreshable credential can retry
    // Returned only by downloadToFileResumable().
    SIZE_MISMATCH,  // entity length differs from ResumeOptions::expectedSize
    CRC_MISMATCH,   // body does not match ResumeOptions::expectedCrc32
  };

  struct ResumeOptions {
    size_t expectedSize = 0;  // 0 = unknown
    bool verifyCrc32 = false;
    uint32_t expectedCrc32 = 0;  // zlib CRC-32 of the complete file
    bool downgradeRedirectsToHttp = false;
  };

  // Pre-flight floor for starting a TLS transfer. Below this the session or
  // its ~17KB record buffer fails mid-stream (wolfSSL MEMORY_E) -- or an
  // interior allocation abort()s the device. Callers should check before
  // downloadToFile() and fail into their error UI instead.
  static constexpr uint32_t MIN_TLS_FREE_HEAP = 40000;
  static constexpr uint32_t MIN_TLS_MAX_ALLOC = 20000;

  using Header = std::pair<std::string, std::string>;

  /**
   * HTTP status of the last request, or 0 when it never got a response (DNS,
   * connect, TLS, timeout). fetchUrl() returns only success or failure; this
   * lets a caller tell a dead server from a catalog that wants a password.
   * Not thread-safe by design: one fetch runs at a time.
   */
  static int lastStatus();

  /**
   * True when the last answer came from a different origin (scheme, host or
   * port) than the URL asked for, after a redirect. Credentials are withheld
   * from such a hop, so a 401 there is not a wrong password.
   */
  static bool lastAnswerRedirected();

  /**
   * Content-Disposition header of the last downloadToFile() response whose
   * body arrived, or "" when the server sent none. Like lastStatus(), valid
   * until the next request.
   */
  static const std::string& lastContentDisposition();

  /**
   * Normalized server-provided filename of the last download: the final name
   * opdsServerFilename() selects from the response (filename* preferred over
   * filename, else an ".epub" URL segment), or "" when neither names a usable
   * file. downloadToFileResumable() persists it in the ".part" sidecar, so a
   * resumed transfer whose 206 omits Content-Disposition reports the same
   * name as the uninterrupted download would have. Valid until the next
   * request, like lastContentDisposition().
   */
  static const std::string& lastServerFilename();

  /**
   * Stream the response body to onData as it arrives, without buffering it.
   */
  static bool fetchUrl(const std::string& url, const DataCallback& onData, const std::string& username = "",
                       const std::string& password = "", const std::vector<Header>& headers = {});

  /**
   * Authentication and response inspection options for fetchUrl/postForm.
   * `bearer`, when set, sends "Authorization: Bearer <token>" and overrides
   * Basic credentials. `statusOut` receives the final HTTP status (0 when the
   * request never reached a response). `captureErrorBody` also streams a 401
   * response body to the callback — OPDS authentication documents are served
   * as 401 bodies.
   */
  struct FetchOptions {
    std::string username;
    std::string password;
    std::string bearer;
    // Accept header for content negotiation (e.g. preferring OPDS 2.0 JSON
    // from servers that also speak Atom); empty sends none.
    std::string accept;
    // Accept-Language header, so servers that localize the catalog return it
    // in the reader's UI language; empty sends none.
    std::string acceptLanguage;
    // Extra headers (per-server custom headers), sent to the starting origin only.
    std::vector<Header> headers;
    int* statusOut = nullptr;
    std::string* wwwAuthenticateOut = nullptr;
    bool captureErrorBody = false;
  };

  static bool fetchUrl(const std::string& url, const DataCallback& onData, const FetchOptions& options);

  /**
   * POST an application/x-www-form-urlencoded body (e.g. an OAuth token
   * request) and collect the response body (any status) into outResponse,
   * capped at a few KB. Returns true when the response status is 2xx.
   */
  static bool postForm(const std::string& url, const std::string& formBody, std::string& outResponse,
                       int* statusOut = nullptr);

  /**
   * Download a file to the SD card with optional credentials. `headers` are
   * added to the request (e.g. a Bearer Authorization), alongside any Basic
   * auth derived from username/password.
   *
   * downgradeRedirectsToHttp rewrites followed redirect targets from https to
   * http so the bulk transfer skips a second TLS session (and its ~17KB record
   * buffer — the OOM site on low-heap C3 boards).
   */
  static DownloadError downloadToFile(const std::string& url, const std::string& destPath,
                                      ProgressCallback progress = nullptr, const bool* cancelFlag = nullptr,
                                      const std::string& username = "", const std::string& password = "",
                                      const std::vector<Header>& headers = {}, bool downgradeRedirectsToHttp = false);

  /**
   * POST a body (e.g. an LCP license to the fulfillment service) and stream
   * the response to the SD card, staged through "<dest>.part" like
   * downloadToFile. Single attempt, no redirects or Range resume: the
   * endpoint is ours and answers directly.
   */
  static DownloadError postToFile(const std::string& url, const std::string& body, const std::string& contentType,
                                  const std::string& destPath, ProgressCallback progress = nullptr,
                                  const bool* cancelFlag = nullptr);

  /**
   * Like downloadToFile(), but a failed or cancelled transfer leaves its
   * "<destPath>.part" behind so a later call continues it with a Range request
   * instead of starting over (a dropped connection inside one call is already
   * resumed by freeink::fetchResumable).
   *
   * A "<destPath>.part.meta" sidecar records the source URL hash, the entity
   * length and a validator (strong ETag or Last-Modified, sent as If-Range, so
   * a changed entity comes back as a full 200 and restarts the file); a ".part"
   * without a matching sidecar is discarded, as is one whose sidecar has no
   * validator — without one, saved bytes cannot be tied to the entity the
   * server answers with now. The sidecar also records the normalized server
   * filename (see lastServerFilename()). A resume that reaches its body only
   * through a redirect is restarted from zero: the redirect target may be a
   * different resource than the one the prefix came from, even at the same
   * validator and length. The finished file is checked
   * against the optional expected size and CRC-32 before it replaces destPath.
   * Progress reports absolute bytes, including the resumed prefix.
   *
   * HTTP_ERROR, UNAUTHORIZED and ABORTED keep the ".part"; any other error
   * discards it. Same TLS heap pre-flight as downloadToFile().
   */
  static DownloadError downloadToFileResumable(const std::string& url, const std::string& destPath,
                                               const ResumeOptions& options, ProgressCallback progress = nullptr,
                                               const bool* cancelFlag = nullptr, const std::string& username = "",
                                               const std::string& password = "",
                                               const std::vector<Header>& headers = {});
};
