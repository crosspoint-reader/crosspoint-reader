#include <FreeInkUI.h>
#include <gtest/gtest.h>

#include <initializer_list>

#include "activities/util/KeyTapGap.h"

namespace fui = freeink::ui;

namespace {
constexpr int TOP = 400;
constexpr int KEY_HEIGHT = 40;
constexpr int PADDING = 4;

class NullTarget final : public fui::DrawTarget {
 public:
  fui::Size measureText(fui::FontId, const char*, fui::TextStyle) const override { return {8, 16}; }
  int16_t lineHeight(fui::FontId) const override { return 16; }
  void fill(fui::Rect, fui::Paint, uint8_t, uint8_t) override {}
  void stroke(fui::Rect, fui::Paint, uint8_t, uint8_t, uint8_t) override {}
  void line(fui::Point, fui::Point, uint8_t, fui::Paint) override {}
  void triangle(fui::Point, fui::Point, fui::Point, fui::Paint) override {}
  void text(fui::Rect, const char*, fui::TextStyle) override {}
  void bitmap(fui::Rect, fui::BitmapRef, fui::BitmapMode, fui::Paint, fui::Rotation) override {}
};

using Buffer = fui::InteractionBuffer<56>;

void layOut(Buffer& keys, const fui::KeyboardLayoutId id, const int width, const int gap, const bool uniform) {
  NullTarget target;
  fui::DeviceContext device;
  device.width = static_cast<int16_t>(width);
  device.height = 1000;
  const fui::InputSnapshot noInput{};
  fui::Frame<56> frame(target, device, noInput, keys);
  fui::KeyboardProps props;
  props.layout = &fui::builtinKeyboardLayout(id);
  props.keyAction = 1;
  props.inputMask = fui::InputTouch;
  props.gap = props.rowGap = static_cast<int16_t>(gap);
  props.uniformKeyWidth = uniform;
  const int rows = props.layout->rowCount;
  const int height = rows * KEY_HEIGHT + (rows - 1) * gap + PADDING * 2;
  fui::keyboard(frame, {0, TOP, static_cast<int16_t>(width), static_cast<int16_t>(height)}, props);
}

int keyAt(const Buffer& keys, const int gap, int x, int y) {
  snapTapToKey(keys.data(), keys.count(), gap, x, y);
  for (size_t i = 0; i < keys.count(); ++i) {
    if (keys.data()[i].rect.contains(static_cast<int16_t>(x), static_cast<int16_t>(y))) return static_cast<int>(i);
  }
  return -1;
}
}  // namespace

TEST(KeyTapGap, NoGapBetweenKeysMissesInAnyLayout) {
  for (int layout = 0; layout <= static_cast<int>(fui::KeyboardLayoutId::GreekEl); ++layout) {
    for (const int width : {480, 528, 800}) {
      for (const int gap : {6, 7, 10}) {
        for (const bool uniform : {true, false}) {
          SCOPED_TRACE(testing::Message()
                       << "layout " << layout << " width " << width << " gap " << gap << " uniform " << uniform);
          Buffer keys;
          layOut(keys, static_cast<fui::KeyboardLayoutId>(layout), width, gap, uniform);
          ASSERT_GT(keys.count(), 20u);
          for (int i = 0; i < static_cast<int>(keys.count()); ++i) {
            const fui::Rect rect = keys.data()[i].rect;
            EXPECT_EQ(keyAt(keys, gap, rect.x, rect.y), i);
            EXPECT_EQ(keyAt(keys, gap, rect.right() - 1, rect.bottom() - 1), i);
            if (i + 1 == static_cast<int>(keys.count())) continue;
            const fui::Rect next = keys.data()[i + 1].rect;
            if (next.y == rect.y) {
              for (int x = rect.right(); x < next.x; ++x) {
                const int hit = keyAt(keys, gap, x, rect.y + KEY_HEIGHT / 2);
                EXPECT_TRUE(hit == i || hit == i + 1) << "x " << x << " hit " << hit;
              }
            }
            if (keys.data()[keys.count() - 1].rect.y == rect.y) continue;  // no row below
            for (int y = rect.bottom(); y < rect.bottom() + gap; ++y) {
              EXPECT_GE(keyAt(keys, gap, rect.x + rect.width / 2, y), 0) << "y " << y;
              if (next.y == rect.y) EXPECT_GE(keyAt(keys, gap, rect.right() + gap / 2, y), 0) << "corner y " << y;
            }
          }
        }
      }
    }
  }
}

TEST(KeyTapGap, TheNearerKeyWins) {
  fui::Interaction keys[2];
  keys[0].rect = {10, 10, 40, 40};
  keys[1].rect = {60, 10, 40, 40};
  int x = 53;
  int y = 30;
  snapTapToKey(keys, 2, 10, x, y);
  EXPECT_EQ(x, 49);
  x = 56;
  snapTapToKey(keys, 2, 10, x, y);
  EXPECT_EQ(x, 60);
  EXPECT_EQ(y, 30);
}

TEST(KeyTapGap, PointsAwayFromTheKeysStayPut) {
  fui::Interaction keys[1];
  keys[0].rect = {100, 100, 40, 40};
  for (const auto& point : {fui::Point{93, 120}, fui::Point{146, 120}, fui::Point{120, 93}, fui::Point{120, 146}}) {
    int x = point.x;
    int y = point.y;
    snapTapToKey(keys, 1, 6, x, y);
    EXPECT_EQ(x, point.x);
    EXPECT_EQ(y, point.y);
  }
  int x = 5;
  int y = 5;
  snapTapToKey(keys, 0, 6, x, y);
  EXPECT_EQ(x, 5);
}
