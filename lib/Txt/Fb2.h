#pragma once

#include <Print.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// FictionBook 2 (.fb2) reader support. The book is converted to HTML on the fly and read through the same
// single-spine pipeline as TXT/MD; see Txt.cpp.
class Fb2 {
 public:
  struct TocItem {
    std::string title;
    std::string anchor;  // id of the section's <div> in the generated HTML
    uint8_t level;
    uint16_t chunk;  // index of the chunk (spine item) holding the section
  };

  struct Info {
    std::string title;
    std::string author;
    std::string language;
    std::string series;     // first <sequence> name, empty if none
    std::string coverPath;  // cover image extracted into the cache directory, empty if none
    std::vector<TocItem> toc;
    // The book is split into chunks at section starts so a chapter can be built without converting everything
    // before it. chunkStarts holds each chunk's byte offset in the .fb2 file; chunkStarts[0] is 0.
    std::vector<uint32_t> chunkStarts;
    uint32_t sourceSize = 0;
  };

  // Pass 1, run once when the cache is built: metadata, table of contents, and the embedded cover (saved as
  // cover.jpg / cover.png in cachePath). A malformed file yields whatever was parsed before the error.
  static bool scan(const std::string& filepath, const std::string& cachePath, Info& info);

  // Pass 2: stream one chunk of the book as HTML. Section ids match the anchors reported by scan(); links to
  // other chunks are written as c<N>.html#id using the id table scan() left in cachePath.
  static bool streamHtml(const std::string& filepath, const std::string& cachePath, const char* versionTag, int chunk,
                         Print& out);

  // Pictures stay inside the .fb2 as base64 and are decoded when the reader asks for one. scan() leaves an
  // index of them in cachePath; the chunk HTML refers to a picture as imagePrefix + id + extension.
  static constexpr const char* imagePrefix = "fb2img/";
  static bool isImageHref(const std::string& href) { return href.rfind(imagePrefix, 0) == 0; }
  static bool hasImageIndex(const std::string& cachePath);
  // Writes the decoded picture named by href. With allowEarlyStop a sink that stops accepting bytes (the image
  // size probe) is a normal end, as it is for pictures read out of an EPUB.
  static bool streamImage(const std::string& filepath, const std::string& cachePath, const std::string& href,
                          Print& out, bool allowEarlyStop);

  // Spine item name of a chunk ("c0.html") and the reverse; parseChunkHref returns 0 for unknown names.
  static std::string chunkHref(int chunk);
  static int parseChunkHref(const std::string& href);

  // Cover extracted by scan(), or an empty string.
  static std::string findCachedCover(const std::string& cachePath);

  // Encoding to force when the file's own declaration cannot be trusted: files with no declaration, or one
  // saying UTF-8, whose bytes are not valid UTF-8 (a common mislabel for Russian books). Returns nullptr to
  // keep whatever the file declares. data should be the first few KB.
  static const char* sniffEncoding(const uint8_t* data, size_t len);
};
