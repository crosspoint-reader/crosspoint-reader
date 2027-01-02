#include "MathTree.h"

#if CROSSPOINT_MATHML

#include <Memory.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace {

// Element names may carry a namespace prefix (m:mrow).
const char* localName(const char* name) {
  const char* colon = strrchr(name, ':');
  return colon ? colon + 1 : name;
}

struct ElementType {
  const char* name;
  MathNode::Type type;
};

constexpr ElementType ELEMENT_TYPES[] = {
    {"mi", MathNode::Ident},         {"mn", MathNode::Number},        {"mo", MathNode::Operator},
    {"mtext", MathNode::Text},       {"ms", MathNode::Text},          {"mspace", MathNode::Space},
    {"mfrac", MathNode::Frac},       {"msqrt", MathNode::Sqrt},       {"mroot", MathNode::Root},
    {"msub", MathNode::Sub},         {"msup", MathNode::Sup},         {"msubsup", MathNode::SubSup},
    {"munder", MathNode::Under},     {"mover", MathNode::Over},       {"munderover", MathNode::UnderOver},
    {"mtable", MathNode::Table},     {"mtr", MathNode::TableRow},     {"mlabeledtr", MathNode::TableRow},
    {"mtd", MathNode::TableCell},    {"mphantom", MathNode::Phantom}, {"mstyle", MathNode::Style},
    {"menclose", MathNode::Enclose},
};

bool isTokenType(const MathNode::Type type) {
  return type == MathNode::Ident || type == MathNode::Number || type == MathNode::Operator || type == MathNode::Text;
}

uint8_t parseTri(const char* value) {
  if (strcmp(value, "true") == 0) return MathNode::Yes;
  if (strcmp(value, "false") == 0) return MathNode::No;
  return MathNode::Unset;
}

// Reads a decimal number as thousandths and moves `at` past it. No exponent: MathML lengths have none,
// and strtod would bring 6 KB of the C library with it.
bool parseMilli(const char*& at, int32_t& milli) {
  const char* p = at;
  while (*p == ' ') ++p;
  const bool negative = *p == '-';
  if (*p == '-' || *p == '+') ++p;
  int32_t whole = 0;
  int32_t fraction = 0;
  int32_t place = 100;
  bool digits = false;
  for (; *p >= '0' && *p <= '9'; ++p, digits = true) whole = std::min<int32_t>(whole * 10 + (*p - '0'), 100000);
  if (*p == '.') {
    for (++p; *p >= '0' && *p <= '9'; ++p, digits = true, place /= 10) fraction += (*p - '0') * place;
  }
  if (!digits) return false;
  milli = whole * 1000 + fraction;
  if (negative) milli = -milli;
  at = p;
  return true;
}

// A MathML length in 1/1000 em. Named spaces and units other than em are approximated.
int16_t parseLength(const char* value) {
  struct Named {
    const char* name;
    int16_t milliEm;
  };
  static constexpr Named NAMED[] = {
      {"veryverythinmathspace", 56},   {"verythinmathspace", 111},      {"thinmathspace", 167},
      {"mediummathspace", 222},        {"thickmathspace", 278},         {"verythickmathspace", 333},
      {"veryverythickmathspace", 389}, {"negativethinmathspace", -167}, {"negativemediummathspace", -222},
  };
  for (const auto& named : NAMED) {
    if (strcmp(value, named.name) == 0) return named.milliEm;
  }
  const char* end = value;
  int32_t milli = 0;
  if (!parseMilli(end, milli)) return MathNode::NO_LENGTH;
  int32_t em = milli;
  if (strncmp(end, "ex", 2) == 0) {
    em = milli * 45 / 100;
  } else if (strncmp(end, "pt", 2) == 0) {
    em = milli / 10;
  } else if (strncmp(end, "px", 2) == 0) {
    em = milli / 16;
  } else if (strncmp(end, "mu", 2) == 0) {
    em = milli / 18;
  } else if (*end == '%') {
    em = milli / 100;
  }
  return static_cast<int16_t>(std::clamp<int32_t>(em, -30000, 30000));
}

uint8_t parseVariant(const char* value) {
  if (strcmp(value, "normal") == 0) return MathNode::VariantNormal;
  if (strcmp(value, "bold") == 0 || strcmp(value, "bold-sans-serif") == 0) return MathNode::VariantBold;
  if (strcmp(value, "italic") == 0 || strcmp(value, "sans-serif-italic") == 0) return MathNode::VariantItalic;
  if (strcmp(value, "bold-italic") == 0 || strcmp(value, "sans-serif-bold-italic") == 0) {
    return MathNode::VariantBoldItalic;
  }
  if (strcmp(value, "double-struck") == 0) return MathNode::VariantDoubleStruck;
  if (strcmp(value, "script") == 0 || strcmp(value, "bold-script") == 0) return MathNode::VariantScript;
  if (strcmp(value, "fraktur") == 0 || strcmp(value, "bold-fraktur") == 0) return MathNode::VariantFraktur;
  if (strcmp(value, "sans-serif") == 0 || strcmp(value, "monospace") == 0) return MathNode::VariantNormal;
  return MathNode::VariantDefault;
}

uint8_t parseAlign(const char* value) {
  if (strncmp(value, "left", 4) == 0) return MathNode::AlignLeft;
  if (strncmp(value, "right", 5) == 0) return MathNode::AlignRight;
  return MathNode::AlignCenter;
}

constexpr int ALIGN_LIST_COLUMNS = 4;

// columnalign="right left": one value per column, the last for the columns after it.
uint8_t parseAlignList(const char* value) {
  uint8_t list = 0;
  uint8_t last = MathNode::AlignCenter;
  const char* cursor = value;
  for (int column = 0; column < ALIGN_LIST_COLUMNS; ++column) {
    while (*cursor == ' ' || *cursor == '\n' || *cursor == '\r' || *cursor == '\t') cursor++;
    if (*cursor != '\0') {
      last = parseAlign(cursor);
      while (*cursor != '\0' && *cursor != ' ' && *cursor != '\n' && *cursor != '\r' && *cursor != '\t') cursor++;
    }
    list = static_cast<uint8_t>(list | (last << (2 * column)));
  }
  return list;
}

uint8_t alignOfColumn(const uint8_t list, const int column) {
  return (list >> (2 * std::min(column, ALIGN_LIST_COLUMNS - 1))) & 3;
}

uint8_t parseNotation(const char* value) {
  uint8_t notation = 0;
  if (strstr(value, "box")) notation |= MathNode::ENCLOSE_BOX;
  if (strstr(value, "updiagonalstrike") || strstr(value, "downdiagonalstrike")) {
    notation |= MathNode::ENCLOSE_STRIKE_UP;
  }
  if (strstr(value, "horizontalstrike")) notation |= MathNode::ENCLOSE_STRIKE_HORIZONTAL;
  if (strstr(value, "top")) notation |= MathNode::ENCLOSE_TOP;
  if (strstr(value, "bottom")) notation |= MathNode::ENCLOSE_BOTTOM;
  return notation;
}

bool isXmlSpace(const char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; }

}  // namespace

void MathTree::clear() {
  nodes_.reset();
  text_.reset();
  nodeCount_ = nodeCapacity_ = 0;
  textBytes_ = textCapacity_ = 0;
  current_ = MathNode::NONE;
  skipDepth_ = 0;
  unbuiltDepth_ = 0;
  tailStart_ = NO_TAIL;
  unbuiltToken_ = false;
  displayBlock_ = false;
  overflowed_ = false;
}

uint16_t MathTree::addNode(const MathNode::Type type) {
  if (nodeCount_ == nodeCapacity_) {
    // The first block holds a typical formula (48 nodes, about 1.5 KB).
    const size_t capacity = std::min<size_t>(MAX_NODES, nodeCapacity_ == 0 ? 48 : nodeCapacity_ * 2u);
    auto grown = capacity > nodeCapacity_ ? makeUniqueNoThrow<MathNode[]>(capacity) : nullptr;
    if (!grown) {
      overflowed_ = true;
      return MathNode::NONE;
    }
    std::copy_n(nodes_.get(), nodeCount_, grown.get());
    nodes_ = std::move(grown);
    nodeCapacity_ = static_cast<uint16_t>(capacity);
  }
  const uint16_t index = nodeCount_++;
  MathNode& node = nodes_[index];
  node = MathNode{};
  node.type = type;
  node.parent = current_;
  node.textOffset = textBytes_;
  if (current_ != MathNode::NONE) {
    MathNode& parent = nodes_[current_];
    if (parent.lastChild == MathNode::NONE) {
      parent.firstChild = index;
    } else {
      nodes_[parent.lastChild].nextSibling = index;
    }
    parent.lastChild = index;
  }
  return index;
}

bool MathTree::addTextByte(const char c) {
  if (textBytes_ == textCapacity_) {
    const size_t capacity = std::min<size_t>(MAX_TEXT_BYTES, textCapacity_ == 0 ? 128 : textCapacity_ * 2u);
    auto grown = capacity > textCapacity_ ? makeUniqueNoThrow<char[]>(capacity) : nullptr;
    if (!grown) {
      overflowed_ = true;
      return false;
    }
    std::copy_n(text_.get(), textBytes_, grown.get());
    text_ = std::move(grown);
    textCapacity_ = static_cast<uint16_t>(capacity);
  }
  text_[textBytes_++] = c;
  return true;
}

void MathTree::begin(const char** atts) {
  clear();
  current_ = addNode(MathNode::Row);
  if (atts == nullptr) return;
  for (int i = 0; atts[i]; i += 2) {
    if (strcmp(atts[i], "display") == 0) {
      displayBlock_ = strcmp(atts[i + 1], "block") == 0;
    } else if (strcmp(atts[i], "displaystyle") == 0 && current_ != MathNode::NONE) {
      nodes_[current_].displayStyle = parseTri(atts[i + 1]);
    }
  }
}

void MathTree::startElement(const char* name, const char** atts) {
  if (skipDepth_ > 0) {
    skipDepth_++;
    return;
  }
  const char* local = localName(name);
  if (strcmp(local, "annotation") == 0 || strcmp(local, "annotation-xml") == 0) {
    skipDepth_ = 1;
    return;
  }
  MathNode::Type type = MathNode::Row;
  for (const auto& element : ELEMENT_TYPES) {
    if (strcmp(local, element.name) == 0) {
      type = element.type;
      break;
    }
  }
  const uint16_t index = overflowed_ ? MathNode::NONE : addNode(type);
  if (index == MathNode::NONE) {
    // No node for it, but its text still reaches plainText().
    unbuiltDepth_++;
    unbuiltToken_ = isTokenType(type);
    return;
  }
  current_ = index;
  MathNode& node = nodes_[index];
  // mathvariant set on an enclosing mstyle reaches the tokens inside it.
  if (node.parent != MathNode::NONE) node.variant = nodes_[node.parent].variant;
  if (atts == nullptr) return;
  for (int i = 0; atts[i]; i += 2) {
    const char* key = atts[i];
    const char* value = atts[i + 1];
    if (strcmp(key, "mathvariant") == 0) {
      node.variant = parseVariant(value);
    } else if (strcmp(key, "stretchy") == 0) {
      node.stretchy = parseTri(value);
    } else if (strcmp(key, "form") == 0) {
      node.form = strcmp(value, "prefix") == 0    ? MathNode::Prefix
                  : strcmp(value, "postfix") == 0 ? MathNode::Postfix
                                                  : MathNode::Infix;
    } else if (strcmp(key, "accent") == 0) {
      node.accent = parseTri(value);
    } else if (strcmp(key, "accentunder") == 0) {
      node.accentUnder = parseTri(value);
    } else if (strcmp(key, "displaystyle") == 0) {
      node.displayStyle = parseTri(value);
    } else if (strcmp(key, "lspace") == 0) {
      node.lspace = parseLength(value);
    } else if (strcmp(key, "rspace") == 0) {
      node.rspace = parseLength(value);
    } else if (strcmp(key, "minsize") == 0) {
      node.minSize = parseLength(value);
    } else if (strcmp(key, "maxsize") == 0) {
      node.maxSize = parseLength(value);
    } else if (strcmp(key, "width") == 0 && type == MathNode::Space) {
      const int16_t width = parseLength(value);
      node.width = width == MathNode::NO_LENGTH ? 0 : width;
    } else if (strcmp(key, "linethickness") == 0) {
      const char* at = value;
      int32_t milli = 0;
      node.noBar = parseMilli(at, milli) && milli == 0;
    } else if (strcmp(key, "columnalign") == 0) {
      node.align = type == MathNode::Table || type == MathNode::TableRow ? parseAlignList(value) : parseAlign(value);
    } else if (strcmp(key, "notation") == 0) {
      node.notation = parseNotation(value);
    }
  }
  // A row without its own list takes its table's; a cell without its own alignment takes
  // its column's from the row.
  if (type == MathNode::TableCell || type == MathNode::TableRow) {
    bool given = false;
    for (int i = 0; atts[i]; i += 2) given = given || strcmp(atts[i], "columnalign") == 0;
    if (!given && node.parent != MathNode::NONE) {
      const MathNode& parent = nodes_[node.parent];
      if (type == MathNode::TableRow) {
        node.align = parent.align;
      } else {
        int column = 0;
        for (uint16_t c = parent.firstChild; c != index && c != MathNode::NONE; c = nodes_[c].nextSibling) column++;
        node.align = alignOfColumn(parent.align, column);
      }
    }
  }
}

void MathTree::characters(const char* text, const int length) {
  if (skipDepth_ > 0) return;
  if (unbuiltDepth_ > 0) {
    if (!unbuiltToken_) return;
    for (int i = 0; i < length; ++i) {
      if (isXmlSpace(text[i])) continue;
      const uint16_t at = textBytes_;
      if (!addTextByte(text[i])) return;
      if (tailStart_ == NO_TAIL) tailStart_ = at;
    }
    return;
  }
  if (overflowed_ || current_ == MathNode::NONE) return;
  MathNode& node = nodes_[current_];
  if (!isTokenType(node.type)) return;
  // Token text collapses its white space and drops it at both ends. mtext keeps one
  // space at each end: converters write \text{ if } that way and rely on it.
  for (int i = 0; i < length; ++i) {
    const char c = text[i];
    const bool space = isXmlSpace(c);
    if (space && (node.textLength == 0 ? node.type != MathNode::Text : text_[textBytes_ - 1] == ' ')) continue;
    if (!addTextByte(space ? ' ' : c)) return;
    node.textLength++;
  }
}

void MathTree::endElement() {
  if (skipDepth_ > 0) {
    skipDepth_--;
    return;
  }
  if (unbuiltDepth_ > 0) {
    unbuiltDepth_--;
    unbuiltToken_ = false;
    return;
  }
  if (current_ == MathNode::NONE) return;
  MathNode& node = nodes_[current_];
  if (isTokenType(node.type) && node.type != MathNode::Text && node.textLength > 0 && tailStart_ == NO_TAIL &&
      text_[textBytes_ - 1] == ' ') {
    textBytes_--;
    node.textLength--;
  }
  current_ = node.parent;
}

std::string MathTree::plainText() const {
  std::string out;
  for (uint16_t i = 0; i < nodeCount_; ++i) {
    const MathNode& node = nodes_[i];
    if (!isTokenType(node.type) || node.textLength == 0) continue;
    out.append(text_.get() + node.textOffset, node.textLength);
  }
  if (tailStart_ != NO_TAIL) out.append(text_.get() + tailStart_, textBytes_ - tailStart_);
  return out;
}

#endif  // CROSSPOINT_MATHML
