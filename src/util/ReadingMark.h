#pragma once

// Where "reader.progress" last fired, to tell when a book has been read on far
// enough for the next one. Going back and catching up again never fires it.
struct ReadingMark {
  static constexpr int EVERY_CHAPTER = 0;

  int spine = -1;  // -1: the place the book opened at is not known yet
  int progressBp = 0;

  // `every` is EVERY_CHAPTER or percentage points. A new chapter counts from its
  // second page: the first is often only passed on the way to another one.
  bool due(const int every, const int atSpine, const int page, const int atProgressBp) {
    if (spine < 0) {
      spine = atSpine;
      progressBp = atProgressBp;
      return false;
    }
    if (atProgressBp < progressBp) return false;
    const bool reached = every == EVERY_CHAPTER ? atSpine > spine && page > 0
                                                : atProgressBp / (every * 100) > progressBp / (every * 100);
    if (!reached) return false;
    spine = atSpine;
    progressBp = atProgressBp;
    return true;
  }
};
