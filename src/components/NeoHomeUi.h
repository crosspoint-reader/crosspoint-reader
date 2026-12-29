#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "HomeCoverCache.h"
#include "NeoHomeLayout.h"
#include "RecentBooksStore.h"
#include "UiAppHost.h"

// Neo's Home screen: draws the layout chosen in Settings from its two parts, a
// menu and a book area. HomeActivity owns the books and what a selection does.
class NeoHomeUi final : public UiAppHost {
 public:
  explicit NeoHomeUi(GfxRenderer& renderer);

  // The first openedCount books were read before; the rest are filled in from
  // the Library. Both the vector and its order must stay as they are.
  void begin(const neo_home::Spec& spec, const std::vector<RecentBook>& books, int openedCount);

  const neo_home::Spec& spec() const { return layoutSpec; }
  bool hasCurrent() const { return openedCount > 0; }
  // Selection after a button press; counts books first, then the menu items.
  int step(neo_home::Band band, int selection, int direction) const;
  // Selection of a tapped book or menu item, or -1.
  int selectedAction(const MappedInputManager& input);
  // True when the cursor was hidden until now.
  bool showFocus() { return !std::exchange(focusVisible, true); }

  // Moves the selection and works out the geometry; centreBook is the one in
  // the middle of a carousel. True when a cover slot now shows another book, so
  // its thumbnail may still have to be made.
  bool update(int selection, int centreBook);
  int slotCount() const { return geometry.slots; }
  int bookInSlot(int slot) const { return slotBooks[slot]; }
  // Exact height to generate a slot's thumbnail at: rescaling a dithered 1-bit
  // image aliases badly.
  int thumbHeight(int slot) const;
  // Call after the thumbnails or cover paths of the books changed.
  void refreshCoverPaths();

 private:
  static void screenFn(UiScreen& screen, void* user);
  static void onAction(const freeink::ui::ActionEvent& event, void* user);
  void draw(UiScreen& screen);
  void drawStatusBar() const;
  void drawCovers(UiScreen& screen);
  void drawBadge(freeink::ui::DrawTarget& target, freeink::ui::Rect cover, int book) const;
  void drawCaption(freeink::ui::DrawTarget& target, freeink::ui::Rect cover, const RecentBook& book) const;
  void drawDetails(freeink::ui::DrawTarget& target, const RecentBook& book, int progress) const;
  void drawProgress(freeink::ui::DrawTarget& target, freeink::ui::Rect rect, int progress) const;
  void drawEmpty(UiScreen& screen);
  void drawMenu(UiScreen& screen);
  void drawFocus(freeink::ui::DrawTarget& target, freeink::ui::Rect rect) const;
  int bookCount() const { return static_cast<int>(books->size()); }

  static_assert(neo_home::MAX_BOOKS <= HomeCoverCache::MAX_COVERS);

  GfxRenderer& renderer;
  HomeCoverCache coverCache;
  const std::vector<RecentBook>* books = nullptr;
  neo_home::Spec layoutSpec{};
  neo_home::Geometry geometry;
  std::array<std::string, neo_home::MAX_BOOKS> coverPaths;
  std::array<int8_t, neo_home::MAX_BOOKS> slotBooks{};
  std::array<int8_t, neo_home::MAX_BOOKS> progress{};
  int openedCount = 0;
  int selected = 0;
  int pending = -1;
  bool focusVisible = false;
};
