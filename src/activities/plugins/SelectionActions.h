#pragma once
#if CROSSPOINT_DESSEN_APPS

#include <cstdint>
#include <memory>
#include <string>

#include "components/OptionPopupLimits.h"

struct SelectionContext {
  std::string action, book, text;
  uint16_t spine = 0;
  uint32_t start = UINT32_MAX, end = UINT32_MAX;

  int read(uint8_t* out, uint32_t capacity) const;
};

// The reader owns this list only while the selection screen is open.
struct SelectionActions {
  static constexpr int MAX_ACTIONS = OptionPopupLimits::MAX_VISIBLE_OPTIONS;
  struct Action {
    std::string id, label, path;
  };
  std::unique_ptr<Action> items[MAX_ACTIONS];
  int count = 0;
  std::string appPath;
  std::unique_ptr<SelectionContext> launch;

  explicit SelectionActions(const std::string& book) : book(book) {}
  void discover();

 private:
  const std::string& book;
};
#endif
