#pragma once

struct InkFont {
  static inline int cachesFreed = 0;
  static inline int drawn = 0;
  static void drawPending() { ++drawn; }
  static void releaseCaches() { ++cachesFreed; }
};
