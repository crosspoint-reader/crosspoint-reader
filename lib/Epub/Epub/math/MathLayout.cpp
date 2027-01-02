#include "MathLayout.h"

#if CROSSPOINT_MATHML

#include <Memory.h>

#include <algorithm>
#include <climits>

namespace {

// TeX's atom classes. They decide the space between neighbours in a row.
enum Cls : uint8_t { Ord, Op, Bin, Rel, Open, Close, Punct, Inner, NoClass };

constexpr uint8_t FLAG_LARGE = 1;    // large operator: grows in display style
constexpr uint8_t FLAG_MOVABLE = 2;  // its limits become scripts outside display style
constexpr uint8_t FLAG_FENCE = 4;    // delimiter that can stretch vertically
constexpr uint8_t FLAG_ITALIC = 8;   // ends in a slanted glyph
constexpr uint8_t FLAG_INTEGRAL = 16;
constexpr uint8_t FLAG_CHAR = 32;  // one glyph at its natural size

constexpr uint8_t STYLE_BOLD = 1;
constexpr uint8_t STYLE_ITALIC = 2;

// Text, script and script-script sizes, as TeX's 10/7/5 point fonts rounded up a little
// so the smallest stays legible on a 220 dpi panel.
constexpr int LEVEL_SCALE[3] = {256, 184, 141};
// A formula too wide for the page shrinks no further than this.
constexpr int MIN_BASE_SCALE = 128;

// Space between a left and a right atom, TeXbook chapter 18:
// 0 none, 1 thin, 2 thin, 3 medium, 4 thick; 2-4 vanish in scripts.
constexpr char SPACING[8][9] = {
    "01340002",  // Ord
    "11040002",  // Op
    "33003003",  // Bin
    "44004004",  // Rel
    "00000000",  // Open
    "01340002",  // Close
    "22022222",  // Punct
    "21342022",  // Inner
};

int pairSpace(const uint8_t left, const uint8_t right, const int level, const int em) {
  if (left >= NoClass || right >= NoClass) return 0;
  const char code = SPACING[left][right];
  if (code == '0' || (level > 0 && code != '1')) return 0;
  // A mu is 1/18 em: thin 3, medium 4, thick 5.
  const int mu = code == '4' ? 5 : code == '3' ? 4 : 3;
  return (em * mu + 9) / 18;
}

int16_t clamp16(const int value) { return static_cast<int16_t>(std::clamp(value, -30000, 30000)); }

uint32_t nextCodepoint(const char*& cursor, const char* end) {
  const auto lead = static_cast<uint8_t>(*cursor++);
  if (lead < 0x80) return lead;
  int extra = lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : lead >= 0xC0 ? 1 : 0;
  uint32_t cp = extra == 3 ? lead & 0x07 : extra == 2 ? lead & 0x0F : lead & 0x1F;
  if (extra == 0) return 0xFFFD;
  while (extra-- > 0) {
    if (cursor >= end || (static_cast<uint8_t>(*cursor) & 0xC0) != 0x80) return 0xFFFD;
    cp = (cp << 6) | (static_cast<uint8_t>(*cursor++) & 0x3F);
  }
  return cp;
}

bool isInvisible(const uint32_t cp) { return (cp >= 0x2061 && cp <= 0x2064) || cp == 0x200B; }

struct OperatorInfo {
  uint8_t cls;
  uint8_t flags;
};

OperatorInfo operatorInfo(const uint32_t cp, const uint8_t form) {
  switch (cp) {
    case '(':
    case '[':
    case '{':
    case 0x27E8:
    case 0x2329:
    case 0x3008:
    case 0x230A:
    case 0x2308:
    case 0x27E6:
    case 0x27EA:
      return {Open, FLAG_FENCE};
    case ')':
    case ']':
    case '}':
    case 0x27E9:
    case 0x232A:
    case 0x3009:
    case 0x230B:
    case 0x2309:
    case 0x27E7:
    case 0x27EB:
      return {Close, FLAG_FENCE};
    case '|':
    case 0x2016:
      return {static_cast<uint8_t>(form == MathNode::Prefix    ? Open
                                   : form == MathNode::Postfix ? Close
                                                               : Ord),
              FLAG_FENCE};
    case 0x2223:
    case 0x2225:
      return {static_cast<uint8_t>(form == MathNode::Prefix    ? Open
                                   : form == MathNode::Postfix ? Close
                                                               : Rel),
              FLAG_FENCE};
    case ',':
    case ';':
      return {Punct, 0};
    case '+':
    case '-':
    case 0x2212:
    case 0xB1:
    case 0x2213:
      // A sign, not an operation, when it is written as a prefix.
      return {static_cast<uint8_t>(form == MathNode::Prefix ? Ord : Bin), 0};
    case 0xD7:
    case 0xF7:
    case 0xB7:
    case '*':
    case 0x2020:
    case 0x2021:
    case 0x2022:
      return {Bin, 0};
    case '=':
    case '<':
    case '>':
    case ':':
    case 0x27C2:
      return {Rel, 0};
    case 0x2026:
    case 0x22EE:
    case 0x22EF:
    case 0x22F0:
    case 0x22F1:
      return {Inner, 0};
    default:
      break;
  }
  if (isInvisible(cp)) return {NoClass, 0};
  if ((cp >= 0x220F && cp <= 0x2211) || (cp >= 0x22C0 && cp <= 0x22C3) || (cp >= 0x2A00 && cp <= 0x2A0A)) {
    return {Op, FLAG_LARGE | FLAG_MOVABLE};
  }
  if ((cp >= 0x222B && cp <= 0x2233) || (cp >= 0x2A0B && cp <= 0x2A1C)) return {Op, FLAG_LARGE | FLAG_INTEGRAL};
  if ((cp >= 0x2190 && cp <= 0x21FF) || (cp >= 0x27F0 && cp <= 0x27FF) || (cp >= 0x2900 && cp <= 0x297F)) {
    return {Rel, 0};
  }
  if ((cp >= 0x2214 && cp <= 0x2219) || (cp >= 0x2227 && cp <= 0x222A) || (cp >= 0x228C && cp <= 0x228E) ||
      (cp >= 0x2293 && cp <= 0x22A1) || (cp >= 0x22BB && cp <= 0x22BD) || (cp >= 0x22C4 && cp <= 0x22C7) ||
      (cp >= 0x22C9 && cp <= 0x22CC) || cp == 0x22CE || cp == 0x22CF || cp == 0x22D2 || cp == 0x22D3 ||
      (cp >= 0x2A1D && cp <= 0x2A65)) {
    return {Bin, 0};
  }
  if ((cp >= 0x2208 && cp <= 0x220D) || cp == 0x221D || (cp >= 0x2234 && cp <= 0x22FF) ||
      (cp >= 0x2A66 && cp <= 0x2AFF)) {
    return {Rel, 0};
  }
  return {Ord, 0};
}

MathWord::Shape fenceShape(const uint32_t cp) {
  switch (cp) {
    case '(':
      return MathWord::ParenLeft;
    case ')':
      return MathWord::ParenRight;
    case '[':
      return MathWord::BracketLeft;
    case ']':
      return MathWord::BracketRight;
    case '{':
      return MathWord::BraceLeft;
    case '}':
      return MathWord::BraceRight;
    case '|':
    case 0x2223:
      return MathWord::Bar;
    case 0x2016:
    case 0x2225:
      return MathWord::DoubleBar;
    case 0x27E8:
    case 0x2329:
    case 0x3008:
      return MathWord::AngleLeft;
    case 0x27E9:
    case 0x232A:
    case 0x3009:
      return MathWord::AngleRight;
    case 0x230A:
      return MathWord::FloorLeft;
    case 0x230B:
      return MathWord::FloorRight;
    case 0x2308:
      return MathWord::CeilLeft;
    case 0x2309:
      return MathWord::CeilRight;
    default:
      return MathWord::ShapeCount;
  }
}

enum AccentKind : uint8_t {
  AccentNone,
  AccentBar,
  AccentArrowRight,
  AccentArrowLeft,
  AccentArrowBoth,
  AccentHat,
  AccentTilde,
  AccentDot,
  AccentTwoDots,
  AccentThreeDots,
  AccentBraceOver,
  AccentBraceUnder,
  AccentGlyph,
};

// Marks drawn to the width of what they sit on. `spacing` receives the spacing form of
// a combining mark that is drawn from a font instead.
AccentKind accentKind(const uint32_t cp, uint32_t& spacing) {
  spacing = cp;
  switch (cp) {
    case 0xAF:
    case 0x2C9:
    case 0x304:
    case 0x305:
    case 0x203E:
    case 0x2015:
    case 0x2500:
    case '_':
    case 0x332:
      return AccentBar;
    case 0x2192:
    case 0x20D7:
    case 0x27F6:
    case 0x21C0:
      return AccentArrowRight;
    case 0x2190:
    case 0x20D6:
    case 0x27F5:
      return AccentArrowLeft;
    case 0x2194:
    case 0x20E1:
    case 0x27F7:
      return AccentArrowBoth;
    case '^':
    case 0x2C6:
    case 0x302:
      return AccentHat;
    case '~':
    case 0x2DC:
    case 0x303:
    case 0x223C:
      return AccentTilde;
    case 0x2D9:
    case 0x307:
      return AccentDot;
    case 0xA8:
    case 0x308:
      return AccentTwoDots;
    case 0x20DB:
      return AccentThreeDots;
    case 0x23DE:
      return AccentBraceOver;
    case 0x23DF:
      return AccentBraceUnder;
    case 0x30C:
      spacing = 0x2C7;
      return AccentGlyph;
    case 0x306:
      spacing = 0x2D8;
      return AccentGlyph;
    case 0x30A:
      spacing = 0x2DA;
      return AccentGlyph;
    case 0x301:
      spacing = 0xB4;
      return AccentGlyph;
    case 0x300:
      spacing = 0x60;
      return AccentGlyph;
    case 0x2C7:
    case 0x2D8:
    case 0x2DA:
    case 0xB4:
    case 0x60:
      return AccentGlyph;
    default:
      return AccentNone;
  }
}

// Position of a Greek letter in a Mathematical Alphanumeric Symbols alphabet, or -1.
int greekIndex(const uint32_t cp) {
  if (cp >= 0x391 && cp <= 0x3A9) return cp == 0x3A2 ? -1 : static_cast<int>(cp - 0x391);
  if (cp >= 0x3B1 && cp <= 0x3C9) return static_cast<int>(26 + cp - 0x3B1);
  switch (cp) {
    case 0x3F4:
      return 17;
    case 0x2207:
      return 25;
    case 0x2202:
      return 51;
    case 0x3F5:
      return 52;
    case 0x3D1:
      return 53;
    case 0x3F0:
      return 54;
    case 0x3D5:
      return 55;
    case 0x3F1:
      return 56;
    case 0x3D6:
      return 57;
    default:
      return -1;
  }
}

uint32_t greekFromIndex(const int index) {
  static constexpr uint16_t TAIL[] = {0x2202, 0x3F5, 0x3D1, 0x3F0, 0x3D5, 0x3F1, 0x3D6};
  if (index == 17) return 0x3F4;
  if (index < 25) return 0x391 + index;
  if (index == 25) return 0x2207;
  if (index < 51) return 0x3B1 + index - 26;
  return TAIL[index - 51];
}

enum LetterKind : uint8_t { Plain, Bold, Italic, BoldItalic, Script, Fraktur, DoubleStruck };

// The codepoint of a Latin letter in the script, fraktur or double-struck alphabet. The
// letters Unicode had encoded earlier sit in Letterlike Symbols.
uint32_t styledLatin(const uint8_t kind, const uint32_t letter) {
  struct Hole {
    char letter;
    uint16_t cp;
  };
  static constexpr Hole SCRIPT[] = {{'B', 0x212C}, {'E', 0x2130}, {'F', 0x2131}, {'H', 0x210B},
                                    {'I', 0x2110}, {'L', 0x2112}, {'M', 0x2133}, {'R', 0x211B},
                                    {'e', 0x212F}, {'g', 0x210A}, {'o', 0x2134}};
  static constexpr Hole FRAKTUR[] = {{'C', 0x212D}, {'H', 0x210C}, {'I', 0x2111}, {'R', 0x211C}, {'Z', 0x2128}};
  static constexpr Hole DOUBLE[] = {{'C', 0x2102}, {'H', 0x210D}, {'N', 0x2115}, {'P', 0x2119},
                                    {'Q', 0x211A}, {'R', 0x211D}, {'Z', 0x2124}};
  const Hole* holes = kind == Script ? SCRIPT : kind == Fraktur ? FRAKTUR : DOUBLE;
  const size_t count = kind == Script ? std::size(SCRIPT) : kind == Fraktur ? std::size(FRAKTUR) : std::size(DOUBLE);
  for (size_t i = 0; i < count; ++i) {
    if (static_cast<uint32_t>(holes[i].letter) == letter) return holes[i].cp;
  }
  const uint32_t start = kind == Script ? 0x1D49C : kind == Fraktur ? 0x1D504 : 0x1D538;
  return start + (letter <= 'Z' ? letter - 'A' : 26 + letter - 'a');
}

// Operators the math font draws even though the reader font has them, so that every
// operator of a formula sits on one axis.
bool isMathFontOperator(const uint32_t cp) {
  return cp == '+' || cp == '<' || cp == '=' || cp == '>' || cp == 0xB1 || cp == 0xD7 || cp == 0xF7 || cp == 0xB7 ||
         cp == 0x2212;
}

}  // namespace

struct MathLayout::Box {
  // Size, and position relative to the parent's origin (its left edge on its baseline).
  int32_t w = 0;
  int32_t x = 0;
  int16_t y = 0;
  int16_t asc = 0;
  int16_t desc = 0;
  int16_t ital = 0;  // how far a superscript moves right to clear a slanted glyph
  uint16_t itemStart = 0;
  uint16_t itemCount = 0;
  uint16_t seg = 0;
  uint8_t cls = Ord;
  uint8_t level = 0;
  uint8_t flags = 0;
  bool display = false;
  bool hidden = false;
};

struct MathLayout::WorkItem {
  MathWord::Item item;
  uint16_t owner = 0;
  bool dead = false;
};

MathLayout::MathLayout(const MathTree& tree, const MathMetrics& metrics) : tree_(tree), metrics_(metrics) {}

MathLayout::~MathLayout() = default;

uint16_t MathLayout::childAt(const uint16_t index, int position) const {
  uint16_t child = tree_.node(index).firstChild;
  while (child != MathNode::NONE && position-- > 0) child = tree_.node(child).nextSibling;
  return child;
}

bool MathLayout::isAccent(const uint16_t parent, const uint16_t script, const bool under) const {
  const MathNode& node = tree_.node(parent);
  const uint8_t given = under ? node.accentUnder : node.accent;
  if (given != MathNode::Unset) return given == MathNode::Yes;
  const MathNode& mark = tree_.node(script);
  return mark.type == MathNode::Operator && mark.accent == MathNode::Yes;
}

// The table of an aligned environment: a right-aligned column, then a left-aligned one.
bool MathLayout::isAlignmentTable(const uint16_t table) const {
  const uint16_t row = tree_.node(table).firstChild;
  if (row == MathNode::NONE) return false;
  const uint16_t first = tree_.node(row).firstChild;
  if (first == MathNode::NONE) return false;
  const uint16_t second = tree_.node(first).nextSibling;
  return second != MathNode::NONE && tree_.node(first).align == MathNode::AlignRight &&
         tree_.node(second).align == MathNode::AlignLeft;
}

uint32_t MathLayout::soleCodepoint(const uint16_t index) const {
  const std::string_view text = tree_.text(tree_.node(index));
  if (text.empty()) return 0;
  const char* cursor = text.data();
  const char* end = cursor + text.size();
  const uint32_t cp = nextCodepoint(cursor, end);
  return cursor == end ? cp : 0;
}

void MathLayout::addItem(const uint16_t owner, const MathWord::Item& item) {
  if (itemCount_ >= itemCapacity_) {
    failed_ = true;
    return;
  }
  WorkItem& slot = items_[itemCount_++];
  slot.item = item;
  slot.owner = owner;
  slot.dead = false;
  boxes_[owner].itemCount++;
}

// Forgets what `index` drew so far; what it adds next replaces it.
void MathLayout::dropItems(const uint16_t index) {
  Box& box = boxes_[index];
  for (uint16_t i = 0; i < box.itemCount; ++i) items_[box.itemStart + i].dead = true;
  box.itemStart = itemCount_;
  box.itemCount = 0;
}

void MathLayout::shiftChildren(const uint16_t index, const int dx) {
  for (uint16_t child = tree_.node(index).firstChild; child != MathNode::NONE; child = tree_.node(child).nextSibling) {
    boxes_[child].x += dx;
  }
}

bool MathLayout::resolveGlyph(const uint32_t cp, const uint8_t variant, const bool italicByDefault, const int scale256,
                              MathWord::Item& item, MathGlyph& glyph) const {
  uint32_t base = cp;
  int kind = -1;
  if (cp >= 0x1D400 && cp <= 0x1D7FF) {
    // Mathematical Alphanumeric Symbols: a letter and its style in one codepoint.
    static constexpr uint8_t LATIN[13] = {Bold,    Italic, BoldItalic, Script, Script,     Fraktur, DoubleStruck,
                                          Fraktur, Plain,  Bold,       Italic, BoldItalic, Plain};
    static constexpr uint8_t GREEK[5] = {Bold, Italic, BoldItalic, Bold, BoldItalic};
    static constexpr uint8_t DIGIT[5] = {Bold, DoubleStruck, Plain, Bold, Plain};
    if (cp < 0x1D6A4) {
      const uint32_t offset = cp - 0x1D400;
      const uint32_t letter = offset % 52;
      kind = LATIN[offset / 52];
      base = letter < 26 ? 'A' + letter : 'a' + letter - 26;
    } else if (cp == 0x1D6A4 || cp == 0x1D6A5) {
      kind = Italic;
      base = cp == 0x1D6A4 ? 0x131 : 0x237;
    } else if (cp >= 0x1D6A8 && cp < 0x1D6A8 + 5 * 58) {
      const uint32_t offset = cp - 0x1D6A8;
      kind = GREEK[offset / 58];
      base = greekFromIndex(static_cast<int>(offset % 58));
    } else if (cp >= 0x1D7CE) {
      const uint32_t offset = cp - 0x1D7CE;
      kind = DIGIT[offset / 10];
      base = '0' + offset % 10;
    }
  } else if (cp == 0x210E) {
    // Planck constant: the italic h, encoded before the italic alphabet was.
    kind = Italic;
    base = 'h';
  }
  const bool latin = (base >= 'A' && base <= 'Z') || (base >= 'a' && base <= 'z');
  const bool digit = base >= '0' && base <= '9';
  const int greek = greekIndex(base);
  if (kind < 0) {
    switch (variant) {
      case MathNode::VariantNormal:
        kind = Plain;
        break;
      case MathNode::VariantBold:
        kind = Bold;
        break;
      case MathNode::VariantItalic:
        kind = Italic;
        break;
      case MathNode::VariantBoldItalic:
        kind = BoldItalic;
        break;
      case MathNode::VariantDoubleStruck:
        kind = DoubleStruck;
        break;
      case MathNode::VariantScript:
        kind = Script;
        break;
      case MathNode::VariantFraktur:
        kind = Fraktur;
        break;
      default:
        // A one-letter identifier is a variable: italic, as are lowercase Greek letters.
        kind = italicByDefault && (latin || (greek >= 26 && greek != 51)) ? Italic : Plain;
        break;
    }
  }
  uint8_t style =
      (kind == Bold || kind == BoldItalic ? STYLE_BOLD : 0) | (kind == Italic || kind == BoldItalic ? STYLE_ITALIC : 0);
  item.kind = MathWord::Item::Glyph;
  const auto tryFont = [&](const uint8_t font, const uint32_t code, const uint8_t fontStyle) {
    if (!metrics_.glyph(font, code, fontStyle, scale256, false, glyph)) return false;
    item.font = font;
    item.cp = code;
    item.style = fontStyle;
    item.scale256 = glyph.drawScale;
    return true;
  };
  if (kind >= Script) {
    const uint32_t styled = latin                           ? styledLatin(static_cast<uint8_t>(kind), base)
                            : digit && kind == DoubleStruck ? 0x1D7D8 + base - '0'
                                                            : 0;
    if (styled != 0 && tryFont(MathWord::MathFont, styled, 0)) return true;
    style = kind == Script ? STYLE_ITALIC : STYLE_BOLD;
  }
  if (greek >= 0) {
    if (tryFont(MathWord::ReaderFont, base, style)) return true;
    if (style == (STYLE_BOLD | STYLE_ITALIC) && tryFont(MathWord::MathFont, 0x1D71C + greek, 0)) return true;
    if ((style & STYLE_ITALIC) && tryFont(MathWord::MathFont, 0x1D6E2 + greek, 0)) return true;
    if (style == STYLE_BOLD && tryFont(MathWord::MathFont, 0x1D6A8 + greek, 0)) return true;
    if (tryFont(MathWord::MathFont, base, 0)) return true;
  } else if (base < 0x2030 && !isMathFontOperator(base)) {
    if (tryFont(MathWord::ReaderFont, base, style)) return true;
    if (tryFont(MathWord::MathFont, base, 0)) return true;
  } else {
    if (tryFont(MathWord::MathFont, base, 0)) return true;
    if (tryFont(MathWord::ReaderFont, base, style)) return true;
  }
  // Neither font has it: the reader font's fallbacks draw it or its missing-glyph mark.
  item.font = MathWord::ReaderFont;
  item.cp = base;
  item.style = style;
  metrics_.glyph(MathWord::ReaderFont, base, style, scale256, true, glyph);
  item.scale256 = glyph.drawScale;
  return false;
}

void MathLayout::layoutToken(const uint16_t index) {
  const MathNode& node = tree_.node(index);
  Box& box = boxes_[index];
  const std::string_view text = tree_.text(node);
  box.itemStart = itemCount_;
  box.itemCount = 0;
  const uint32_t sole = soleCodepoint(index);
  box.cls = Ord;
  if (node.type == MathNode::Operator) {
    if (sole != 0) {
      const OperatorInfo info = operatorInfo(sole, node.form);
      box.cls = info.cls;
      box.flags = info.flags;
    } else if (text.empty()) {
      box.cls = NoClass;
    } else {
      // A named operator: lim, max, det.
      box.cls = Op;
      box.flags = FLAG_MOVABLE;
    }
  }
  const int level = box.level;
  int scale = scale_[level];
  const bool large = (box.flags & FLAG_LARGE) != 0;
  if (large && box.display) scale = scale * ((box.flags & FLAG_INTEGRAL) ? 448 : 358) / 256;
  const bool italicByDefault = node.type == MathNode::Ident && sole != 0;
  int pen = 0;
  int top = INT_MIN;
  int bottom = INT_MIN;
  const char* cursor = text.data();
  const char* end = cursor + text.size();
  MathGlyph glyph;
  MathWord::Item item;
  while (cursor < end) {
    const uint32_t cp = nextCodepoint(cursor, end);
    if (isInvisible(cp)) continue;
    box.ital = 0;
    box.flags &= ~FLAG_ITALIC;
    if (cp == ' ' || cp == 0xA0) {
      metrics_.glyph(MathWord::ReaderFont, ' ', 0, scale, true, glyph);
      pen += glyph.advance;
      continue;
    }
    resolveGlyph(cp, node.variant, italicByDefault, scale, item, glyph);
    item.x = clamp16(pen);
    item.y = 0;
    addItem(index, item);
    pen += glyph.advance;
    top = std::max<int>(top, glyph.top);
    bottom = std::max<int>(bottom, glyph.bottom);
    if (item.style & STYLE_ITALIC) {
      box.flags |= FLAG_ITALIC;
      box.ital = clamp16(std::max(0, glyph.right - glyph.advance) + std::max(1, em_[level] / 16));
    }
  }
  if (top == INT_MIN) top = bottom = 0;
  if (large) {
    // Large operators hang centred on the axis whatever the font's own placement is.
    const int shift = (top - bottom) / 2 - axis_[level];
    for (uint16_t i = 0; i < box.itemCount; ++i) items_[box.itemStart + i].item.y = clamp16(shift);
    top -= shift;
    bottom += shift;
  }
  box.w = pen;
  box.asc = clamp16(top);
  box.desc = clamp16(bottom);
  if (box.itemCount == 1 && !large) box.flags |= FLAG_CHAR;
  if ((box.flags & FLAG_FENCE) && node.stretchy != MathNode::No && node.minSize != MathNode::NO_LENGTH) {
    const int wanted = node.minSize * em_[level] / 1000;
    if (wanted > box.asc + box.desc + std::max(1, em_[level] / 12)) stretchFence(index, wanted);
  }
}

// Redraws a delimiter `height` pixels tall, centred on the axis.
void MathLayout::stretchFence(const uint16_t index, const int height) {
  Box& box = boxes_[index];
  const int level = box.level;
  const int em = em_[level];
  const int rule = rule_[level];
  const uint32_t cp = soleCodepoint(index);
  const MathWord::Shape shape = fenceShape(cp);
  const int top = -(axis_[level] + (height + 1) / 2);
  box.flags &= ~FLAG_CHAR;
  if (shape == MathWord::ShapeCount) {
    // No drawn form: enlarge the glyph.
    MathWord::Item item;
    MathGlyph glyph;
    resolveGlyph(cp, MathNode::VariantNormal, false, scale_[level], item, glyph);
    const int natural = std::max(1, glyph.top + glyph.bottom);
    const int scale = scale_[level] * std::min(768, height * 256 / natural) / 256;
    resolveGlyph(cp, MathNode::VariantNormal, false, scale, item, glyph);
    const int shift = (glyph.top - glyph.bottom) / 2 - axis_[level];
    dropItems(index);
    item.x = 0;
    item.y = clamp16(shift);
    addItem(index, item);
    box.w = glyph.advance;
    box.asc = clamp16(glyph.top - shift);
    box.desc = clamp16(glyph.bottom + shift);
    return;
  }
  int width = 0;
  int pad = std::max(1, em / 14);
  switch (shape) {
    case MathWord::ParenLeft:
    case MathWord::ParenRight:
      width = std::clamp(em / 5 + height / 18, 4, std::max(4, em / 2));
      break;
    case MathWord::BraceLeft:
    case MathWord::BraceRight:
      width = std::clamp(em / 3 + height / 24, 6, std::max(6, em * 5 / 8));
      break;
    case MathWord::Bar:
      width = rule;
      pad = std::max(2, em / 8);
      break;
    case MathWord::DoubleBar:
      width = 2 * rule + std::max(2, rule + 1);
      pad = std::max(2, em / 8);
      break;
    case MathWord::AngleLeft:
    case MathWord::AngleRight:
      width = std::clamp(em / 5 + height / 12, 4, std::max(4, em / 2));
      break;
    default:
      width = std::max(4, em / 4);
      break;
  }
  dropItems(index);
  MathWord::Item item;
  item.kind = MathWord::Item::ShapeItem;
  item.shape = shape;
  item.x = clamp16(pad);
  item.y = clamp16(top);
  item.w = clamp16(width);
  item.h = clamp16(height);
  item.scale256 = static_cast<uint16_t>(rule);
  addItem(index, item);
  box.w = width + 2 * pad;
  box.asc = clamp16(-top);
  box.desc = clamp16(height + top);
  box.ital = 0;
}

// Redraws a one-character operator as the mark it stands for over or under something
// `baseWidth` wide: a bar, an arrow, a hat, dots, a brace. The mark's box sits on its
// baseline, or is centred on the axis with `onAxis`. Returns false for other characters.
bool MathLayout::makeAccent(const uint16_t index, const int baseWidth, const bool onAxis) {
  const uint32_t cp = soleCodepoint(index);
  uint32_t spacing = 0;
  const AccentKind kind = cp == 0 ? AccentNone : accentKind(cp, spacing);
  if (kind == AccentNone) return false;
  Box& box = boxes_[index];
  const int level = box.level;
  const int em = em_[level];
  const int rule = rule_[level];
  dropItems(index);
  MathWord::Item item;
  int width = 0;
  int height = 0;
  switch (kind) {
    case AccentBar:
      width = std::max(baseWidth, em / 3);
      height = rule;
      item.kind = MathWord::Item::Rect;
      item.y = clamp16(-height);
      item.w = clamp16(width);
      item.h = clamp16(height);
      addItem(index, item);
      break;
    case AccentDot:
    case AccentTwoDots:
    case AccentThreeDots: {
      const int dot = std::max(2, (em + 5) / 11);
      const int dots = kind == AccentDot ? 1 : kind == AccentTwoDots ? 2 : 3;
      width = dot * (2 * dots - 1);
      height = dot;
      item.kind = MathWord::Item::Rect;
      item.y = clamp16(-dot);
      item.w = clamp16(dot);
      item.h = clamp16(dot);
      for (int i = 0; i < dots; ++i) {
        item.x = clamp16(2 * dot * i);
        addItem(index, item);
      }
      break;
    }
    case AccentGlyph: {
      MathGlyph glyph;
      resolveGlyph(spacing, MathNode::VariantNormal, false, scale_[level], item, glyph);
      width = glyph.advance;
      height = std::max(1, glyph.top + glyph.bottom);
      // Fonts draw these marks at x-height; move the ink down onto the baseline.
      item.y = clamp16(-glyph.bottom);
      addItem(index, item);
      break;
    }
    default: {
      item.kind = MathWord::Item::ShapeItem;
      item.scale256 = static_cast<uint16_t>(rule);
      if (kind == AccentHat || kind == AccentTilde) {
        item.shape = kind == AccentHat ? MathWord::Hat : MathWord::Tilde;
        width = std::max(baseWidth * 7 / 8, em * 3 / 8);
        height = kind == AccentHat ? std::clamp(em / 7 + width / 12, 4, std::max(4, em / 3))
                                   : std::clamp(em / 5 + width / 16, 5, std::max(5, em * 2 / 5));
      } else if (kind == AccentBraceOver || kind == AccentBraceUnder) {
        item.shape = kind == AccentBraceOver ? MathWord::BraceOver : MathWord::BraceUnder;
        width = std::max(baseWidth, em);
        height = std::max(7, em / 3);
      } else {
        item.shape = kind == AccentArrowRight  ? MathWord::ArrowRight
                     : kind == AccentArrowLeft ? MathWord::ArrowLeft
                                               : MathWord::ArrowBoth;
        width = std::max(baseWidth, em / 2);
        height = std::max(5, em / 4) | 1;
      }
      item.y = clamp16(-height);
      item.w = clamp16(width);
      item.h = clamp16(height);
      addItem(index, item);
      break;
    }
  }
  box.w = width;
  box.asc = clamp16(height);
  box.desc = 0;
  box.ital = 0;
  box.flags = 0;
  if (onAxis) {
    const int shift = axis_[level] - height / 2;
    for (uint16_t i = 0; i < box.itemCount; ++i) {
      MathWord::Item& placed = items_[box.itemStart + i].item;
      placed.y = clamp16(placed.y - shift);
    }
    box.asc = clamp16(height + shift);
    box.desc = clamp16(std::max(0, -shift));
  }
  return true;
}

void MathLayout::layoutSpace(const uint16_t index) {
  Box& box = boxes_[index];
  box.w = tree_.node(index).width * em_[box.level] / 1000;
  box.cls = NoClass;
}

// Sets the children side by side with TeX's spacing between atom classes.
void MathLayout::layoutRow(const uint16_t index) {
  const MathNode& node = tree_.node(index);
  Box& box = boxes_[index];
  const int level = box.level;
  const int em = em_[level];
  const int axis = axis_[level];

  uint16_t first = MathNode::NONE;
  uint16_t last = MathNode::NONE;
  int counted = 0;
  for (uint16_t c = node.firstChild; c != MathNode::NONE; c = tree_.node(c).nextSibling) {
    if (boxes_[c].cls == NoClass) continue;
    if (first == MathNode::NONE) first = c;
    last = c;
    counted++;
  }

  // Classes: an operator's form follows from its place in the row, and a binary
  // operator with nothing to operate on is an ordinary symbol.
  uint16_t prev = MathNode::NONE;
  int above = 0;
  int below = 0;
  bool anyFence = false;
  for (uint16_t c = node.firstChild; c != MathNode::NONE; c = tree_.node(c).nextSibling) {
    Box& child = boxes_[c];
    if (child.cls == NoClass) continue;
    const MathNode& childNode = tree_.node(c);
    const bool isOperator = childNode.type == MathNode::Operator;
    if (isOperator && childNode.form == MathNode::FormUnset && counted > 1) {
      const uint32_t cp = soleCodepoint(c);
      if (cp != 0) {
        const uint8_t form = c == first ? MathNode::Prefix : c == last ? MathNode::Postfix : MathNode::Infix;
        child.cls = operatorInfo(cp, form).cls;
      }
    }
    if (isOperator && child.cls == Close) {
      // TeX converters mark both bars of |x| and \|x\| as closing. A bar with nothing
      // to close opens instead, which gives "= |x|" its space after the relation.
      const uint32_t cp = soleCodepoint(c);
      const uint8_t before = prev == MathNode::NONE ? static_cast<uint8_t>(Open) : boxes_[prev].cls;
      if ((cp == '|' || cp == 0x2016) &&
          (before == Bin || before == Op || before == Rel || before == Open || before == Punct)) {
        child.cls = Open;
      }
    }
    if (child.cls == Bin) {
      const uint8_t before = prev == MathNode::NONE ? static_cast<uint8_t>(Open) : boxes_[prev].cls;
      if (before == Bin || before == Op || before == Rel || before == Open || before == Punct) child.cls = Ord;
    } else if ((child.cls == Rel || child.cls == Close || child.cls == Punct) && prev != MathNode::NONE &&
               boxes_[prev].cls == Bin) {
      boxes_[prev].cls = Ord;
    }
    prev = c;
    if (isOperator && (child.flags & FLAG_FENCE) && childNode.stretchy != MathNode::No) {
      anyFence = true;
    } else {
      above = std::max(above, child.asc - axis);
      below = std::max(below, child.desc + axis);
    }
  }
  if (counted > 1 && boxes_[last].cls == Bin) boxes_[last].cls = Ord;

  // Fences grow to cover what they enclose, less TeX's allowed shortfall.
  if (anyFence && counted > 1) {
    const int full = 2 * std::max(above, below);
    const int target = std::max(full * 231 / 256, full - em * 2 / 5);
    for (uint16_t c = node.firstChild; c != MathNode::NONE; c = tree_.node(c).nextSibling) {
      Box& child = boxes_[c];
      const MathNode& childNode = tree_.node(c);
      if (childNode.type != MathNode::Operator || !(child.flags & FLAG_FENCE) || childNode.stretchy == MathNode::No) {
        continue;
      }
      int height = target;
      if (childNode.minSize != MathNode::NO_LENGTH) height = std::max(height, childNode.minSize * em / 1000);
      if (childNode.maxSize != MathNode::NO_LENGTH) height = std::min(height, childNode.maxSize * em / 1000);
      if (height > child.asc + child.desc + std::max(1, em / 12)) stretchFence(c, height);
    }
  }

  int x = 0;
  int asc = 0;
  int desc = 0;
  prev = MathNode::NONE;
  for (uint16_t c = node.firstChild; c != MathNode::NONE; c = tree_.node(c).nextSibling) {
    Box& child = boxes_[c];
    if (child.cls != NoClass) {
      if (prev != MathNode::NONE) {
        const Box& left = boxes_[prev];
        const MathNode& leftNode = tree_.node(prev);
        const MathNode& rightNode = tree_.node(c);
        int space = pairSpace(left.cls, child.cls, level, em);
        // lspace and rspace replace the space an operator brings, and add to the rest.
        const bool leftSet = leftNode.type == MathNode::Operator && leftNode.rspace != MathNode::NO_LENGTH;
        const bool rightSet = rightNode.type == MathNode::Operator && rightNode.lspace != MathNode::NO_LENGTH;
        if (child.cls == Bin || child.cls == Rel) {
          if (rightSet) space = rightNode.lspace * em / 1000;
        } else if (left.cls == Bin || left.cls == Rel || left.cls == Punct) {
          if (leftSet) space = leftNode.rspace * em / 1000;
        } else {
          if (leftSet) space += leftNode.rspace * em / 1000;
          if (rightSet) space += rightNode.lspace * em / 1000;
        }
        x += space;
      }
      prev = c;
    }
    child.x = x;
    child.y = 0;
    x += child.w;
    asc = std::max<int>(asc, child.asc);
    desc = std::max<int>(desc, child.desc);
  }
  box.w = x;
  box.asc = clamp16(asc);
  box.desc = clamp16(desc);
  box.ital = 0;
  box.flags = 0;
  if (counted == 1) {
    // A wrapper around one atom is that atom.
    const Box& only = boxes_[first];
    box.cls = only.cls;
    box.flags = only.flags & ~FLAG_FENCE;
    if (first == node.lastChild) box.ital = only.ital;
  } else if (counted > 1 && boxes_[first].cls == Open && boxes_[last].cls == Close &&
             tree_.node(first).stretchy == MathNode::Yes) {
    box.cls = Inner;
  } else {
    box.cls = Ord;
  }
}

void MathLayout::layoutFraction(const uint16_t index) {
  const MathNode& node = tree_.node(index);
  Box& box = boxes_[index];
  const uint16_t numerator = node.firstChild;
  const uint16_t denominator = numerator == MathNode::NONE ? MathNode::NONE : tree_.node(numerator).nextSibling;
  box.itemStart = itemCount_;
  box.itemCount = 0;
  box.cls = Ord;
  if (denominator == MathNode::NONE) {
    if (numerator != MathNode::NONE) {
      box.w = boxes_[numerator].w;
      box.asc = boxes_[numerator].asc;
      box.desc = boxes_[numerator].desc;
    }
    return;
  }
  Box& top = boxes_[numerator];
  Box& bottom = boxes_[denominator];
  const int level = box.level;
  const int em = em_[level];
  const int rule = node.noBar ? 0 : rule_[level];
  const int axis = axis_[level];
  // TeX: the gap to the bar is three rules in display style and one in text, and both
  // parts keep a minimum distance so that rows of fractions line up.
  const int gap = box.display ? std::max(3, 3 * rule_[level]) : std::max(2, rule_[level]);
  const int up = std::max(axis + rule / 2 + gap + top.desc, em * (box.display ? 173 : 101) / 256);
  const int down = std::max(-axis + (rule + 1) / 2 + gap + bottom.asc, em * (box.display ? 176 : 88) / 256);
  const int side = std::max(1, em / 12);
  const int overhang = std::max(1, em / 14);
  const int inner = std::max(top.w, bottom.w) + 2 * overhang;
  top.x = side + (inner - top.w) / 2;
  top.y = clamp16(-up);
  bottom.x = side + (inner - bottom.w) / 2;
  bottom.y = clamp16(down);
  if (rule > 0) {
    MathWord::Item bar;
    bar.kind = MathWord::Item::Rect;
    bar.x = clamp16(side);
    bar.y = clamp16(-axis - rule / 2);
    bar.w = clamp16(inner);
    bar.h = clamp16(rule);
    addItem(index, bar);
  }
  box.w = inner + 2 * side;
  box.asc = clamp16(up + top.asc);
  box.desc = clamp16(down + bottom.desc);
}

void MathLayout::layoutRadical(const uint16_t index) {
  const MathNode& node = tree_.node(index);
  Box& box = boxes_[index];
  const bool isRoot = node.type == MathNode::Root;
  const uint16_t radicand = isRoot ? node.firstChild : MathNode::NONE;
  const uint16_t degree = radicand == MathNode::NONE ? MathNode::NONE : tree_.node(radicand).nextSibling;
  int contentWidth = 0;
  int contentAsc = 0;
  int contentDesc = 0;
  if (!isRoot) {
    layoutRow(index);
    contentWidth = box.w;
    contentAsc = box.asc;
    contentDesc = box.desc;
  } else if (radicand != MathNode::NONE) {
    contentWidth = boxes_[radicand].w;
    contentAsc = boxes_[radicand].asc;
    contentDesc = boxes_[radicand].desc;
  }
  const int level = box.level;
  const int em = em_[level];
  const int rule = rule_[level];
  const int gap = rule + (box.display ? xHeight_[level] / 4 : std::max(1, rule / 4));
  const int height = std::max(contentAsc + gap + rule, em * 3 / 4);
  const int depth = std::max(contentDesc + std::max(1, rule / 2), em / 8);
  const int total = height + depth;
  const int surd = std::max(6, em / 2 + total / 16);
  const int pad = std::max(1, em / 16);
  int left = 0;
  int asc = height + rule;
  if (degree != MathNode::NONE) {
    // The degree sits in the crook of the sign, five eighths of the way up.
    Box& small = boxes_[degree];
    left = std::max(0, static_cast<int>(small.w) - surd * 5 / 8);
    small.x = 0;
    small.y = clamp16(depth - total * 5 / 8 - small.desc);
    asc = std::max(asc, small.asc - small.y);
  }
  box.itemStart = itemCount_;
  box.itemCount = 0;
  MathWord::Item item;
  item.kind = MathWord::Item::ShapeItem;
  item.shape = MathWord::Surd;
  item.x = clamp16(left);
  item.y = clamp16(-height);
  item.w = clamp16(surd);
  item.h = clamp16(total);
  item.scale256 = static_cast<uint16_t>(rule);
  addItem(index, item);
  item = MathWord::Item{};
  item.kind = MathWord::Item::Rect;
  item.x = clamp16(left + surd - rule);
  item.y = clamp16(-height);
  item.w = clamp16(contentWidth + 2 * pad + rule);
  item.h = clamp16(rule);
  addItem(index, item);
  const int contentX = left + surd + pad;
  if (isRoot) {
    if (radicand != MathNode::NONE) {
      boxes_[radicand].x = contentX;
      boxes_[radicand].y = 0;
    }
  } else {
    shiftChildren(index, contentX);
  }
  box.w = contentX + contentWidth + pad + std::max(1, em / 18);
  box.asc = clamp16(asc);
  box.desc = clamp16(depth);
  box.cls = Ord;
  box.flags = 0;
  box.ital = 0;
}

void MathLayout::layoutScripts(const uint16_t index, const uint16_t base, const uint16_t sub, const uint16_t sup) {
  Box& box = boxes_[index];
  box.cls = Ord;
  if (base == MathNode::NONE) return;
  Box& nucleus = boxes_[base];
  const int level = box.level;
  const int em = em_[level];
  const int scriptEm = em_[std::min(2, level + 1)];
  const int xHeight = xHeight_[level];
  nucleus.x = 0;
  nucleus.y = 0;
  int right = nucleus.w;
  int asc = nucleus.asc;
  int desc = nucleus.desc;
  int up = 0;
  int down = 0;
  // Shifts after TeXbook appendix G rule 18, with the font parameters of Computer Modern.
  // Scripts on a single character ignore its height, so that a^2 and b^2 match.
  const bool onCharacter = (nucleus.flags & FLAG_CHAR) != 0;
  if (sup != MathNode::NONE) {
    const Box& script = boxes_[sup];
    up = std::max({onCharacter ? 0 : nucleus.asc - scriptEm * 99 / 256, em * (box.display ? 106 : 93) / 256,
                   script.desc + xHeight / 4});
  }
  if (sub != MathNode::NONE) {
    const Box& script = boxes_[sub];
    down = std::max({onCharacter ? 0 : nucleus.desc + scriptEm * 13 / 256, em * (sup != MathNode::NONE ? 63 : 38) / 256,
                     script.asc - xHeight * 4 / 5});
  }
  if (sup != MathNode::NONE && sub != MathNode::NONE) {
    const int clearance = (up - boxes_[sup].desc) - (boxes_[sub].asc - down);
    const int wanted = 4 * rule_[level];
    if (clearance < wanted) down += wanted - clearance;
  }
  if (sup != MathNode::NONE) {
    Box& script = boxes_[sup];
    script.x = nucleus.w + nucleus.ital;
    script.y = clamp16(-up);
    right = std::max<int>(right, script.x + script.w);
    asc = std::max<int>(asc, up + script.asc);
    desc = std::max<int>(desc, script.desc - up);
  }
  if (sub != MathNode::NONE) {
    Box& script = boxes_[sub];
    script.x = nucleus.w;
    script.y = clamp16(down);
    right = std::max<int>(right, script.x + script.w);
    desc = std::max<int>(desc, down + script.desc);
    asc = std::max<int>(asc, script.asc - down);
  }
  box.w = right + std::max(1, em / 20);
  box.asc = clamp16(asc);
  box.desc = clamp16(desc);
  box.cls = nucleus.cls == NoClass ? static_cast<uint8_t>(Ord) : nucleus.cls;
  box.flags = 0;
  box.ital = 0;
}

void MathLayout::layoutUnderOver(const uint16_t index, const uint16_t base, const uint16_t under, const uint16_t over) {
  Box& box = boxes_[index];
  box.cls = Ord;
  if (base == MathNode::NONE) return;
  Box& nucleus = boxes_[base];
  // Outside display style the limits of a sum or of "lim" go beside it.
  if (!box.display && (nucleus.flags & FLAG_MOVABLE)) {
    layoutScripts(index, base, under, over);
    return;
  }
  const int level = box.level;
  const int em = em_[level];
  const bool overAccent = over != MathNode::NONE && isAccent(index, over, false);
  const bool underAccent = under != MathNode::NONE && isAccent(index, under, true);
  const auto drawnMark = [&](const uint16_t script, const bool accent) {
    if (script == MathNode::NONE) return false;
    const MathNode& mark = tree_.node(script);
    if (mark.type != MathNode::Operator) return false;
    if (!accent && mark.stretchy != MathNode::Yes) return false;
    return makeAccent(script, nucleus.w, false);
  };
  const bool overDrawn = drawnMark(over, overAccent);
  const bool underDrawn = drawnMark(under, underAccent);
  // An arrow with a label on it (\xrightarrow) grows to carry the label.
  if (tree_.node(base).type == MathNode::Operator && tree_.node(base).stretchy != MathNode::No) {
    uint32_t spacing = 0;
    const uint32_t cp = soleCodepoint(base);
    const AccentKind kind = cp == 0 ? AccentNone : accentKind(cp, spacing);
    int labels = 0;
    if (over != MathNode::NONE) labels = std::max<int>(labels, boxes_[over].w);
    if (under != MathNode::NONE) labels = std::max<int>(labels, boxes_[under].w);
    if ((kind == AccentArrowRight || kind == AccentArrowLeft || kind == AccentArrowBoth) &&
        labels + em / 2 > nucleus.w) {
      const uint8_t cls = nucleus.cls;
      makeAccent(base, labels + em * 5 / 8, true);
      nucleus.cls = cls;
    }
  }
  int width = nucleus.w;
  if (over != MathNode::NONE) width = std::max<int>(width, boxes_[over].w);
  if (under != MathNode::NONE) width = std::max<int>(width, boxes_[under].w);
  nucleus.x = (width - nucleus.w) / 2;
  nucleus.y = 0;
  int asc = nucleus.asc;
  int desc = nucleus.desc;
  const int accentGap = std::max(1, em / 14);
  if (over != MathNode::NONE) {
    Box& script = boxes_[over];
    const int gap = overAccent || overDrawn ? accentGap : std::max(2, em / 8);
    // A mark over one slanted letter follows the slant.
    const int skew = overAccent && (nucleus.flags & FLAG_ITALIC) ? std::max(1, em / 14) : 0;
    script.x = (width - script.w) / 2 + skew;
    script.y = clamp16(-(nucleus.asc + gap + script.desc));
    asc = nucleus.asc + gap + script.desc + script.asc;
  }
  if (under != MathNode::NONE) {
    Box& script = boxes_[under];
    const int gap = underAccent || underDrawn ? accentGap + 1 : std::max(2, em / 6);
    script.x = (width - script.w) / 2;
    script.y = clamp16(nucleus.desc + gap + script.asc);
    desc = nucleus.desc + gap + script.asc + script.desc;
  }
  box.w = width;
  box.asc = clamp16(asc);
  box.desc = clamp16(desc);
  box.cls = nucleus.cls == NoClass ? static_cast<uint8_t>(Ord) : nucleus.cls;
  box.flags = nucleus.flags & FLAG_LARGE;
  box.ital = 0;
}

void MathLayout::layoutTable(const uint16_t index) {
  constexpr int MAX_COLUMNS = 24;
  int16_t columnWidth[MAX_COLUMNS] = {};
  int16_t columnX[MAX_COLUMNS] = {};
  uint8_t columnAlign[MAX_COLUMNS] = {};
  const MathNode& node = tree_.node(index);
  Box& box = boxes_[index];
  const int level = box.level;
  const int em = em_[level];
  const uint16_t firstRow = node.firstChild;
  const bool spacious = firstRow != MathNode::NONE && boxes_[firstRow].display;
  // Every row is at least a strut tall, so rows of plain symbols are evenly spaced.
  const int strutAsc = em * 13 / 16;
  const int strutDesc = em * 5 / 16;
  const int rowGap = std::max(1, em / 10) + (spacious ? em * 3 / 10 : 0);

  // Cells past the last column are set one after another to its right, so they never share a slot.
  const int columnGap = em * 4 / 5;
  int extraWidth = 0;
  int columns = 0;
  for (uint16_t row = firstRow; row != MathNode::NONE; row = tree_.node(row).nextSibling) {
    int asc = strutAsc;
    int desc = strutDesc;
    int column = 0;
    if (tree_.node(row).type == MathNode::TableRow) {
      int rowExtra = 0;
      for (uint16_t cell = tree_.node(row).firstChild; cell != MathNode::NONE; cell = tree_.node(cell).nextSibling) {
        const Box& content = boxes_[cell];
        if (column < MAX_COLUMNS) {
          columnWidth[column] = std::max(columnWidth[column], clamp16(content.w));
          if (row == firstRow) columnAlign[column] = tree_.node(cell).align;
        } else {
          rowExtra += columnGap + content.w;
        }
        asc = std::max<int>(asc, content.asc);
        desc = std::max<int>(desc, content.desc);
        column++;
      }
      extraWidth = std::max(extraWidth, rowExtra);
    } else {
      columnWidth[0] = std::max(columnWidth[0], clamp16(boxes_[row].w));
      asc = std::max<int>(asc, boxes_[row].asc);
      desc = std::max<int>(desc, boxes_[row].desc);
      column = 1;
    }
    boxes_[row].asc = clamp16(asc);
    boxes_[row].desc = clamp16(desc);
    columns = std::max(columns, std::min(column, MAX_COLUMNS));
  }

  int width = 0;
  for (int k = 0; k < columns; ++k) {
    if (k > 0) {
      // The two halves of an aligned equation meet with only a relation's space between.
      const bool joined = columnAlign[k - 1] == MathNode::AlignRight && columnAlign[k] == MathNode::AlignLeft;
      width += joined ? em * 5 / 18 : columnGap;
    }
    columnX[k] = clamp16(width);
    width += columnWidth[k];
  }
  const int gridWidth = width;
  width += extraWidth;

  int height = 0;
  for (uint16_t row = firstRow; row != MathNode::NONE; row = tree_.node(row).nextSibling) {
    if (row != firstRow) height += rowGap;
    height += boxes_[row].asc + boxes_[row].desc;
  }
  const int tableAsc = height / 2 + axis_[level];
  int y = -tableAsc;
  for (uint16_t row = firstRow; row != MathNode::NONE; row = tree_.node(row).nextSibling) {
    Box& line = boxes_[row];
    const int baseline = y + line.asc;
    y = baseline + line.desc + rowGap;
    line.y = clamp16(baseline);
    if (tree_.node(row).type != MathNode::TableRow) {
      line.x = (columnWidth[0] - line.w) / 2;
      continue;
    }
    line.x = 0;
    line.w = width;
    int column = 0;
    int extraX = gridWidth;
    for (uint16_t cell = tree_.node(row).firstChild; cell != MathNode::NONE; cell = tree_.node(cell).nextSibling) {
      Box& content = boxes_[cell];
      content.y = 0;
      if (column++ >= MAX_COLUMNS) {
        content.x = clamp16(extraX + columnGap);
        extraX += columnGap + content.w;
        continue;
      }
      const int k = column - 1;
      const uint8_t align = tree_.node(cell).align;
      const int slack = columnWidth[k] - static_cast<int>(content.w);
      content.x = columnX[k] + (align == MathNode::AlignLeft ? 0 : align == MathNode::AlignRight ? slack : slack / 2);
    }
  }
  box.w = width;
  box.asc = clamp16(tableAsc);
  box.desc = clamp16(height - tableAsc);
  box.cls = Ord;
  box.flags = 0;
  box.ital = 0;
}

void MathLayout::layoutEnclose(const uint16_t index) {
  layoutRow(index);
  const MathNode& node = tree_.node(index);
  Box& box = boxes_[index];
  const int level = box.level;
  const int em = em_[level];
  const int rule = rule_[level];
  box.itemStart = itemCount_;
  box.itemCount = 0;
  box.cls = Ord;
  MathWord::Item item;
  if (node.notation & (MathNode::ENCLOSE_BOX | MathNode::ENCLOSE_TOP | MathNode::ENCLOSE_BOTTOM)) {
    const int pad = std::max(2, em / 6);
    const int width = box.w + 2 * (pad + rule);
    const int asc = box.asc + pad + rule;
    const int desc = box.desc + pad + rule;
    const bool all = node.notation & MathNode::ENCLOSE_BOX;
    item.kind = MathWord::Item::Rect;
    item.w = clamp16(width);
    item.h = clamp16(rule);
    if (all || (node.notation & MathNode::ENCLOSE_TOP)) {
      item.y = clamp16(-asc);
      addItem(index, item);
    }
    if (all || (node.notation & MathNode::ENCLOSE_BOTTOM)) {
      item.y = clamp16(desc - rule);
      addItem(index, item);
    }
    if (all) {
      item.y = clamp16(-asc);
      item.w = clamp16(rule);
      item.h = clamp16(asc + desc);
      addItem(index, item);
      item.x = clamp16(width - rule);
      addItem(index, item);
    }
    shiftChildren(index, pad + rule);
    box.w = width;
    box.asc = clamp16(asc);
    box.desc = clamp16(desc);
  }
  if (node.notation & MathNode::ENCLOSE_STRIKE_UP) {
    item = MathWord::Item{};
    item.kind = MathWord::Item::ShapeItem;
    item.shape = MathWord::Slash;
    item.y = clamp16(-box.asc);
    item.w = clamp16(box.w);
    item.h = clamp16(box.asc + box.desc);
    item.scale256 = static_cast<uint16_t>(rule);
    addItem(index, item);
  }
  if (node.notation & MathNode::ENCLOSE_STRIKE_HORIZONTAL) {
    item = MathWord::Item{};
    item.kind = MathWord::Item::Rect;
    item.y = clamp16(-axis_[level] - rule / 2);
    item.w = clamp16(box.w);
    item.h = clamp16(rule);
    addItem(index, item);
  }
}

void MathLayout::layoutNode(const uint16_t index) {
  const MathNode& node = tree_.node(index);
  switch (node.type) {
    case MathNode::Ident:
    case MathNode::Number:
    case MathNode::Operator:
    case MathNode::Text:
      layoutToken(index);
      break;
    case MathNode::Space:
      layoutSpace(index);
      break;
    case MathNode::Frac:
      layoutFraction(index);
      break;
    case MathNode::Sqrt:
    case MathNode::Root:
      layoutRadical(index);
      break;
    case MathNode::Sub:
      layoutScripts(index, childAt(index, 0), childAt(index, 1), MathNode::NONE);
      break;
    case MathNode::Sup:
      layoutScripts(index, childAt(index, 0), MathNode::NONE, childAt(index, 1));
      break;
    case MathNode::SubSup:
      layoutScripts(index, childAt(index, 0), childAt(index, 1), childAt(index, 2));
      break;
    case MathNode::Under:
      layoutUnderOver(index, childAt(index, 0), childAt(index, 1), MathNode::NONE);
      break;
    case MathNode::Over:
      layoutUnderOver(index, childAt(index, 0), MathNode::NONE, childAt(index, 1));
      break;
    case MathNode::UnderOver:
      layoutUnderOver(index, childAt(index, 0), childAt(index, 1), childAt(index, 2));
      break;
    case MathNode::Table:
      layoutTable(index);
      break;
    case MathNode::Enclose:
      layoutEnclose(index);
      break;
    default:
      layoutRow(index);
      break;
  }
}

// Hands every node its script level and display style, parents before children.
void MathLayout::assignStyles() {
  const auto count = static_cast<uint16_t>(tree_.size());
  const MathNode& rootNode = tree_.node(0);
  boxes_[0].display =
      rootNode.displayStyle == MathNode::Yes || (rootNode.displayStyle == MathNode::Unset && tree_.displayBlock());
  for (uint16_t i = 0; i < count; ++i) {
    const MathNode& node = tree_.node(i);
    const Box& box = boxes_[i];
    int position = 0;
    for (uint16_t c = node.firstChild; c != MathNode::NONE; c = tree_.node(c).nextSibling, ++position) {
      int level = box.level;
      bool display = box.display;
      switch (node.type) {
        case MathNode::Frac:
          if (display) {
            display = false;
          } else {
            level++;
          }
          break;
        case MathNode::Sub:
        case MathNode::Sup:
        case MathNode::SubSup:
          if (position > 0) {
            level++;
            display = false;
          }
          break;
        case MathNode::Under:
        case MathNode::Over:
        case MathNode::UnderOver:
          if (position > 0) {
            display = false;
            const bool under = node.type == MathNode::Under || (node.type == MathNode::UnderOver && position == 1);
            if (!isAccent(i, c, under)) level++;
          }
          break;
        case MathNode::Root:
          if (position == 1) {
            level = 2;
            display = false;
          }
          break;
        case MathNode::Table:
          // Browsers set tables in text style. An aligned equation keeps display style:
          // it is display math that happens to be written as a table.
          display = node.displayStyle == MathNode::Yes ||
                    (node.displayStyle == MathNode::Unset && display && isAlignmentTable(i));
          break;
        case MathNode::Style:
          if (node.displayStyle != MathNode::Unset) display = node.displayStyle == MathNode::Yes;
          break;
        default:
          break;
      }
      Box& child = boxes_[c];
      child.level = static_cast<uint8_t>(std::min(level, 2));
      child.display = display;
      child.hidden = box.hidden || node.type == MathNode::Phantom;
    }
  }
}

bool MathLayout::run(const int baseScale256) {
  const auto count = static_cast<uint16_t>(tree_.size());
  for (uint16_t i = 0; i < count; ++i) boxes_[i] = Box{};
  itemCount_ = 0;
  failed_ = false;
  const int readerEm = metrics_.emPixels();
  MathGlyph glyph;
  MathWord::Item item;
  for (int level = 0; level < 3; ++level) {
    scale_[level] = baseScale256 * LEVEL_SCALE[level] / 256;
    em_[level] = std::max(4, readerEm * scale_[level] / 256);
    rule_[level] = std::max(1, (em_[level] * 15 + 128) / 256);
    // The axis runs through the middle of the plus sign, the x-height is the top of an x.
    resolveGlyph('+', MathNode::VariantNormal, false, scale_[level], item, glyph);
    axis_[level] = glyph.top > 0 ? (glyph.top - glyph.bottom) / 2 : em_[level] / 4;
    metrics_.glyph(MathWord::ReaderFont, 'x', 0, scale_[level], true, glyph);
    xHeight_[level] = glyph.top > 0 ? glyph.top : em_[level] * 115 / 256;
  }
  assignStyles();
  // Nodes are stored parents first, so walking backwards meets every child before its
  // parent: the whole layout needs no recursion.
  for (uint16_t i = count; i-- > 0;) layoutNode(i);
  return !failed_;
}

bool MathLayout::layout(const int maxWidth, const int maxHeight, std::vector<std::string>& words) {
  const size_t count = tree_.size();
  if (!tree_.complete() || count >= MathNode::NONE) return false;
  // Glyphs are bounded by the token text, the rest by a few rules and shapes per node.
  const size_t capacity = std::min<size_t>(tree_.textBytes() + 4 * count + 16, 60000);
  boxes_ = makeUniqueNoThrow<Box[]>(count);
  items_ = makeUniqueNoThrow<WorkItem[]>(capacity);
  const ScopedCleanup release{[this] {
    boxes_.reset();
    items_.reset();
  }};
  if (!boxes_ || !items_) return false;
  itemCapacity_ = static_cast<uint16_t>(capacity);

  // The row whose children may be split over lines: below any wrappers of a single row.
  uint16_t top = MathTree::root();
  for (;;) {
    const MathNode& node = tree_.node(top);
    if (node.firstChild == MathNode::NONE || node.firstChild != node.lastChild) break;
    const MathNode::Type type = tree_.node(node.firstChild).type;
    if (type != MathNode::Row && type != MathNode::Style) break;
    top = node.firstChild;
  }
  const MathNode& topNode = tree_.node(top);

  int baseScale = 256;
  uint16_t segments = 1;
  for (int attempt = 0;; ++attempt) {
    if (!run(baseScale)) return false;
    // A line may break after a relation, a binary operator or a comma of the top row.
    uint16_t lastAtom = MathNode::NONE;
    for (uint16_t c = topNode.firstChild; c != MathNode::NONE; c = tree_.node(c).nextSibling) {
      if (boxes_[c].cls != NoClass) lastAtom = c;
    }
    segments = 1;
    int start = 0;
    int widest = 0;
    bool breakBefore = false;
    for (uint16_t c = topNode.firstChild; c != MathNode::NONE; c = tree_.node(c).nextSibling) {
      Box& child = boxes_[c];
      if (breakBefore) {
        widest = std::max(widest, static_cast<int>(child.x) - start);
        start = child.x;
        segments++;
        breakBefore = false;
      }
      child.seg = static_cast<uint16_t>(segments - 1);
      breakBefore = c != lastAtom && (child.cls == Rel || child.cls == Bin || child.cls == Punct);
    }
    widest = std::max(widest, static_cast<int>(boxes_[top].w) - start);
    // Display math a little too wide for one line shrinks onto it instead of breaking.
    if (tree_.displayBlock() && boxes_[top].w <= maxWidth * 13 / 10) widest = boxes_[top].w;
    const int height = boxes_[top].asc + boxes_[top].desc;
    if (attempt == 2 || baseScale <= MIN_BASE_SCALE || (widest <= maxWidth && height <= maxHeight)) break;
    int next = baseScale;
    if (widest > maxWidth) next = std::min(next, baseScale * maxWidth / widest);
    if (height > maxHeight) next = std::min(next, baseScale * maxHeight / height);
    next = std::max(MIN_BASE_SCALE, next - 3);
    if (next >= baseScale) break;
    baseScale = next;
  }

  struct Segment {
    int32_t x = 0;
    int32_t width = 0;
    int16_t asc = 0;
    int16_t desc = 0;
    uint16_t begin = 0;
    uint16_t count = 0;
  };
  auto parts = makeUniqueNoThrow<Segment[]>(segments);
  auto sorted = makeUniqueNoThrow<MathWord::Item[]>(std::max<size_t>(itemCount_, 1));
  if (!parts || !sorted) return false;
  {
    int current = -1;
    for (uint16_t c = topNode.firstChild; c != MathNode::NONE; c = tree_.node(c).nextSibling) {
      const Box& child = boxes_[c];
      if (child.seg != current) {
        current = child.seg;
        parts[current].x = child.x;
        if (current > 0) parts[current - 1].width = child.x - parts[current - 1].x;
      }
      Segment& part = parts[current];
      part.asc = std::max<int16_t>(part.asc, child.asc);
      part.desc = std::max<int16_t>(part.desc, child.desc);
    }
    if (current < 0) {
      parts[0].asc = boxes_[top].asc;
      parts[0].desc = boxes_[top].desc;
      current = 0;
    }
    parts[current].width = boxes_[top].w - parts[current].x;
  }

  // Positions become absolute and every node learns its segment, parents first.
  for (uint16_t i = 1; i < count; ++i) {
    const uint16_t parent = tree_.node(i).parent;
    Box& box = boxes_[i];
    const Box& outer = boxes_[parent];
    box.x += outer.x;
    box.y = clamp16(box.y + outer.y);
    if (parent != top) box.seg = outer.seg;
  }

  // Gather each segment's items together: a counting sort by segment.
  for (uint16_t i = 0; i < itemCount_; ++i) {
    WorkItem& work = items_[i];
    if (boxes_[work.owner].hidden) work.dead = true;
    if (!work.dead) parts[boxes_[work.owner].seg].count++;
  }
  uint16_t offset = 0;
  for (uint16_t s = 0; s < segments; ++s) {
    parts[s].begin = offset;
    offset = static_cast<uint16_t>(offset + parts[s].count);
    parts[s].count = 0;
  }
  for (uint16_t i = 0; i < itemCount_; ++i) {
    const WorkItem& work = items_[i];
    if (work.dead) continue;
    const Box& owner = boxes_[work.owner];
    Segment& part = parts[owner.seg];
    MathWord::Item& out = sorted[part.begin + part.count++];
    out = work.item;
    out.x = clamp16(owner.x + work.item.x - part.x);
    out.y = clamp16(owner.y + work.item.y);
  }

  const size_t before = words.size();
  words.reserve(before + segments);
  for (uint16_t s = 0; s < segments; ++s) {
    const Segment& part = parts[s];
    MathWord::Extent extent;
    extent.width = static_cast<uint16_t>(std::clamp<int32_t>(part.width, 0, 30000));
    extent.ascent = part.asc;
    extent.descent = part.desc;
    std::string word;
    word.reserve(16 + static_cast<size_t>(part.count) * 8);
    if (!MathWord::encode(extent, sorted.get() + part.begin, part.count, word)) {
      words.resize(before);
      return false;
    }
    words.push_back(std::move(word));
  }
  return true;
}

#endif  // CROSSPOINT_MATHML
