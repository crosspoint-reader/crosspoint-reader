#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "MathConfig.h"

// The elements of one <math> formula, built from the chapter parser's XML callbacks and
// dropped as soon as the formula is laid out.
struct MathNode {
  enum Type : uint8_t {
    Row,  // mrow, semantics, math and any element without a layout of its own
    Ident,
    Number,
    Operator,
    Text,
    Space,
    Frac,
    Sqrt,
    Root,
    Sub,
    Sup,
    SubSup,
    Under,
    Over,
    UnderOver,
    Table,
    TableRow,
    TableCell,
    Phantom,
    Style,
    Enclose,
  };
  enum Variant : uint8_t {
    VariantDefault,
    VariantNormal,
    VariantBold,
    VariantItalic,
    VariantBoldItalic,
    VariantDoubleStruck,
    VariantScript,
    VariantFraktur,
  };
  enum Tri : uint8_t { Unset, Yes, No };
  enum Form : uint8_t { FormUnset, Prefix, Infix, Postfix };
  enum Align : uint8_t { AlignCenter, AlignLeft, AlignRight };
  // Enclose notations.
  static constexpr uint8_t ENCLOSE_BOX = 1;
  static constexpr uint8_t ENCLOSE_STRIKE_UP = 2;
  static constexpr uint8_t ENCLOSE_STRIKE_HORIZONTAL = 4;
  static constexpr uint8_t ENCLOSE_TOP = 8;
  static constexpr uint8_t ENCLOSE_BOTTOM = 16;
  // A length attribute that was not given.
  static constexpr int16_t NO_LENGTH = INT16_MIN;
  static constexpr uint16_t NONE = UINT16_MAX;

  Type type = Row;
  uint8_t variant = VariantDefault;
  uint8_t stretchy = Unset;      // Operator
  uint8_t form = FormUnset;      // Operator
  uint8_t accent = Unset;        // Operator; Over, UnderOver: accent attribute
  uint8_t accentUnder = Unset;   // Under, UnderOver
  uint8_t displayStyle = Unset;  // Style, Table, the root Row
  // TableCell: an Align. Table, TableRow: the columnalign list for their cells, one Align
  // in two bits per column; the fourth also serves every later column.
  uint8_t align = AlignCenter;
  uint8_t notation = 0;  // Enclose
  bool noBar = false;    // Frac with linethickness 0
  // Lengths in 1/1000 em.
  int16_t lspace = NO_LENGTH;   // Operator
  int16_t rspace = NO_LENGTH;   // Operator
  int16_t minSize = NO_LENGTH;  // Operator
  int16_t maxSize = NO_LENGTH;  // Operator
  int16_t width = 0;            // Space
  uint16_t firstChild = NONE;
  uint16_t lastChild = NONE;
  uint16_t nextSibling = NONE;
  uint16_t parent = NONE;
  uint16_t textOffset = 0;  // token elements: into MathTree::text()
  uint16_t textLength = 0;
};

class MathTree {
 public:
  // A longer formula is not laid out; plainText() then stands in for it.
  static constexpr size_t MAX_NODES = 800;
  static constexpr size_t MAX_TEXT_BYTES = 4000;

  // Starts a formula at its <math> element.
  void begin(const char** atts);
  void startElement(const char* name, const char** atts);
  void characters(const char* text, int length);
  void endElement();

  bool displayBlock() const { return displayBlock_; }
  // False when the formula passed a limit above or memory ran out.
  bool complete() const { return !overflowed_ && nodeCount_ > 0; }
  const MathNode& node(const uint16_t index) const { return nodes_[index]; }
  std::string_view text(const MathNode& node) const { return {text_.get() + node.textOffset, node.textLength}; }
  static constexpr uint16_t root() { return 0; }
  size_t size() const { return nodeCount_; }
  size_t textBytes() const { return textBytes_; }
  // The formula's token text in document order, for when it cannot be laid out.
  std::string plainText() const;
  void clear();

 private:
  // Plain arrays grown with nothrow new: a formula too large for the free memory is
  // dropped (complete() turns false) where a growing std::vector would abort.
  std::unique_ptr<MathNode[]> nodes_;
  std::unique_ptr<char[]> text_;
  uint16_t nodeCount_ = 0;
  uint16_t nodeCapacity_ = 0;
  uint16_t textBytes_ = 0;
  uint16_t textCapacity_ = 0;
  uint16_t current_ = MathNode::NONE;
  uint16_t skipDepth_ = 0;     // inside <annotation>
  uint16_t unbuiltDepth_ = 0;  // elements opened after an overflow
  // Token text met after an overflow is kept behind the built nodes' text, for plainText().
  static constexpr uint16_t NO_TAIL = UINT16_MAX;
  uint16_t tailStart_ = NO_TAIL;
  bool unbuiltToken_ = false;  // the open unbuilt element is a token
  bool displayBlock_ = false;
  bool overflowed_ = false;

  uint16_t addNode(MathNode::Type type);
  bool addTextByte(char c);
};
