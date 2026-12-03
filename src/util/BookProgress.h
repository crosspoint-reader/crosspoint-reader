#pragma once

#include <string>

class GfxRenderer;

// Saved reading percentage, or -1 when unavailable. Never builds reading caches.
int loadBookProgress(const std::string& path, GfxRenderer& renderer);
