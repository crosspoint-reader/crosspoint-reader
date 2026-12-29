#include "SettingsList.h"

#include <array>
#include <string_view>

#include "SettingLabels.h"
#include "components/NeoHomeLayout.h"

namespace {

using S = CrossPointSettings;
using Labels = std::span<const StrId>;

// Load and save walk the same rows, so the board conditions must be fixed before
// settings load. Runtime probes belong in isHiddenOnDevice().
enum Flag : uint8_t {
  OBFUSCATED = 1 << 0,
  TEXT_SETTINGS = 1 << 1,
  WEB_HIDDEN = 1 << 2,
  TOUCH_ONLY = 1 << 3,
  BUTTONS_ONLY = 1 << 4,
  HOME_KEY_ONLY = 1 << 5,
  DOUBLE_CLICK_ONLY = 1 << 6,
};

// One row of SETTINGS_TABLE: plain data that stays in flash until expand().
struct SettingDef {
  // Selects the member of Access in use.
  enum class Source : uint8_t { Field, KoChoice, KoText, Builder };
  struct ChoiceAccess {
    uint8_t (*get)();
    void (*set)(uint8_t);
  };
  struct TextAccess {
    std::string (*get)();
    void (*set)(const std::string&);
  };
  union Access {
    uint8_t S::* field;
    ChoiceAccess choice;
    TextAccess text;
    SettingInfo (*build)();
  };

  const char* key = nullptr;
  Source source = Source::Field;
  SettingType type = SettingType::TOGGLE;
  uint8_t flags = 0;
  uint8_t labelCount = 0;
  Access access{.field = nullptr};
  const StrId* labels = nullptr;
  StrId nameId{};
  StrId category = StrId::STR_NONE_OPT;
  SettingInfo::ValueRange range{};
};
using Source = SettingDef::Source;

// Option labels written inside a row; equal lists share one array.
template <StrId... Ids>
inline constexpr StrId LABELS[] = {Ids...};

constexpr SettingDef toggle(StrId nameId, uint8_t S::* field, const char* key, StrId category, uint8_t flags = 0) {
  return {.key = key, .flags = flags, .access = {.field = field}, .nameId = nameId, .category = category};
}

constexpr SettingDef choice(StrId nameId, uint8_t S::* field, Labels labels, const char* key, StrId category,
                            uint8_t flags = 0) {
  return {.key = key,
          .type = SettingType::ENUM,
          .flags = flags,
          .labelCount = static_cast<uint8_t>(labels.size()),
          .access = {.field = field},
          .labels = labels.data(),
          .nameId = nameId,
          .category = category};
}

constexpr SettingDef value(StrId nameId, uint8_t S::* field, SettingInfo::ValueRange range, const char* key,
                           StrId category, uint8_t flags = 0) {
  SettingDef d = toggle(nameId, field, key, category, flags);
  d.type = SettingType::VALUE;
  d.range = range;
  return d;
}

// KOReader Sync settings live in KOReaderCredentialStore, so they use accessors.
// expand() saves the store after each set().
constexpr SettingDef koChoice(StrId nameId, Labels labels, SettingDef::ChoiceAccess access, const char* key) {
  SettingDef d = choice(nameId, nullptr, labels, key, StrId::STR_KOREADER_SYNC);
  d.source = Source::KoChoice;
  d.access = {.choice = access};
  return d;
}

constexpr SettingDef koString(StrId nameId, SettingDef::TextAccess access, const char* key, uint8_t flags = 0) {
  return {.key = key,
          .source = Source::KoText,
          .type = SettingType::STRING,
          .flags = flags,
          .access = {.text = access},
          .nameId = nameId,
          .category = StrId::STR_KOREADER_SYNC};
}

// For entries that need runtime data, such as options that depend on the board.
constexpr SettingDef built(SettingInfo (*build)(), uint8_t flags = 0) {
  return {.source = Source::Builder, .flags = flags, .access = {.build = build}};
}

#if FREEINK_CAP_TOUCH
constexpr SettingDef homeButton(size_t gesture) {
  return choice(home_button::GESTURE_LABELS[gesture], home_button::FIELDS[gesture], home_button::ACTION_LABELS,
                home_button::KEYS[gesture], StrId::STR_CAT_CONTROLS, HOME_KEY_ONLY);
}
#endif

#if FREEINK_DEVICE_METALIO_EINK4_PLUS
constexpr SettingDef shortcutButton(size_t gesture) {
  return choice(shortcut_button::GESTURE_LABELS[gesture], shortcut_button::FIELDS[gesture], home_button::ACTION_LABELS,
                shortcut_button::KEYS[gesture], StrId::STR_CAT_CONTROLS);
}
#endif

// Enum settings are persisted as numeric values. Assign these labels by enum
// value so a reordered menu or enum cannot silently swap their behavior.
constexpr auto SLEEP_SCREEN_VALUES = [] {
  std::array<StrId, S::SLEEP_SCREEN_MODE_COUNT> values{};
  values[S::DARK] = StrId::STR_DARK;
  values[S::LIGHT] = StrId::STR_LIGHT;
  values[S::CUSTOM] = StrId::STR_CUSTOM;
  values[S::COVER] = StrId::STR_COVER;
  values[S::COVER_CUSTOM] = StrId::STR_COVER_CUSTOM;
  values[S::BLANK] = StrId::STR_NONE_OPT;
  values[S::QUICK_RESUME] = StrId::STR_QUICK_RESUME;
  values[S::TRANSPARENT_CUSTOM] = StrId::STR_TRANSPARENT;
  values[S::COVER_TRANSPARENT] = StrId::STR_COVER_TRANSPARENT;
  return values;
}();

// Labels indexed by UI_THEME. Boards without PSRAM do not offer Cover Grid, so
// the settings UI works with positions in the offered list, not enum values.
constexpr auto UI_THEME_IDS = [] {
  std::array<StrId, S::UI_THEME_COUNT> values{};
  values[S::CLASSIC] = StrId::STR_THEME_CLASSIC;
  values[S::LYRA] = StrId::STR_THEME_LYRA;
  values[S::LYRA_3_COVERS] = StrId::STR_THEME_LYRA_EXTENDED;
  values[S::ROUNDEDRAFF] = StrId::STR_THEME_ROUNDEDRAFF;
  values[S::COVER_GRID] = StrId::STR_THEME_COVER_GRID;
  values[S::NEO] = StrId::STR_THEME_NEO;
  return values;
}();

uint8_t uiThemeDisplayValue() {
  const uint8_t theme = SETTINGS.uiTheme;
  if (UITheme::supportsCoverGrid() || theme < S::COVER_GRID) return theme;
  // Cover Grid runs as Lyra here (UITheme::setTheme), so show it as Lyra.
  return theme == S::COVER_GRID ? S::LYRA : theme - 1;
}

void setUiThemeFromDisplayValue(const uint8_t displayValue) {
  const bool afterMissing = !UITheme::supportsCoverGrid() && displayValue >= S::COVER_GRID;
  SETTINGS.uiTheme = afterMissing ? displayValue + 1 : displayValue;
}

SettingInfo buildUiThemeSetting() {
  std::vector<StrId> labels(UI_THEME_IDS.begin(), UI_THEME_IDS.end());
  if (!UITheme::supportsCoverGrid()) labels.erase(labels.begin() + S::COVER_GRID);
  return SettingInfo::DynamicEnum(StrId::STR_UI_THEME, std::move(labels), uiThemeDisplayValue,
                                  setUiThemeFromDisplayValue, "uiTheme", StrId::STR_CAT_DISPLAY);
}

constexpr auto HOME_LAYOUT_IDS = [] {
  std::array<StrId, neo_home::LAYOUT_COUNT> values{};
  values[neo_home::LIST_1] = StrId::STR_HOME_LIST_1;
  values[neo_home::LIST_2] = StrId::STR_HOME_LIST_2;
  values[neo_home::LIST_3] = StrId::STR_HOME_LIST_3;
  values[neo_home::GRID_1] = StrId::STR_HOME_GRID_1;
  values[neo_home::GRID_CAROUSEL] = StrId::STR_HOME_GRID_CAROUSEL;
  values[neo_home::GRID_2X2] = StrId::STR_HOME_GRID_2X2;
  values[neo_home::GRID_3X2] = StrId::STR_HOME_GRID_3X2;
  values[neo_home::TABS_1] = StrId::STR_HOME_TABS_1;
  values[neo_home::TABS_CAROUSEL] = StrId::STR_HOME_TABS_CAROUSEL;
  values[neo_home::TABS_2X2] = StrId::STR_HOME_TABS_2X2;
  values[neo_home::TABS_3X2] = StrId::STR_HOME_TABS_3X2;
  values[neo_home::TABS_CURRENT] = StrId::STR_HOME_TABS_CURRENT;
  return values;
}();

SettingInfo buildHomeLayoutSetting() {
  return SettingInfo::DynamicEnum(
      StrId::STR_HOME_LAYOUT, std::vector<StrId>(HOME_LAYOUT_IDS.begin(), HOME_LAYOUT_IDS.end()), UITheme::homeLayout,
      [](const uint8_t layout) { SETTINGS.homeLayout = layout; }, "homeLayout", StrId::STR_CAT_DISPLAY);
}

constexpr SettingDef SETTINGS_TABLE[] = {
    // --- Display ---
    choice(StrId::STR_SLEEP_SCREEN, &S::sleepScreen, SLEEP_SCREEN_VALUES, "sleepScreen", StrId::STR_CAT_DISPLAY),
    choice(StrId::STR_SLEEP_COVER_MODE, &S::sleepScreenCoverMode, LABELS<StrId::STR_FIT, StrId::STR_CROP>,
           "sleepScreenCoverMode", StrId::STR_CAT_DISPLAY),
    choice(StrId::STR_SLEEP_COVER_FILTER, &S::sleepScreenCoverFilter,
           LABELS<StrId::STR_NONE_OPT, StrId::STR_FILTER_CONTRAST, StrId::STR_INVERTED>, "sleepScreenCoverFilter",
           StrId::STR_CAT_DISPLAY),
    choice(StrId::STR_QUICK_RESUME_TIMEOUT, &S::quickResumeSleepScreen,
           LABELS<StrId::STR_STATE_OFF, StrId::STR_STATE_ON>, "quickResumeSleepScreen", StrId::STR_CAT_DISPLAY),
    choice(StrId::STR_HIDE_BATTERY, &S::hideBatteryPercentage,
           LABELS<StrId::STR_NEVER, StrId::STR_IN_READER, StrId::STR_ALWAYS>, "hideBatteryPercentage",
           StrId::STR_CAT_DISPLAY),
    choice(StrId::STR_REFRESH_FREQ, &S::refreshFrequency,
           LABELS<StrId::STR_PAGES_1, StrId::STR_PAGES_5, StrId::STR_PAGES_10, StrId::STR_PAGES_15, StrId::STR_PAGES_30,
                  StrId::STR_NEVER>,
           "refreshFrequency", StrId::STR_CAT_DISPLAY),
    built(buildUiThemeSetting),
    built(buildHomeLayoutSetting),
    toggle(StrId::STR_SUNLIGHT_FADING_FIX, &S::fadingFix, "fadingFix", StrId::STR_CAT_DISPLAY, BUTTONS_ONLY),
#if FREEINK_CAP_FRONTLIGHT
    toggle(StrId::STR_RESTORE_LIGHT_ON_WAKE, &S::frontlightRestoreOnWake, "frontlightRestoreOnWake",
           StrId::STR_CAT_DISPLAY),
#endif
    // Night mode = inverted output polarity everywhere (ActivityManager
    // applies it to every activity), so it lives in the Display category.
    toggle(StrId::STR_NIGHT_MODE, &S::screenInverted, "screenInverted", StrId::STR_CAT_DISPLAY),

    // --- Reader ---
    // Built-in font-family entry. Replaced per-call with a registry-aware
    // version when SD fonts are installed.
    choice(StrId::STR_FONT_FAMILY, &S::fontFamily, LABELS<StrId::STR_NOTO_SANS>, "fontFamily", StrId::STR_CAT_READER,
           TEXT_SETTINGS),
    // Placeholder: the selectable sizes depend on the active font family, so
    // UI callers replace this entry with buildFontSizeSetting(). It only
    // fixes the setting's position in the Reader category.
    choice(StrId::STR_FONT_SIZE, nullptr, {}, "fontSize", StrId::STR_CAT_READER, TEXT_SETTINGS),
    // "lineHeight": fromJson() moves older "lineSpacing" saves up one slot for the added 1.0.
    choice(StrId::STR_LINE_SPACING, &S::lineSpacing, LINE_SPACING_IDS, "lineHeight", StrId::STR_CAT_READER,
           TEXT_SETTINGS),
    value(StrId::STR_WORD_SPACING, &S::wordSpacing, {S::WORD_SPACING_MIN, S::WORD_SPACING_MAX, S::WORD_SPACING_STEP},
          "wordSpacing", StrId::STR_CAT_READER, TEXT_SETTINGS),
    choice(StrId::STR_CHARACTER_SPACING, &S::characterSpacing, CHARACTER_SPACING_IDS, "characterSpacing",
           StrId::STR_CAT_READER, TEXT_SETTINGS),
    value(StrId::STR_SCREEN_MARGIN, &S::screenMargin,
          {S::SCREEN_MARGIN_MIN, S::SCREEN_MARGIN_MAX, S::SCREEN_MARGIN_STEP}, "screenMargin", StrId::STR_CAT_READER,
          TEXT_SETTINGS),
    choice(StrId::STR_PARA_ALIGNMENT, &S::paragraphAlignment, ALIGNMENT_IDS, "paragraphAlignment",
           StrId::STR_CAT_READER, TEXT_SETTINGS),
    toggle(StrId::STR_EMBEDDED_STYLE, &S::embeddedStyle, "embeddedStyle", StrId::STR_CAT_READER, TEXT_SETTINGS),
#if CROSSPOINT_VECTOR_FONTS
    choice(StrId::STR_PUBLISHER_FONTS, &S::publisherFonts,
           LABELS<StrId::STR_STATE_OFF, StrId::STR_PUBLISHER_FONTS_ACCENTS, StrId::STR_PUBLISHER_FONTS_ALL>,
           "publisherFonts", StrId::STR_CAT_READER, TEXT_SETTINGS),
#endif
    toggle(StrId::STR_FOCUS_READING, &S::focusReadingEnabled, "focusReadingEnabled", StrId::STR_CAT_READER,
           TEXT_SETTINGS),
    toggle(StrId::STR_READING_GUIDELINES, &S::readingGuidelinesEnabled, "readingGuidelinesEnabled",
           StrId::STR_CAT_READER, TEXT_SETTINGS),
    toggle(StrId::STR_HYPHENATION, &S::hyphenationEnabled, "hyphenationEnabled", StrId::STR_CAT_READER, TEXT_SETTINGS),
    choice(StrId::STR_ORIENTATION, &S::orientation, ORIENTATION_IDS, "orientation", StrId::STR_CAT_READER),
    toggle(StrId::STR_EXTRA_SPACING, &S::extraParagraphSpacing, "extraParagraphSpacing", StrId::STR_CAT_READER,
           TEXT_SETTINGS),
    // UI callers replace this entry with buildParagraphIndentSetting(); CrossPointSettings saves it manually.
    choice(StrId::STR_PARAGRAPH_INDENTATION, nullptr, {}, "paragraphIndentSpaces", StrId::STR_CAT_READER,
           TEXT_SETTINGS),
    toggle(StrId::STR_TEXT_AA, &S::textAntiAliasing, "textAntiAliasing", StrId::STR_CAT_READER, TEXT_SETTINGS),
    choice(StrId::STR_IMAGES, &S::imageRendering,
           LABELS<StrId::STR_IMAGES_DISPLAY, StrId::STR_IMAGES_PLACEHOLDER, StrId::STR_IMAGES_SUPPRESS,
                  StrId::STR_IMAGES_DISPLAY_BW>,
           "imageRendering", StrId::STR_CAT_READER),
    choice(StrId::STR_READER_MENU_STYLE, &S::readerMenuStyle,
           LABELS<StrId::STR_MENU_STYLE_LIST, StrId::STR_MENU_STYLE_TOOLBAR>, "readerMenuStyle", StrId::STR_CAT_READER),
    toggle(StrId::STR_SAVE_VOCABULARY_LOOKUPS, &S::vocabularyHistoryEnabled, "vocabularyHistoryEnabled",
           StrId::STR_CAT_READER),

// --- Controls ---
#if FREEINK_CAP_HAPTIC
    choice(StrId::STR_VIBRATION, &S::vibration,
           LABELS<StrId::STR_VIBRATION_TOUCH, StrId::STR_VIBRATION_TOUCH_PAGE, StrId::STR_STATE_OFF>, "vibration",
           StrId::STR_CAT_CONTROLS),
    choice(StrId::STR_HAPTIC_INTENSITY, &S::hapticIntensity,
           LABELS<StrId::STR_HAPTIC_LOW, StrId::STR_HAPTIC_MEDIUM, StrId::STR_HAPTIC_HIGH>, "hapticIntensity",
           StrId::STR_CAT_CONTROLS),
#endif
    choice(StrId::STR_SIDE_BTN_LAYOUT, &S::sideButtonLayout,
           LABELS<StrId::STR_PREV_NEXT, StrId::STR_NEXT_PREV, StrId::STR_DISABLED, StrId::STR_NEXT_NEXT,
                  StrId::STR_PREV_PREV>,
           "sideButtonLayout", StrId::STR_CAT_CONTROLS),
#if FREEINK_DEVICE_PICCO
    choice(StrId::STR_SLIDE_SWITCH, &S::slideSwitchAction,
           LABELS<StrId::STR_FRONTLIGHT, StrId::STR_NIGHT_MODE, StrId::STR_TOUCH_READER_CONTROLS>, "slideSwitchAction",
           StrId::STR_CAT_CONTROLS),
#endif
#if FREEINK_CAP_TOUCH
    // The reader menu style stays available on button boards (the toolbar
    // chrome is button-navigable); only the touch controls are hidden.
    toggle(StrId::STR_TOUCH_READER_CONTROLS, &S::touchReaderControls, "touchReaderControls", StrId::STR_CAT_CONTROLS,
           TOUCH_ONLY),
    toggle(StrId::STR_SWIPE_NEXT_PAGE, &S::nextPageSwipe, "nextPageSwipe", StrId::STR_CAT_CONTROLS, TOUCH_ONLY),
    toggle(StrId::STR_SWIPE_PREV_PAGE, &S::prevPageSwipe, "prevPageSwipe", StrId::STR_CAT_CONTROLS, TOUCH_ONLY),
#if FREEINK_CAP_TOUCH && FREEINK_CAP_FRONTLIGHT
    toggle(StrId::STR_EDGE_LIGHT_SWIPES, &S::edgeLightSwipes, "edgeLightSwipes", StrId::STR_CAT_CONTROLS, TOUCH_ONLY),
#endif
    // The bottom-edge swipe only makes sense where the menu stays reachable
    // without it and the edge is free (the capacitive Home key); everywhere else
    // that swipe is Home, and the center tap is the primary path. Only touch
    // builds have the Home key, because the touch controller reports it.
    toggle(StrId::STR_SWIPE_UP_READER_MENU, &S::menuSwipeUp, "menuSwipeUp", StrId::STR_CAT_CONTROLS, HOME_KEY_ONLY),
#endif
    toggle(StrId::STR_FRONT_BTN_FOLLOW_ORIENTATION, &S::frontButtonFollowOrientation, "frontButtonFollowOrientation",
           StrId::STR_CAT_CONTROLS, BUTTONS_ONLY),
    toggle(StrId::STR_SIDE_BTN_FOLLOW_ORIENTATION, &S::sideButtonFollowOrientation, "sideButtonFollowOrientation",
           StrId::STR_CAT_CONTROLS),
    choice(StrId::STR_LONG_PRESS_BEHAVIOR, &S::longPressButtonBehavior,
           LABELS<StrId::STR_LONG_PRESS_BEHAVIOR_OFF, StrId::STR_LONG_PRESS_BEHAVIOR_SKIP,
                  StrId::STR_LONG_PRESS_BEHAVIOR_ORIENTATION>,
           "longPressButtonBehavior", StrId::STR_CAT_CONTROLS),
    built(buildLongPressMenuSetting),
    built(buildDoublePowerButtonSetting, DOUBLE_CLICK_ONLY),
    built(buildShortPowerButtonSetting),
    // Always persisted; isHiddenOnDevice() hides it when the IMU probe fails.
    choice(StrId::STR_TILT_PAGE_TURN, &S::tiltPageTurn,
           LABELS<StrId::STR_STATE_OFF, StrId::STR_NORMAL, StrId::STR_INVERTED>, "tiltPageTurn",
           StrId::STR_CAT_CONTROLS),
    toggle(StrId::STR_BACK_SHORT_TO_FILE_BROWSER, &S::backShortToFileBrowser, "backShortToFileBrowser",
           StrId::STR_CAT_CONTROLS, BUTTONS_ONLY),

    // Persisted here; set from the Connectivity -> Plugins popup.
    toggle(StrId::STR_PLUGINS, &S::pluginsEnabled, "pluginsEnabled", StrId::STR_NONE_OPT, WEB_HIDDEN),
    toggle(StrId::STR_PLUGIN_HUB, &S::pluginHubPromptHidden, "pluginHubPromptHidden", StrId::STR_NONE_OPT, WEB_HIDDEN),

    // --- System ---
    value(StrId::STR_TIME_TO_SLEEP, &S::sleepTimeoutMinutes,
          {S::MIN_SLEEP_TIMEOUT_MINUTES, S::MAX_SLEEP_TIMEOUT_MINUTES, 1}, "sleepTimeoutMinutes",
          StrId::STR_CAT_SYSTEM),
    toggle(StrId::STR_SHOW_HIDDEN_FILES, &S::showHiddenFiles, "showHiddenFiles", StrId::STR_CAT_SYSTEM),
    toggle(StrId::STR_SHOW_FILE_EXTENSIONS, &S::showFileExtensions, "showFileExtensions", StrId::STR_CAT_SYSTEM),
    toggle(StrId::STR_LIBRARY_USE_METADATA, &S::libraryUseMetadata, "libraryUseMetadata", StrId::STR_CAT_SYSTEM),
    toggle(StrId::STR_LIBRARY_RECENT_OPENED_ONLY, &S::libraryRecentOpenedOnly, "libraryRecentOpenedOnly",
           StrId::STR_CAT_SYSTEM),
    toggle(StrId::STR_REMOVE_READ_FROM_RECENTS, &S::removeReadBooksFromRecents, "removeReadBooksFromRecents",
           StrId::STR_CAT_SYSTEM),
    toggle(StrId::STR_MOVE_FINISHED_TO_READ, &S::moveFinishedToReadFolder, "moveFinishedToReadFolder",
           StrId::STR_CAT_SYSTEM),

    // OPDS download options: category-less, so neither the device Settings
    // screen nor the web settings cards list them; both OPDS server screens do.
    built([] {
      return SettingInfo::String(StrId::STR_OPDS_DOWNLOAD_FOLDER, &SETTINGS.opdsDownloadFolder[0],
                                 sizeof(SETTINGS.opdsDownloadFolder), "opdsDownloadFolder");
    }),
    choice(StrId::STR_OPDS_FILENAME_FORMAT, &S::opdsFilenameFormat,
           LABELS<StrId::STR_FMT_AUTHOR_TITLE, StrId::STR_FMT_TITLE_AUTHOR, StrId::STR_FMT_TITLE,
                  StrId::STR_FMT_SERVER_FILENAME>,
           "opdsFilenameFormat", StrId::STR_NONE_OPT),

    // Frontlight quick-panel state: the swipe panel owns it on the device, and
    // its category is a web group only, so the device Settings screen leaves it out.
    value(StrId::STR_BRIGHTNESS, &S::frontlightBrightness, {0, 100, 5}, "frontlightBrightness", StrId::STR_FRONTLIGHT),
#if FREEINK_CAP_WARMLIGHT
    value(StrId::STR_WARMTH, &S::frontlightWarmth, {0, 100, 5}, "frontlightWarmth", StrId::STR_FRONTLIGHT),
#endif
    toggle(StrId::STR_FRONTLIGHT, &S::frontlightOn, "frontlightOn", StrId::STR_FRONTLIGHT),

    // --- KOReader Sync (web-only, uses KOReaderCredentialStore) ---
    koString(StrId::STR_KOREADER_USERNAME,
             {[] { return KOREADER_STORE.getUsername(); },
              [](const std::string& v) { KOREADER_STORE.setCredentials(v, KOREADER_STORE.getPassword()); }},
             "koUsername"),
    koString(StrId::STR_KOREADER_PASSWORD,
             {[] { return KOREADER_STORE.getPassword(); },
              [](const std::string& v) { KOREADER_STORE.setCredentials(KOREADER_STORE.getUsername(), v); }},
             "koPassword", OBFUSCATED),
    koString(
        StrId::STR_SYNC_SERVER_URL,
        {[] { return KOREADER_STORE.getServerUrl(); }, [](const std::string& v) { KOREADER_STORE.setServerUrl(v); }},
        "koServerUrl"),
    koString(StrId::STR_KOREADER_CUSTOM_HEADER_1_NAME,
             {[] { return KOREADER_STORE.getCustomHeaders()[0].name; },
              [](const std::string& v) {
                KOREADER_STORE.setCustomHeader(0, v, KOREADER_STORE.getCustomHeaders()[0].value);
              }},
             "koHeader1Name"),
    koString(
        StrId::STR_KOREADER_CUSTOM_HEADER_1_VALUE,
        {[] { return KOREADER_STORE.getCustomHeaders()[0].value; },
         [](const std::string& v) { KOREADER_STORE.setCustomHeader(0, KOREADER_STORE.getCustomHeaders()[0].name, v); }},
        "koHeader1Value", OBFUSCATED),
    koString(StrId::STR_KOREADER_CUSTOM_HEADER_2_NAME,
             {[] { return KOREADER_STORE.getCustomHeaders()[1].name; },
              [](const std::string& v) {
                KOREADER_STORE.setCustomHeader(1, v, KOREADER_STORE.getCustomHeaders()[1].value);
              }},
             "koHeader2Name"),
    koString(
        StrId::STR_KOREADER_CUSTOM_HEADER_2_VALUE,
        {[] { return KOREADER_STORE.getCustomHeaders()[1].value; },
         [](const std::string& v) { KOREADER_STORE.setCustomHeader(1, KOREADER_STORE.getCustomHeaders()[1].name, v); }},
        "koHeader2Value", OBFUSCATED),
    koChoice(StrId::STR_SERVER_TYPE, LABELS<StrId::STR_CROSSPOINT, StrId::STR_KOSYNC_SERVER, StrId::STR_OTHER>,
             {[] { return static_cast<uint8_t>(KOREADER_STORE.getServerType()); },
              [](uint8_t v) { KOREADER_STORE.setServerType(static_cast<KOReaderServerType>(v)); }},
             "koServerType"),
    koChoice(StrId::STR_DOCUMENT_MATCHING, LABELS<StrId::STR_FILENAME, StrId::STR_BINARY>,
             {[] { return static_cast<uint8_t>(KOREADER_STORE.getMatchMethod()); },
              [](uint8_t v) { KOREADER_STORE.setMatchMethod(static_cast<DocumentMatchMethod>(v)); }},
             "koMatchMethod"),
    koChoice(StrId::STR_SEND_METADATA, LABELS<StrId::STR_STATE_OFF, StrId::STR_STATE_ON>,
             {[] { return static_cast<uint8_t>(KOREADER_STORE.getSendMetadata()); },
              [](uint8_t v) { KOREADER_STORE.setSendMetadata(v != 0); }},
             "koSendMetadata"),
    koChoice(StrId::STR_SYNC_BEHAVIOR, LABELS<StrId::STR_ASK_EVERY_TIME, StrId::STR_SMART_SYNC>,
             {[] { return static_cast<uint8_t>(KOREADER_STORE.getSyncBehavior()); },
              [](uint8_t v) { KOREADER_STORE.setSyncBehavior(static_cast<KOReaderSyncBehavior>(v)); }},
             "koSyncBehavior"),
    koChoice(StrId::STR_SYNC_CLIPPINGS, LABELS<StrId::STR_STATE_OFF, StrId::STR_STATE_ON>,
             {[] { return static_cast<uint8_t>(KOREADER_STORE.getSyncClippings()); },
              [](uint8_t v) { KOREADER_STORE.setSyncClippings(v != 0); }},
             "koSyncClippings"),
    koChoice(StrId::STR_SYNC_ON_SLEEP, LABELS<StrId::STR_STATE_OFF, StrId::STR_STATE_ON>,
             {[] { return static_cast<uint8_t>(KOREADER_STORE.getSyncOnSleep()); },
              [](uint8_t v) { KOREADER_STORE.setSyncOnSleep(v != 0); }},
             "koSyncOnSleep"),
    // --- Status Bar Settings (web-only, uses StatusBarSettingsActivity) ---
    toggle(StrId::STR_CHAPTER_PAGE_COUNT, &S::statusBarChapterPageCount, "statusBarChapterPageCount",
           StrId::STR_CUSTOMISE_STATUS_BAR),
    toggle(StrId::STR_BOOK_PROGRESS_PERCENTAGE, &S::statusBarBookProgressPercentage, "statusBarBookProgressPercentage",
           StrId::STR_CUSTOMISE_STATUS_BAR),
    choice(StrId::STR_PROGRESS_BAR, &S::statusBarProgressBar, PROGRESS_BAR_IDS, "statusBarProgressBar",
           StrId::STR_CUSTOMISE_STATUS_BAR),
    choice(StrId::STR_PROGRESS_BAR_THICKNESS, &S::statusBarProgressBarThickness, PROGRESS_BAR_THICKNESS_IDS,
           "statusBarProgressBarThickness", StrId::STR_CUSTOMISE_STATUS_BAR),
    choice(StrId::STR_TITLE, &S::statusBarTitle, STATUS_BAR_TITLE_IDS, "statusBarTitle",
           StrId::STR_CUSTOMISE_STATUS_BAR),
    toggle(StrId::STR_BATTERY, &S::statusBarBattery, "statusBarBattery", StrId::STR_CUSTOMISE_STATUS_BAR),
    choice(StrId::STR_XTC_STATUS_BAR, &S::xtcStatusBarMode, XTC_STATUS_BAR_IDS, "xtcStatusBarMode",
           StrId::STR_CUSTOMISE_STATUS_BAR),
    // Clock entries (persistence + web settings; the device UI is
    // ClockSettingsActivity under System settings).
    choice(StrId::STR_CLOCK, &S::statusBarClock, STATUS_BAR_CLOCK_IDS, "statusBarClock",
           StrId::STR_CUSTOMISE_STATUS_BAR),
    // LEGACY: retired quarter-hour UTC offset (biased by 48). Persisted so
    // timezones::activeIndex() can migrate it into clockTimezone.
    value(StrId::STR_CLOCK, &S::clockUtcOffsetQ, {0, 104, 1}, "clockUtcOffsetQ", StrId::STR_CUSTOMISE_STATUS_BAR,
          WEB_HIDDEN),
    choice(StrId::STR_CLOCK_FORMAT, &S::clockFormat, LABELS<StrId::STR_CLOCK_FORMAT_24H, StrId::STR_CLOCK_FORMAT_12H>,
           "clockFormat", StrId::STR_CUSTOMISE_STATUS_BAR),
    // Index into the append-only table in src/util/Timezones.cpp; 255 = unset.
    // Web-hidden: a raw index is unusable there; the device has a picker.
    value(StrId::STR_TIMEZONE, &S::clockTimezone, {0, 255, 1}, "clockTimezone", StrId::STR_CUSTOMISE_STATUS_BAR,
          WEB_HIDDEN),
    choice(StrId::STR_CLOCK_DST, &S::clockDst,
           LABELS<StrId::STR_CLOCK_DST_AUTO, StrId::STR_STATE_ON, StrId::STR_STATE_OFF>, "clockDst",
           StrId::STR_CUSTOMISE_STATUS_BAR),
    toggle(StrId::STR_CLOCK_IN_HEADER, &S::clockShowInHeader, "clockShowHeader", StrId::STR_CUSTOMISE_STATUS_BAR),
    // Persistence flag for NTP debounce. Resetting from the web UI forces a re-sync
    // on next WiFi connect, which is useful when crossing time zones.
    toggle(StrId::STR_CLOCK_SYNCED, &S::clockHasBeenSynced, "clockHasBeenSynced", StrId::STR_CUSTOMISE_STATUS_BAR),
#if FREEINK_CAP_TOUCH
    homeButton(0),
    homeButton(1),
    homeButton(2),
#endif
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
    shortcutButton(0),
    shortcutButton(1),
    shortcutButton(2),
#endif
};

// Builder rows set their key at run time, so they are not checked.
constexpr bool rowsAreValid() {
  for (const SettingDef& d : SETTINGS_TABLE) {
    if (d.source == Source::Builder) continue;
    // Placeholder rows replaced in forEachSetting() have no field.
    if (d.source == Source::Field && !d.access.field && d.nameId != StrId::STR_FONT_SIZE &&
        d.nameId != StrId::STR_PARAGRAPH_INDENTATION) {
      return false;
    }
    for (const SettingDef* other = SETTINGS_TABLE; other != &d; ++other) {
      if (other->key && std::string_view(other->key) == d.key) return false;
    }
  }
  return true;
}
static_assert(rowsAreValid(), "a setting has no field, or its key is already in use");

bool isOnBoard(const SettingDef& d) {
  if ((d.flags & TOUCH_ONLY) && !BoardConfig::hasTouch()) return false;
  if ((d.flags & BUTTONS_ONLY) && BoardConfig::hasTouch()) return false;
  if ((d.flags & HOME_KEY_ONLY) && !BoardConfig::hasHomeKey()) return false;
  return !(d.flags & DOUBLE_CLICK_ONLY) || CrossPointSettings::hasPowerDoubleClick();
}

SettingInfo expand(const SettingDef& d) {
  if (d.source == Source::Builder) return d.access.build();

  SettingInfo s;
  s.nameId = d.nameId;
  s.type = d.type;
  s.staticEnumValues = {d.labels, d.labelCount};
  s.valueRange = d.range;
  s.key = d.key;
  s.category = d.category;
  s.obfuscated = d.flags & OBFUSCATED;
  s.inTextSettings = d.flags & TEXT_SETTINGS;
  s.webHidden = d.flags & WEB_HIDDEN;
  if (d.source == Source::KoChoice) {
    s.valueGetter = d.access.choice.get;
    s.valueSetter = [set = d.access.choice.set](uint8_t v) {
      set(v);
      KOREADER_STORE.saveToFile();
    };
  } else if (d.source == Source::KoText) {
    s.stringGetter = d.access.text.get;
    s.stringSetter = [set = d.access.text.set](const std::string& v) {
      set(v);
      KOREADER_STORE.saveToFile();
    };
  } else {
    s.valuePtr = d.access.field;
  }
  return s;
}

}  // namespace

void forEachBaseSetting(SettingVisitor visit, void* context) {
  for (const SettingDef& d : SETTINGS_TABLE) {
    if (!isOnBoard(d)) continue;
    SettingInfo info = expand(d);
    visit(context, info);
  }
}

size_t countBaseSettings() { return std::count_if(std::begin(SETTINGS_TABLE), std::end(SETTINGS_TABLE), isOnBoard); }
