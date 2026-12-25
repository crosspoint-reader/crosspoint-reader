#pragma once

#if __has_include(<sdkconfig.h>)
#include <sdkconfig.h>
#endif

// Loadable format modules need PSRAM that can also hold code.
// Everywhere else the code and the extra file types are left out of the build.
#if defined(BOARD_HAS_PSRAM) && !defined(SIMULATOR) && \
    (defined(CONFIG_IDF_TARGET_ESP32S3) || defined(CONFIG_IDF_TARGET_ESP32S31))
#define CROSSPOINT_BOOK_MODULES 1
#else
#define CROSSPOINT_BOOK_MODULES 0
#endif

// In the cache folder of a book whose text a module made: which module, and its style sheets, one a line.
inline constexpr char BOOK_MODULE_SIGNATURE_FILE[] = "/module.txt";

// Book files that a module reads. A PDF has pages with a fixed layout, the others have text to lay out.
struct BookModuleFormat {
  const char* extension;
  const char* module;
};
inline constexpr BookModuleFormat BOOK_MODULE_FORMATS[] = {{".md", "markdown"}, {".fb2", "fb2"},   {".mobi", "mobi"},
                                                           {".azw", "mobi"},    {".azw3", "mobi"}, {".prc", "mobi"},
                                                           {".pdf", "pdf"}};
