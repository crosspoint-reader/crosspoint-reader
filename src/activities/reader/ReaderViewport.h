#pragma once

#include <cstdint>

class GfxRenderer;

struct ReaderViewport {
  int top, right, bottom, left;  // margins, screen margin and status bar included
  uint16_t width;
  uint16_t height;
};

// The EPUB reader's text area for the renderer's current orientation, from the screen margin and the
// status bar settings. Home uses it with the reader's orientation to check a cached last page.
ReaderViewport readerViewport(const GfxRenderer& renderer, bool automaticPageTurnActive);

// Same, for the reader orientation in the settings. Restores the renderer's orientation.
ReaderViewport readerViewportForSettings(GfxRenderer& renderer);
