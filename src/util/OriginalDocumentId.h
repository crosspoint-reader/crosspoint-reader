#pragma once

#include <string>

// The KOReader document ID an optimized EPUB was made from, read from the book's cache by path.
// Empty when the book is not an EPUB, has no cache, or stores no ID.
std::string storedOriginalDocumentId(const std::string& bookPath);
