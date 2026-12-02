#pragma once

#include <I18n.h>

#include <array>
#include <iterator>

#include "CrossPointSettings.h"

// Option labels for settings that more than one screen offers. A setting is
// stored as an index into its array, so keep the stored value order.

inline constexpr StrId ORIENTATION_IDS[] = {StrId::STR_PORTRAIT, StrId::STR_LANDSCAPE_CW,
                                            StrId::STR_ORIENTATION_INVERTED, StrId::STR_LANDSCAPE_CCW};
static_assert(std::size(ORIENTATION_IDS) == CrossPointSettings::ORIENTATION_COUNT);

inline constexpr StrId ALIGNMENT_IDS[] = {StrId::STR_JUSTIFY, StrId::STR_ALIGN_LEFT, StrId::STR_CENTER,
                                          StrId::STR_ALIGN_RIGHT, StrId::STR_BOOK_S_STYLE};
static_assert(std::size(ALIGNMENT_IDS) == CrossPointSettings::PARAGRAPH_ALIGNMENT_COUNT);

inline constexpr StrId CHARACTER_SPACING_IDS[] = {StrId::STR_SPACING_MINUS_2, StrId::STR_SPACING_MINUS_1,
                                                  StrId::STR_SPACING_ZERO, StrId::STR_SPACING_PLUS_1,
                                                  StrId::STR_SPACING_PLUS_2};
static_assert(std::size(CHARACTER_SPACING_IDS) == 2 * CrossPointSettings::CHARACTER_SPACING_OFFSET + 1);

inline constexpr StrId PROGRESS_BAR_IDS[] = {StrId::STR_BOOK, StrId::STR_CHAPTER, StrId::STR_HIDE};
static_assert(std::size(PROGRESS_BAR_IDS) == CrossPointSettings::STATUS_BAR_PROGRESS_BAR_COUNT);

inline constexpr StrId PROGRESS_BAR_THICKNESS_IDS[] = {StrId::STR_PROGRESS_BAR_THIN, StrId::STR_PROGRESS_BAR_MEDIUM,
                                                       StrId::STR_PROGRESS_BAR_THICK};
static_assert(std::size(PROGRESS_BAR_THICKNESS_IDS) == CrossPointSettings::STATUS_BAR_PROGRESS_BAR_THICKNESS_COUNT);

inline constexpr StrId STATUS_BAR_TITLE_IDS[] = {StrId::STR_BOOK, StrId::STR_CHAPTER, StrId::STR_HIDE};
static_assert(std::size(STATUS_BAR_TITLE_IDS) == CrossPointSettings::STATUS_BAR_TITLE_COUNT);

inline constexpr StrId XTC_STATUS_BAR_IDS[] = {StrId::STR_HIDE, StrId::STR_BOTTOM, StrId::STR_TOP};
static_assert(std::size(XTC_STATUS_BAR_IDS) == CrossPointSettings::XTC_STATUS_BAR_MODE_COUNT);

inline constexpr auto STATUS_BAR_PAGE_NUMBERS_IDS = [] {
  std::array<StrId, CrossPointSettings::STATUS_BAR_PAGE_NUMBERS_COUNT> ids{};
  ids[CrossPointSettings::PAGE_NUMBERS_HIDE] = StrId::STR_HIDE;
  ids[CrossPointSettings::PAGE_NUMBERS_RIGHT] = StrId::STR_DIR_RIGHT;
  ids[CrossPointSettings::PAGE_NUMBERS_LEFT] = StrId::STR_DIR_LEFT;
  return ids;
}();

inline constexpr auto STATUS_BAR_CLOCK_IDS = [] {
  std::array<StrId, CrossPointSettings::STATUS_BAR_CLOCK_MODE_COUNT> ids{};
  ids[CrossPointSettings::STATUS_BAR_CLOCK_HIDE] = StrId::STR_HIDE;
  ids[CrossPointSettings::STATUS_BAR_CLOCK_RIGHT] = StrId::STR_DIR_RIGHT;
  ids[CrossPointSettings::STATUS_BAR_CLOCK_LEFT] = StrId::STR_DIR_LEFT;
  return ids;
}();
