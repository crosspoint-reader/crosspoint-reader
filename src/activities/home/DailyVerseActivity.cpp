#include "DailyVerseActivity.h"

#include <Arduino.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <esp_random.h>

#include <cstdio>
#include <ctime>
#include <string>
#include <type_traits>
#include <utility>

#include "components/UITheme.h"
#include "fontIds.h"

namespace {
constexpr char BIBLE_FILE_PATH[] = "/bible.txt";

constexpr const char* BUILTIN_VERSES[] = {
    "สดุดี 23:1 | พระยาห์เวห์ทรงเลี้ยงดูข้าพเจ้าดุจเลี้ยงแกะ ข้าพเจ้าจะไม่ขัดสน | The LORD is my shepherd; I shall not want.",
    "ฟีลิปปี 4:13 | ข้าพเจ้าผจญทุกสิ่งได้โดยพระองค์ผู้ทรงเสริมกำลังข้าพเจ้า | I can do all things through Christ who strengthens me.",
    "สุภาษิต 3:5-6 | จงวางใจในพระยาห์เวห์ด้วยสุดใจของเจ้า และอย่าพึ่งพาความรอบรู้ของตนเอง | Trust in the LORD with all your heart and lean not on your own understanding.",
    "อิสยาห์ 41:10 | อย่ากลัวเลย เพราะเราอยู่กับเจ้า อย่าขยาด เพราะเราเป็นพระเจ้าของเจ้า | Fear not, for I am with you; be not dismayed, for I am your God.",
    "เยเรมีย์ 29:11 | เพราะเรารู้แผนงานที่เรามีไว้สำหรับพวกเจ้า เป็นแผนงานเพื่อสวัสดิภาพไม่ใช่เพื่อทุกขภาพ | For I know the plans I have for you, plans for welfare and not for evil.",
    "มัทธิว 11:28 | บรรดาผู้ทำงานเหน็ดเหนื่อยและแบกภาระหนัก จงมาหาเรา และเราจะให้ท่านทั้งหลายหายเหนื่อยเป็นสุข | Come to me, all who labor and are heavy laden, and I will give you rest.",
    "โรม 8:28 | พระเจ้าทรงช่วยคนที่รักพระองค์ให้เกิดผลอันดีในทุกสิ่ง | For those who love God all things work together for good.",
    "โยชูวา 1:9 | จงเข้มแข็งและกล้าหาญเถิด อย่าครั่นคร้ามหรือตกใจเลย เพราะพระเจ้าของเจ้าสถิตอยู่กับเจ้าทุกแห่งที่เจ้าไป | Be strong and courageous. Do not be frightened, for the LORD your God is with you wherever you go.",
    "สดุดี 119:105 | พระวจนะของพระองค์เป็นโคมสำหรับเท้าของข้าพระองค์ และเป็นความสว่างแก่ทางของข้าพระองค์ | Your word is a lamp to my feet and a light to my path.",
    "1 โครินธ์ 13:4 | ความรักนั้นก็อดทนนานและกระทำคุณให้ ความรักไม่อิจฉา ไม่อวดตัว ไม่หยิ่งผยอง | Love is patient and kind; love does not envy or boast; it is not arrogant."
};

constexpr int BUILTIN_VERSE_COUNT = static_cast<int>(sizeof(BUILTIN_VERSES) / sizeof(BUILTIN_VERSES[0]));

template <typename T, typename = void>
struct HasFileSize : std::false_type {};
template <typename T>
struct HasFileSize<T, std::void_t<decltype(std::declval<T&>().fileSize())>> : std::true_type {};

template <typename T, typename = void>
struct HasSize : std::false_type {};
template <typename T>
struct HasSize<T, std::void_t<decltype(std::declval<T&>().size())>> : std::true_type {};

template <typename T>
uint32_t getHalFileSize(T& file) {
  if constexpr (HasFileSize<T>::value) {
    return static_cast<uint32_t>(file.fileSize());
  } else if constexpr (HasSize<T>::value) {
    return static_cast<uint32_t>(file.size());
  } else {
    if (!file.seek(0) || file.read() < 0) return 0;
    uint32_t lo = 0;
    uint32_t hi = 1;
    constexpr uint32_t MAX_SCAN = 32u * 1024u * 1024u;
    while (hi < MAX_SCAN) {
      if (!file.seek(hi) || file.read() < 0) break;
      lo = hi;
      hi <<= 1;
    }
    while (lo + 1 < hi) {
      const uint32_t mid = lo + (hi - lo) / 2;
      if (file.seek(mid) && file.read() >= 0) {
        lo = mid;
      } else {
        hi = mid;
      }
    }
    file.seek(0);
    return lo + 1;
  }
}

uint32_t hashUint32(uint32_t x) {
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

bool readLineTracked(HalFile& file, uint32_t& pos, std::string& outLine) {
  outLine.clear();
  bool gotAny = false;
  while (true) {
    const int c = file.read();
    if (c < 0) break;
    pos++;
    gotAny = true;
    if (c == '\n') break;
    if (c == '\r') continue;
    if (outLine.size() < 2560) {
      outLine.push_back(static_cast<char>(c));
    }
  }
  if (outLine.size() >= 3 && static_cast<uint8_t>(outLine[0]) == 0xEF &&
      static_cast<uint8_t>(outLine[1]) == 0xBB && static_cast<uint8_t>(outLine[2]) == 0xBF) {
    outLine.erase(0, 3);
  }
  return gotAny;
}

bool isVerseLine(const std::string& line) {
  for (char ch : line) {
    if (ch == ' ' || ch == '\t') continue;
    return ch != '#';
  }
  return false;
}

std::string trimStr(const std::string& s) {
  size_t start = 0;
  while (start < s.size() && (s[start] == ' ' || s[start] == '\t')) start++;
  size_t end = s.size();
  while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t')) end--;
  return s.substr(start, end - start);
}
}  // namespace

void DailyVerseActivity::initSource() {
  usingSdFile = false;
  sdFileSize = 0;
  currentOffset = 0;
  nextOffset = 0;

  HalFile file;
  if (Storage.openFileForRead("VRS", BIBLE_FILE_PATH, file)) {
    sdFileSize = getHalFileSize(file);
    file.close();
    if (sdFileSize > 0) {
      usingSdFile = true;
    }
  }
}

void DailyVerseActivity::parseLine(const std::string& line) {
  currentRef.clear();
  currentText1.clear();
  currentText2.clear();

  const size_t firstBar = line.find('|');
  if (firstBar == std::string::npos) {
    currentText1 = trimStr(line);
    return;
  }

  currentRef = trimStr(line.substr(0, firstBar));
  const size_t secondBar = line.find('|', firstBar + 1);
  if (secondBar == std::string::npos) {
    currentText1 = trimStr(line.substr(firstBar + 1));
  } else {
    currentText1 = trimStr(line.substr(firstBar + 1, secondBar - firstBar - 1));
    currentText2 = trimStr(line.substr(secondBar + 1));
  }
}

void DailyVerseActivity::loadBuiltinVerse(int index) {
  builtinIndex = ((index % BUILTIN_VERSE_COUNT) + BUILTIN_VERSE_COUNT) % BUILTIN_VERSE_COUNT;
  parseLine(BUILTIN_VERSES[builtinIndex]);
}

bool DailyVerseActivity::loadSdVerseAt(uint32_t offset, bool alignToNextLine) {
  if (!usingSdFile || sdFileSize == 0) return false;

  HalFile file;
  if (!Storage.openFileForRead("VRS", BIBLE_FILE_PATH, file)) {
    usingSdFile = false;
    loadBuiltinVerse(builtinIndex);
    return false;
  }

  if (offset >= sdFileSize) {
    offset = 0;
    alignToNextLine = false;
  }

  bool wrapped = false;
  std::string line;

  for (int pass = 0; pass < 2; ++pass) {
    uint32_t pos = offset;
    if (!file.seek(pos)) {
      file.close();
      return false;
    }

    if (alignToNextLine && pos > 0) {
      while (true) {
        const int c = file.read();
        if (c < 0) {
          pos = sdFileSize;
          break;
        }
        pos++;
        if (c == '\n') break;
      }
    }

    while (true) {
      const uint32_t lineStart = pos;
      if (!readLineTracked(file, pos, line)) break;
      if (isVerseLine(line)) {
        currentOffset = lineStart;
        nextOffset = (pos < sdFileSize) ? pos : 0;
        parseLine(line);
        file.close();
        return true;
      }
    }

    if (wrapped || offset == 0) break;
    wrapped = true;
    offset = 0;
    alignToNextLine = false;
  }

  file.close();
  return false;
}

void DailyVerseActivity::loadSdPrevVerse() {
  if (!usingSdFile || sdFileSize == 0) return;

  HalFile file;
  if (!Storage.openFileForRead("VRS", BIBLE_FILE_PATH, file)) {
    usingSdFile = false;
    loadBuiltinVerse(builtinIndex);
    return;
  }

  const uint32_t targetEnd = (currentOffset > 0) ? currentOffset : sdFileSize;
  constexpr uint32_t WINDOW_STEPS[] = {3072, 8192, 16384};

  uint32_t foundStart = 0;
  bool found = false;
  std::string line;

  for (uint32_t window : WINDOW_STEPS) {
    const uint32_t start = (targetEnd > window) ? (targetEnd - window) : 0;
    uint32_t pos = start;
    if (!file.seek(pos)) break;

    if (start > 0) {
      while (pos < targetEnd) {
        const int c = file.read();
        if (c < 0) break;
        pos++;
        if (c == '\n') break;
      }
    }

    while (pos < targetEnd) {
      const uint32_t lineStart = pos;
      if (!readLineTracked(file, pos, line)) break;
      if (lineStart < targetEnd && isVerseLine(line)) {
        foundStart = lineStart;
        found = true;
      }
    }

    if (found || start == 0) break;
  }

  file.close();

  if (found) {
    loadSdVerseAt(foundStart, false);
  } else {
    loadSdVerseAt(0, false);
  }
}

void DailyVerseActivity::loadSdRandomVerse() {
  if (!usingSdFile || sdFileSize == 0) return;
  const uint32_t rnd = esp_random() % sdFileSize;
  if (!loadSdVerseAt(rnd, rnd > 0)) {
    usingSdFile = false;
    loadBuiltinVerse(builtinIndex);
  }
}

void DailyVerseActivity::selectInitialVerse() {
  time_t now = time(nullptr);
  struct tm timeinfo{};
  localtime_r(&now, &timeinfo);
  const bool hasValidDate = (timeinfo.tm_year + 1900 >= 2024);

  if (usingSdFile && sdFileSize > 0) {
    uint32_t offset = 0;
    if (hasValidDate) {
      const uint32_t daySeed =
          static_cast<uint32_t>(timeinfo.tm_year + 1900) * 512u + static_cast<uint32_t>(timeinfo.tm_yday);
      offset = hashUint32(daySeed) % sdFileSize;
    } else {
      offset = esp_random() % sdFileSize;
    }
    if (loadSdVerseAt(offset, offset > 0)) {
      return;
    }
    usingSdFile = false;
  }

  if (hasValidDate) {
    loadBuiltinVerse(timeinfo.tm_yday % BUILTIN_VERSE_COUNT);
  } else {
    loadBuiltinVerse(static_cast<int>(esp_random() % static_cast<uint32_t>(BUILTIN_VERSE_COUNT)));
  }
}

void DailyVerseActivity::onEnter() {
  Activity::onEnter();
  initSource();
  selectInitialVerse();
  requestUpdate();
}

void DailyVerseActivity::loop() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    onGoHome(HomeMenuItem::DAILY_VERSE);
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Left) ||
      mappedInput.wasReleased(MappedInputManager::Button::Up)) {
    if (usingSdFile) {
      loadSdPrevVerse();
    } else {
      loadBuiltinVerse(builtinIndex - 1);
    }
    requestUpdate();
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Right) ||
      mappedInput.wasReleased(MappedInputManager::Button::Down)) {
    if (usingSdFile) {
      loadSdVerseAt(nextOffset, false);
    } else {
      loadBuiltinVerse(builtinIndex + 1);
    }
    requestUpdate();
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    if (usingSdFile) {
      loadSdRandomVerse();
    } else {
      int nextIdx = static_cast<int>(esp_random() % static_cast<uint32_t>(BUILTIN_VERSE_COUNT));
      if (nextIdx == builtinIndex) {
        nextIdx = (builtinIndex + 1) % BUILTIN_VERSE_COUNT;
      }
      loadBuiltinVerse(nextIdx);
    }
    requestUpdate();
  }
}

void DailyVerseActivity::render(RenderLock&&) {
  renderer.clearScreen();

  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();
  const Rect content = UITheme::getInstance().getContentArea(renderer);
  const int x = content.x + metrics.contentSidePadding;
  const int contentWidth = content.width - 2 * metrics.contentSidePadding;

  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, tr(STR_DAILY_VERSE), nullptr,
                 false);

  int y = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing * 2;
  const int maxY = pageHeight - metrics.buttonHintsHeight - metrics.verticalSpacing;

  const bool isLongVerse = (currentText1.size() + currentText2.size()) > 550;
  const int primaryFont = isLongVerse ? UI_10_FONT_ID : UI_12_FONT_ID;
  const int smallLineHeight = renderer.getLineHeight(UI_10_FONT_ID);
  const int bodyLineHeight = renderer.getLineHeight(primaryFont);

  std::string refLine;
  if (usingSdFile) {
    refLine = currentRef.empty() ? "Bible" : currentRef;
  } else {
    char headerBuf[32];
    snprintf(headerBuf, sizeof(headerBuf), "%d / %d", builtinIndex + 1, BUILTIN_VERSE_COUNT);
    refLine = headerBuf;
    if (!currentRef.empty()) {
      refLine += "  |  ";
      refLine += currentRef;
    }
  }

  auto refLines = renderer.wrappedText(UI_10_FONT_ID, refLine.c_str(), contentWidth, 2);
  for (const auto& line : refLines) {
    if (y + smallLineHeight > maxY) break;
    renderer.drawText(UI_10_FONT_ID, x, y, line.c_str());
    y += smallLineHeight;
  }

  y += metrics.verticalSpacing * 2;

  if (!currentText1.empty()) {
    auto lines1 = renderer.wrappedText(primaryFont, currentText1.c_str(), contentWidth, 16);
    for (const auto& line : lines1) {
      if (y + bodyLineHeight > maxY) break;
      renderer.drawText(primaryFont, x, y, line.c_str());
      y += bodyLineHeight;
    }
  }

  if (!currentText2.empty()) {
    y += metrics.verticalSpacing * 2;
    auto lines2 = renderer.wrappedText(UI_10_FONT_ID, currentText2.c_str(), contentWidth, 12);
    for (const auto& line : lines2) {
      if (y + smallLineHeight > maxY) break;
      renderer.drawText(UI_10_FONT_ID, x, y, line.c_str());
      y += smallLineHeight;
    }
  }

  const auto labels =
      mappedInput.mapLabels(tr(STR_BACK), tr(STR_VERSE_RANDOM), tr(STR_DIR_LEFT), tr(STR_DIR_RIGHT));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);

  renderer.displayBuffer();
}
