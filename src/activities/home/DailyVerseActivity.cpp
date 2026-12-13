#include "DailyVerseActivity.h"

#include <Arduino.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <esp_random.h>

#include <cstdio>
#include <ctime>
#include <string>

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

bool readLineFromFile(HalFile& file, std::string& outLine) {
  outLine.clear();
  bool gotAny = false;
  while (true) {
    const int c = file.read();
    if (c < 0) break;
    gotAny = true;
    if (c == '\n') break;
    if (c == '\r') continue;
    if (outLine.size() < 768) {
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

void DailyVerseActivity::scanSdFile() {
  usingSdFile = false;
  verseCount = 0;

  HalFile file;
  if (!Storage.openFileForRead("VRS", BIBLE_FILE_PATH, file)) {
    verseCount = BUILTIN_VERSE_COUNT;
    return;
  }

  std::string line;
  while (readLineFromFile(file, line)) {
    if (isVerseLine(line)) {
      verseCount++;
    }
  }
  file.close();

  if (verseCount > 0) {
    usingSdFile = true;
  } else {
    verseCount = BUILTIN_VERSE_COUNT;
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

void DailyVerseActivity::loadVerse(int index) {
  if (verseCount <= 0) return;
  currentIndex = ((index % verseCount) + verseCount) % verseCount;

  if (!usingSdFile) {
    parseLine(BUILTIN_VERSES[currentIndex]);
    return;
  }

  HalFile file;
  if (!Storage.openFileForRead("VRS", BIBLE_FILE_PATH, file)) {
    usingSdFile = false;
    verseCount = BUILTIN_VERSE_COUNT;
    currentIndex = currentIndex % verseCount;
    parseLine(BUILTIN_VERSES[currentIndex]);
    return;
  }

  std::string line;
  int seen = 0;
  while (readLineFromFile(file, line)) {
    if (!isVerseLine(line)) continue;
    if (seen == currentIndex) {
      parseLine(line);
      break;
    }
    seen++;
  }
  file.close();
}

void DailyVerseActivity::selectInitialVerse() {
  if (verseCount <= 0) return;
  time_t now = time(nullptr);
  struct tm timeinfo{};
  localtime_r(&now, &timeinfo);

  if (timeinfo.tm_year + 1900 >= 2024) {
    loadVerse(timeinfo.tm_yday % verseCount);
  } else {
    loadVerse(static_cast<int>(esp_random() % static_cast<uint32_t>(verseCount)));
  }
}

void DailyVerseActivity::onEnter() {
  Activity::onEnter();
  scanSdFile();
  selectInitialVerse();
  requestUpdate();
}

void DailyVerseActivity::loop() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    onGoHome(HomeMenuItem::DAILY_VERSE);
    return;
  }

  if (verseCount <= 1) return;

  if (mappedInput.wasReleased(MappedInputManager::Button::Left) ||
      mappedInput.wasReleased(MappedInputManager::Button::Up)) {
    loadVerse(currentIndex - 1);
    requestUpdate();
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Right) ||
      mappedInput.wasReleased(MappedInputManager::Button::Down)) {
    loadVerse(currentIndex + 1);
    requestUpdate();
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    int nextIdx = static_cast<int>(esp_random() % static_cast<uint32_t>(verseCount));
    if (nextIdx == currentIndex) {
      nextIdx = (currentIndex + 1) % verseCount;
    }
    loadVerse(nextIdx);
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

  const int smallLineHeight = renderer.getLineHeight(UI_10_FONT_ID);
  const int bodyLineHeight = renderer.getLineHeight(UI_12_FONT_ID);

  char headerBuf[32];
  snprintf(headerBuf, sizeof(headerBuf), "%d / %d", currentIndex + 1, verseCount);
  std::string refLine = headerBuf;
  if (!currentRef.empty()) {
    refLine += "  |  ";
    refLine += currentRef;
  }

  auto refLines = renderer.wrappedText(UI_10_FONT_ID, refLine.c_str(), contentWidth, 2);
  for (const auto& line : refLines) {
    if (y + smallLineHeight > maxY) break;
    renderer.drawText(UI_10_FONT_ID, x, y, line.c_str());
    y += smallLineHeight;
  }

  y += metrics.verticalSpacing * 2;

  if (!currentText1.empty()) {
    auto lines1 = renderer.wrappedText(UI_12_FONT_ID, currentText1.c_str(), contentWidth, 14);
    for (const auto& line : lines1) {
      if (y + bodyLineHeight > maxY) break;
      renderer.drawText(UI_12_FONT_ID, x, y, line.c_str());
      y += bodyLineHeight;
    }
  }

  if (!currentText2.empty()) {
    y += metrics.verticalSpacing * 2;
    auto lines2 = renderer.wrappedText(UI_10_FONT_ID, currentText2.c_str(), contentWidth, 10);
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
