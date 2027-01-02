#pragma once

#include <FsHelpers.h>

#include <string>
#include <string_view>

namespace CoverImageRef {

// First reference to an image that cover generation can decode, in the text of a cover page or an
// SVG wrapper: xlink:href (SVG), then src (img), then href (SVG 2). Empty when there is none.
inline std::string_view find(const std::string_view document) {
  for (const std::string_view name :
       {std::string_view("xlink:href="), std::string_view("src="), std::string_view("href=")}) {
    auto pos = document.find(name);
    while (pos != std::string_view::npos) {
      // The whole attribute name only: src= also ends data-src=.
      const char before = pos > 0 ? document[pos - 1] : '\0';
      const bool wholeName = before == ' ' || before == '\t' || before == '\n' || before == '\r';
      pos += name.size();
      const char quote = pos < document.size() ? document[pos] : '\0';
      if (wholeName && (quote == '"' || quote == '\'')) {
        const auto end = document.find(quote, pos + 1);
        if (end == std::string_view::npos) break;
        auto ref = document.substr(pos + 1, end - pos - 1);
        ref = ref.substr(0, ref.find_first_of("?#"));
        if (FsHelpers::hasPngExtension(ref) || FsHelpers::hasJpgExtension(ref) || FsHelpers::hasGifExtension(ref)) {
          return ref;
        }
        pos = end + 1;
      }
      pos = document.find(name, pos);
    }
  }
  return {};
}

// `ref` as an archive path, resolved against the document that holds it. The document path is
// already decoded; only `ref` still carries URI escapes.
inline std::string resolve(const std::string& documentHref, std::string_view ref) {
  while (ref.substr(0, 2) == "./") ref.remove_prefix(2);
  const auto lastSlash = documentHref.rfind('/');
  std::string path = lastSlash == std::string::npos ? std::string{} : documentHref.substr(0, lastSlash + 1);
  path += FsHelpers::decodeUriEscapes(std::string(ref));
  return FsHelpers::normalisePath(path);
}

}  // namespace CoverImageRef
