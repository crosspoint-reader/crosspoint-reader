#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "components/CharCount.h"
#include "fontIds.h"

class Bitmap;
class GfxRenderer;
struct RecentBook;
namespace freeink {
struct Icon;
namespace ui {
class DrawTarget;
struct HeaderProps;
struct Rect;
struct BitmapRef;
struct ListItem;
}  // namespace ui
}  // namespace freeink

struct Rect {
  int x;
  int y;
  int width;
  int height;

  explicit Rect(int x = 0, int y = 0, int width = 0, int height = 0) : x(x), y(y), width(width), height(height) {}
};

struct TabInfo {
  const char* label;
  bool selected;
};

struct ThemeMetrics {
  int batteryWidth;
  int batteryHeight;

  int topPadding;
  int batteryBarHeight;
  int headerHeight;
  int verticalSpacing;

  int previewPadding;
  int previewHeightPercent;

  int contentSidePadding;
  int listRowHeight;
  int listWithSubtitleRowHeight;
  // FreeInkUI list shape, consumed by uiThemeTokens() for screens rendered
  // through FreeInkApp: the theme supplies geometry and selection style, the
  // uiScale fonts supply the sizes. Plain data by design — the eventual
  // SD-card theme files will provide exactly these values.
  int listRowGap;          // vertical gap between rows
  int listRowRadius;       // row corner radius (RoundedRaff cards, Lyra pill)
  int listInset;           // horizontal inset of the whole list band
  int listSidePadding;     // text inset within a row
  int listSelectionStyle;  // 0=invert fill, 1=light pill, 2=underline, 3=triangle (fui::SelectionStyle order)
  int listScrollWidth;     // scroll indicator thickness
  int listScrollSide;      // 0 = right edge, 1 = left edge
  bool listTitleBold;      // bold row titles (RoundedRaff)
  // FreeInkUI header shape, same contract as the list fields above.
  int headerSidePadding;    // title text inset
  int headerUnderlineSize;  // bottom rule thickness (Lyra), 0 = none
  int headerTitleAlign;     // 0 = left, 1 = center, 2 = right (fui::TextAlign order)
  int headerBatterySide;    // 0 = right edge, 1 = left edge
  // Header status positioning is shared across built-in themes.
  // These legacy metrics no longer determine clock visibility or placement.
  bool headerShowsClock = true;
  // Ignored: the clock stays in the top-left corner until a user setting exists.
  bool headerClockCentered = false;
  int menuRowHeight;
  int menuSpacing;

  int tabSpacing;
  int tabBarHeight;
  int coverGridTabBarHeight = 72;
  // Selected-tab pill fills its equal-width slot (legacy RoundedRaff tabs)
  // instead of shrinking to hug the label (legacy Lyra tabs).
  bool tabPillFullSlot = false;

  int scrollBarWidth;
  int scrollBarRightOffset;

  int homeTopPadding;
  int homeCoverHeight;
  int homeCoverTileHeight;
  int homeRecentBooksCount;
  bool homeContinueReadingInMenu;
  int homeMenuTopOffset;

  int buttonHintsHeight;
  int sideButtonHintsWidth;

  int progressBarHeight;
  int progressBarMarginTop;
  int statusBarHorizontalMargin;
  int statusBarVerticalMargin;
  int keyboardKeyHeight;
  int keyboardKeySpacing;
  bool keyboardCenteredText;
  int keyboardVerticalOffset;
  int keyboardTextFieldWidthPercent;
  int keyboardWidthPercent;

  float popupTopOffsetRatio;
  int popupMarginX;
  int popupMarginY;
  int popupFrameThickness;
  int popupCornerRadius;
  bool popupTextBold;
  bool popupTextInverted;
  int popupTextBaselineOffsetY;
  int popupProgressBarHeight;
  bool popupProgressDrawOutline;
  bool popupProgressClampPercent;
  bool popupProgressFillInverted;
  bool popupProgressOutlineInverted;

  int optionPopupItemSpacing;
  int optionPopupInnerPadding;
  int optionPopupSelectionVPadding;
  int optionPopupDialogSideMargin;

  int textFieldHorizontalPadding;
  int textFieldNormalThickness;
  int textFieldCursorThickness;
  int textFieldLineEndOffset;

  // FreeInkUI control shape (the control center panel), same contract as the
  // list fields above: quick-setting tiles and slider step buttons, the
  // sheet's free-edge corners, and the capsule slider's corners (255 = full
  // stadium, i.e. radius = half the control height).
  int controlRadius;
  int sheetRadius;
  int capsuleRadius;
};

// How tall the tab band is on this device. Touch boards get a slightly taller band so the pills
// stay finger-sized; the themes' own tabBarHeight is the button-board figure.
//
// Shared rather than per-screen: Settings drives its FreeInkUI tab bar from this, and Library and
// the Insights screens pass it to drawTabBar. They sat 2px apart while only Settings knew about
// the touch figure, which is visible when you put the screens side by side.
constexpr int TOUCH_TAB_BAR_HEIGHT = 50;
inline int tabBandHeight(const ThemeMetrics& metrics, const bool hasTouch) {
  return hasTouch ? TOUCH_TAB_BAR_HEIGHT : metrics.tabBarHeight;
}

enum UIIcon {
  None = 0,
  Folder,
  Text,
  Image,
  Book,
  File,
  Recent,
  Settings,
  Transfer,
  Library,
  Plugins,
  Wifi,
  Hotspot,
  Bookmark,
  Stats,
  Usb,
  Blocks
};

// Default theme implementation (Classic Theme)
// Additional themes can inherit from this and override methods as needed

namespace BaseMetrics {
constexpr ThemeMetrics values = {.batteryWidth = 15,
                                 .batteryHeight = 12,
                                 .topPadding = 10,
                                 .batteryBarHeight = 20,
                                 .headerHeight = 84,
                                 .verticalSpacing = 10,
                                 .previewPadding = 12,
                                 .previewHeightPercent = 30,
                                 .contentSidePadding = 20,
                                 .listRowHeight = 30,
                                 .listWithSubtitleRowHeight = 50,
                                 .listRowGap = 0,
                                 .listRowRadius = 0,
                                 .listInset = 0,
                                 .listSidePadding = 20,
                                 .listSelectionStyle = 0,  // invert fill
                                 .listScrollWidth = 4,
                                 .listScrollSide = 0,
                                 .listTitleBold = false,
                                 .headerSidePadding = 18,
                                 .headerUnderlineSize = 0,
                                 .headerTitleAlign = 1,  // centered
                                 .headerBatterySide = 0,
                                 // Corner clock: a centered clock would collide with the centered title.
                                 .headerClockCentered = false,
                                 .menuRowHeight = 45,
                                 .menuSpacing = 8,
                                 .tabSpacing = 10,
                                 .tabBarHeight = 50,
                                 .scrollBarWidth = 4,
                                 .scrollBarRightOffset = 5,
                                 .homeTopPadding = 40,
                                 .homeCoverHeight = 400,
                                 .homeCoverTileHeight = 400,
                                 .homeRecentBooksCount = 1,
                                 .homeContinueReadingInMenu = false,
                                 .homeMenuTopOffset = 10,
                                 .buttonHintsHeight = 40,
                                 .sideButtonHintsWidth = 30,
                                 .progressBarHeight = 16,
                                 .progressBarMarginTop = 1,
                                 .statusBarHorizontalMargin = 5,
                                 .statusBarVerticalMargin = 19,
                                 .keyboardKeyHeight = 56,
                                 .keyboardKeySpacing = 0,
                                 .keyboardCenteredText = false,
                                 .keyboardVerticalOffset = -13,
                                 .keyboardTextFieldWidthPercent = 85,
                                 .keyboardWidthPercent = 94,
                                 .popupTopOffsetRatio = 0.075f,
                                 .popupMarginX = 15,
                                 .popupMarginY = 15,
                                 .popupFrameThickness = 2,
                                 .popupCornerRadius = 0,
                                 .popupTextBold = true,
                                 .popupTextInverted = true,
                                 .popupTextBaselineOffsetY = -2,
                                 .popupProgressBarHeight = 4,
                                 .popupProgressDrawOutline = false,
                                 .popupProgressClampPercent = false,
                                 .popupProgressFillInverted = true,
                                 .popupProgressOutlineInverted = true,
                                 .optionPopupItemSpacing = 6,
                                 .optionPopupInnerPadding = 16,
                                 .optionPopupSelectionVPadding = 4,
                                 .optionPopupDialogSideMargin = 20,
                                 .textFieldHorizontalPadding = 6,
                                 .textFieldNormalThickness = 1,
                                 .textFieldCursorThickness = 3,
                                 .textFieldLineEndOffset = 0,
                                 .controlRadius = 0,
                                 .sheetRadius = 0,
                                 .capsuleRadius = 0};
}

class BaseTheme {
 public:
  virtual ~BaseTheme() = default;

  // Component drawing methods
  static void setCheckboxRow(freeink::ui::ListItem& item, bool checked);
  static void drawCoverPlaceholder(const GfxRenderer& renderer, Rect rect);
  // Draws a pre-dithered cover thumb 1:1, centered and clipped to fill the
  // slot. Rescaling a dithered bitmap aliases badly, so overflow is cropped.
  static bool drawCoverThumbFill(const GfxRenderer& renderer, const Bitmap& bitmap, Rect slot, int xOffset = 0);
  static void drawProgressBar(const GfxRenderer& renderer, Rect rect, size_t current, size_t total);
  void drawBatteryLeft(const GfxRenderer& renderer, Rect rect,
                       bool showPercentage = true) const;  // Left aligned (reader mode)
  virtual void fillBatteryIcon(const GfxRenderer& renderer, Rect rect, uint16_t percentage) const;
  virtual void drawButtonHints(GfxRenderer& renderer, const char* btn1, const char* btn2, const char* btn3,
                               const char* btn4) const;
  // Shared by every theme's drawButtonHints(): centres a hint label in its box,
  // wrapping to two lines rather than overflowing when it's too wide to fit.
  static void drawHintLabel(const GfxRenderer& renderer, int fontId, const char* label, int x, int boxWidth, int boxTop,
                            int boxHeight);
  virtual void drawSideButtonHints(const GfxRenderer& renderer, const char* topBtn, const char* bottomBtn) const;
  // Menu row height as DRAWN by drawButtonMenu. HomeActivity builds its touch
  // grid from this, so hit bands always match the visuals (RoundedRaff derives
  // its row height from the font, not the metrics table).
  virtual int getMenuRowHeight(const GfxRenderer& renderer) const;
  virtual int getListRowStep(bool hasSubtitle) const;
  virtual int getListPageItems(int contentHeight, bool hasSubtitle) const;
  virtual void drawList(const GfxRenderer& renderer, Rect rect, int itemCount, int selectedIndex,
                        const std::function<std::string(int index)>& rowTitle,
                        const std::function<std::string(int index)>& rowSubtitle = nullptr,
                        const std::function<UIIcon(int index)>& rowIcon = nullptr,
                        const std::function<std::string(int index)>& rowValue = nullptr, bool highlightValue = false,
                        const std::function<bool(int index)>& rowDimmed = nullptr, bool showScrollbar = true) const;
  // Also draws the wall clock opposite the battery when the user enabled
  // SETTINGS.clockShowInHeader and the device has a time (from its clock chip, or the system clock
  // on boards without one). On touch boards a
  // tappable back button leads the band (see HeaderBackTapTarget); root
  // screens that own their stack bottom pass backButton = false.
  // underline: -1 leaves it to the theme (the Cover Grid theme draws no rule under any header),
  // 0 forces it off, 1 forces it on. Screens whose content starts flush against the header pass
  // the scroll state, so there the rule appears only once something has scrolled under it.
  virtual void drawHeader(const GfxRenderer& renderer, Rect rect, const char* title, const char* subtitle = nullptr,
                          bool backButton = true, int underline = -1) const;
  // The Library's header: the title opens a menu, so a chevron follows it, and a Files button sits
  // at the right edge. This frame registers no hit rects; `hits` receives the two tap targets.
  // titleFocused draws the key cursor around the title.
  struct MenuHeaderHits {
    Rect title;
    Rect files;
  };
  static void drawMenuHeader(const GfxRenderer& renderer, Rect rect, const char* title, bool backButton,
                             bool titleFocused, MenuHeaderHits* hits, bool filesFocused = false);
  // The pieces of that header for screens that build their own FreeInkUI header: the Files icon
  // for the trailing slot, and the chevron drawn after a left-aligned title, which returns the
  // title's tap target.
  static const freeink::Icon& menuFolderIcon();
  static const freeink::Icon& menuSearchIcon();
  static const freeink::Icon& menuRefreshIcon();
  // draw=false only measures, so a focus fill can go down before the header.
  static freeink::ui::Rect drawTitleMenu(freeink::ui::DrawTarget& target, freeink::ui::Rect band,
                                         const freeink::ui::HeaderProps& props, bool draw = true);
  // The key focus on a header control: a light grey fill under it, the same as a selected row.
  static void drawHeaderFocus(const GfxRenderer& renderer, Rect box);
  // Where the header draws its icon-only trailing button.
  static freeink::ui::Rect headerTrailingRect(freeink::ui::Rect band, const freeink::ui::HeaderProps& props);
  // Fill the battery/clock status chrome (settings + theme metrics) into
  // header props, so FUI-native screens drawing their own interactive header
  // carry the same band as drawHeader. Status text is styled with the
  // FONT_LABEL slot (bound to the fixed small font by makeUiTarget and
  // drawHeader). The label strings point at internal static buffers refreshed
  // per call (headers draw on the single render task).
  static void applyHeaderStatus(const GfxRenderer& renderer, freeink::ui::HeaderProps& props);

 private:
  static void drawHeaderBand(const GfxRenderer& renderer, Rect rect, const char* title, const char* subtitle,
                             bool backButton, int underline, bool titleFocused, MenuHeaderHits* menu,
                             bool filesFocused = false);

 public:
  // The header band every screen draws in: the caller's full-width rect inset
  // by the board's side insets, its top edge lowered by the board's
  // headerOffsetY (bottom edge fixed, so content below keeps its boundary).
  // Sets props.bleed so the band's fill and rule still span `rect`, and widens
  // the status line's edge inset to clear rounded corners. Call after
  // applyHeaderStatus.
  static freeink::ui::Rect headerBand(const GfxRenderer& renderer, freeink::ui::Rect rect,
                                      freeink::ui::HeaderProps& props);
  // Shared clock/battery positioning copied from Lyra (all themes),
  // without changing the header or content height.
  static constexpr int HEADER_STATUS_TOP = 10;
  static constexpr int HEADER_STATUS_HEIGHT = 20;
  static constexpr int HEADER_STATUS_EDGE_INSET = 22;
  static int headerStatusInset();
  virtual void drawSubHeader(const GfxRenderer& renderer, Rect rect, const char* label,
                             const char* rightLabel = nullptr) const;
  virtual void drawTabBar(const GfxRenderer& renderer, Rect rect, const std::vector<TabInfo>& tabs,
                          bool selected) const;
  // Offset keeping the selected tab inside `rect` when the row overruns it; 0 when it fits.
  // Each theme measures its own tabs, hence the font/padding parameters.
  static int tabScrollOffset(const GfxRenderer& renderer, Rect rect, const std::vector<TabInfo>& tabs, int fontId,
                             int extraPerTab, int spacing, int sidePad, bool boldSelected);
  virtual bool tabIndexFromPoint(const GfxRenderer& renderer, Rect rect, const std::vector<TabInfo>& tabs, int x, int y,
                                 int& index) const;
  virtual void drawRecentBookCover(GfxRenderer& renderer, Rect rect, const std::vector<RecentBook>& recentBooks,
                                   const int selectorIndex, bool& coverRendered, bool& coverBufferStored,
                                   bool& bufferRestored, std::function<bool()> storeCoverBuffer,
                                   int progressPercent = -1) const;
  virtual void drawButtonMenu(GfxRenderer& renderer, Rect rect, int buttonCount, int selectedIndex,
                              const std::function<std::string(int index)>& buttonLabel,
                              const std::function<UIIcon(int index)>& rowIcon) const;
  // A selection handle: a white disc with a black outline and one square corner, the corner being
  // the point that aims at the selected text.
  enum class HandleCorner : uint8_t { TopLeft, TopRight, BottomLeft, BottomRight };
  static void drawSelectionHandle(const GfxRenderer& renderer, Rect rect, HandleCorner corner);
  static int selectionHandleSize();
  // Selection action bar: a 32px outline icon over its label in each slot (see drawSelectionActions).
  static constexpr int SELECTION_ACTION_COUNT = 4;
  // Labels in the status bar's 8pt font: the icons lead, the words confirm them.
  static constexpr int SELECTION_ACTION_FONT_ID = SMALL_FONT_ID;
  static constexpr int SELECTION_ACTION_ICON_PX = 32;
  static constexpr int SELECTION_ACTION_GAP_PX = 4;
  // Air above the icons and below the labels.
  static constexpr int SELECTION_ACTION_VPAD_PX = 12;
  // The pointer on the bar's edge: this tall, twice this wide, aimed at anchorX.
  static constexpr int SELECTION_ACTION_TAIL_PX = 12;
  // Between the widest slot and its neighbours, and from the end labels to the card's sides.
  static constexpr int SELECTION_ACTION_SLOT_GAP_PX = 2;
  static constexpr int SELECTION_ACTION_EDGE_PX = 16;
  static constexpr int SELECTION_ACTION_RADIUS_PX = 12;
  // The actions in slot order: Define, Translate, Clip, Save.
  static constexpr uint8_t SELECTION_ACTION_TRANSLATE = 1;
  // The actions a bar shows, left to right, as indices into that order.
  struct SelectionActions {
    std::array<uint8_t, SELECTION_ACTION_COUNT> kinds{};
    int count = 0;
  };
  // All four, or without Translate (no Gemini key).
  static SelectionActions selectionActions(bool translate);
  // Each shown slot's width: its label or its icon, whichever is wider. Slots past count are 0.
  using SelectionActionWidths = std::array<int, SELECTION_ACTION_COUNT>;
  static SelectionActionWidths selectionActionWidths(const GfxRenderer& renderer, const SelectionActions& actions);
  // Outline of the card and its pointer.
  static constexpr int SELECTION_ACTION_LINE_PX = 2;
  // anchorX < 0 draws no pointer.
  static void drawSelectionActions(const GfxRenderer& renderer, Rect rect, const SelectionActions& actions,
                                   int anchorX = -1, bool pointUp = false);
  virtual Rect drawPopup(const GfxRenderer& renderer, const char* message) const;
  virtual void fillPopupProgress(const GfxRenderer& renderer, const Rect& layout, const int progress) const;
  static void drawStatusBar(GfxRenderer& renderer, const float bookProgress, const int currentPage, const int pageCount,
                            std::string title, const int paddingBottom = 0, const int textYOffset = 0,
                            const bool fillMargin = true, const bool isPageBookmarked = false,
                            const bool pageCountEstimated = false, int timeLeftSeconds = -1, CharCount chars = {});
  static void drawHelpText(const GfxRenderer& renderer, Rect rect, const char* label);
  virtual void drawTextField(const GfxRenderer& renderer, Rect rect, const int textWidth, bool cursorMode = false,
                             int contentStartX = 0, int contentWidth = 0) const;
  virtual bool showsFileIcons() const { return false; }
  // Thumb generation height for home covers; 0 means use metrics.homeCoverHeight.
  // Themes with slots wider than 0.6 aspect override this so covers still fill.
  virtual int homeCoverThumbHeight(const GfxRenderer&) const { return 0; }

  // Shared constants and helpers for battery drawing (used by all themes)
  static constexpr int batteryPercentSpacing = 4;
  static void drawBatteryOutline(const GfxRenderer& renderer, int x, int y, int battWidth, int rectHeight);
  static void drawBatteryLightningBolt(const GfxRenderer& renderer, int boltX, int boltY);

 protected:
  // Prewarm the font cache for rows [first, end) of a list/menu before drawing them. Non-Latin
  // labels (Japanese file names, or the whole UI language set to Japanese) otherwise go through
  // FontDecompressor's single hot-group fallback: one full ~64KB group decompression per glyph
  // that lands in a different group, i.e. seconds per render. Pure-ASCII text skips the prewarm
  // entirely (the hot group already serves it), so English screens pay nothing.
  // Claims page slots from a tiny shared pool -- when it returns true, callers MUST pair with
  // releaseRowPrewarm() after drawing (see LyraTheme::drawRecentBookCover for what an unreleased
  // prewarm does). Returns false (nothing claimed, nothing to release) for pure-ASCII text.
  static bool prewarmRows(const GfxRenderer& renderer, int fontId, uint8_t styleMask, int first, int end,
                          const std::function<std::string(int index)>& label);
  static void releaseRowPrewarm(const GfxRenderer& renderer);
};
