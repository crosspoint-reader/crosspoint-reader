#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "MathConfig.h"
#include "MathTree.h"
#include "MathWord.h"

struct MathGlyph {
  int16_t advance = 0;
  int16_t top = 0;           // ink above the baseline
  int16_t bottom = 0;        // ink below the baseline; negative when the ink ends above it
  int16_t right = 0;         // ink right edge from the pen position
  uint16_t drawScale = 256;  // MathWord::Item::scale256 that draws the glyph at this size
};

// The font measurements layout needs. The reader implements it over its renderer and
// tests over fixed numbers.
class MathMetrics {
 public:
  virtual ~MathMetrics() = default;
  // Pixel size of the reader font's em.
  virtual int emPixels() const = 0;
  // Measures `cp` at scale256/256 of the reader font's size. Returns false when `font`
  // has no glyph for it; with `anyFont` the reader font answers through its fallbacks
  // and always returns true.
  virtual bool glyph(uint8_t font, uint32_t cp, uint8_t style, int scale256, bool anyFont, MathGlyph& out) const = 0;
};

// Lays out one formula in the manner of TeX: atoms with class-based spacing, three
// script sizes, fractions on the math axis, stretched fences.
//
// The work runs over flat arrays in two passes instead of recursing through the tree,
// because the chapter parser calls it deep inside expat on a task with a small stack.
class MathLayout {
 public:
  MathLayout(const MathTree& tree, const MathMetrics& metrics);
  ~MathLayout();

  // Appends the formula to `words` as math words, one for each piece that a line may
  // not split. A piece wider than maxWidth, or a formula taller than maxHeight, shrinks
  // the whole formula. Returns false and leaves `words` alone when the formula cannot
  // be laid out.
  bool layout(int maxWidth, int maxHeight, std::vector<std::string>& words);

 private:
  struct Box;
  struct WorkItem;

  const MathTree& tree_;
  const MathMetrics& metrics_;
  std::unique_ptr<Box[]> boxes_;
  std::unique_ptr<WorkItem[]> items_;
  uint16_t itemCount_ = 0;
  uint16_t itemCapacity_ = 0;
  bool failed_ = false;
  // Per script level: glyph scale, em, rule thickness, axis height, x-height.
  int scale_[3] = {};
  int em_[3] = {};
  int rule_[3] = {};
  int axis_[3] = {};
  int xHeight_[3] = {};

  bool run(int baseScale256);
  void assignStyles();
  void layoutNode(uint16_t index);
  void layoutToken(uint16_t index);
  void layoutRow(uint16_t index);
  void layoutSpace(uint16_t index);
  void layoutFraction(uint16_t index);
  void layoutRadical(uint16_t index);
  void layoutScripts(uint16_t index, uint16_t base, uint16_t sub, uint16_t sup);
  void layoutUnderOver(uint16_t index, uint16_t base, uint16_t under, uint16_t over);
  void layoutTable(uint16_t index);
  void layoutEnclose(uint16_t index);

  uint16_t childAt(uint16_t index, int position) const;
  bool isAccent(uint16_t parent, uint16_t script, bool under) const;
  bool isAlignmentTable(uint16_t table) const;
  uint32_t soleCodepoint(uint16_t index) const;
  bool resolveGlyph(uint32_t cp, uint8_t variant, bool italicByDefault, int scale256, MathWord::Item& item,
                    MathGlyph& glyph) const;
  void addItem(uint16_t owner, const MathWord::Item& item);
  void dropItems(uint16_t index);
  void shiftChildren(uint16_t index, int dx);
  void stretchFence(uint16_t index, int height);
  bool makeAccent(uint16_t index, int baseWidth, bool onAxis);
};
