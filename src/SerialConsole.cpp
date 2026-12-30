#include "SerialConsole.h"

#include <AsciiText.h>
#include <Epub.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalFrontlight.h>
#include <HalGPIO.h>
#include <HalMemory.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <Logging.h>

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include "CrossPointState.h"
#include "MappedInputManager.h"
#include "SilentRestart.h"
#include "activities/Activity.h"
#include "activities/ActivityManager.h"
#include "activities/RenderLock.h"
#include "util/Gray16Tuning.h"
#include "util/SerialCommand.h"
#include "util/SerialLineBuffer.h"

#ifdef CROSSPOINT_SERIAL_TEST_HOOKS
#include <WiFi.h>

#include <memory>

#include "network/CrossPointWebServer.h"
#include "util/TaskWatchdog.h"
#endif

namespace {

#ifdef CROSSPOINT_SERIAL_TEST_HOOKS
constexpr const char* BAD_ARGUMENT = "bad argument";

void replyOk(const std::string_view name, const char* detail = "") {
  logSerial.printf("CMD_OK %.*s%s%s\n", static_cast<int>(name.size()), name.data(), *detail ? " " : "", detail);
}

// A reason that starts with "busy" may pass; the host can retry for a few seconds.
void replyErr(const std::string_view name, const char* reason) {
  logSerial.printf("CMD_ERR %.*s %s\n", static_cast<int>(name.size()), name.data(), reason);
}
#endif  // CROSSPOINT_SERIAL_TEST_HOOKS

void sendScreenshot() {
  // Like the button screenshot: keep the render task from drawing into the
  // frame while it streams, so a capture never mixes two frames.
  RenderLock lock;
  const uint32_t bufferSize = display.getBufferSize();
  const uint8_t* frame = display.getFrameBuffer();
  logSerial.printf("SCREENSHOT_START:%d\n", bufferSize);
  // write() can take only part of the frame when the USB TX buffer is full, so
  // keep sending the rest; give up only after a second without progress.
  constexpr unsigned long STALL_LIMIT_MS = 1000;
  uint32_t sent = 0;
  unsigned long lastProgress = millis();
  while (sent < bufferSize) {
    // While USB looks unplugged, write() drops most of the data but reports it all sent.
    const size_t n = logSerial ? logSerial.write(frame + sent, bufferSize - sent) : 0;
    if (n > 0) {
      sent += n;
      lastProgress = millis();
    } else if (millis() - lastProgress >= STALL_LIMIT_MS) {
      break;
    } else {
      delay(1);
    }
  }
  logSerial.print(sent == bufferSize ? "SCREENSHOT_END\n" : "\nSCREENSHOT_ERROR:transfer stalled\n");
}

#ifdef CROSSPOINT_SERIAL_TEST_HOOKS
// Debug hook: CMD:WIFI:<ssid>:<password> over serial joins WiFi and starts
// the web server directly, bypassing on-device button navigation. Useful for
// exercising the web server (e.g. reproducing network-related bugs) without
// physical access to the device.
bool debugWifiConnecting = false;
unsigned long debugWifiStartedAt = 0;
// A join that has not finished by then is a bad network or credentials; the
// hook gives up so the device can return to its normal sleep behavior.
constexpr unsigned long kWifiDebugConnectTimeoutMs = 30000;
std::unique_ptr<CrossPointWebServer> debugWebServer;

// Polls the WiFi join, starts the web server once joined, then pumps
// handleClient() every loop pass.
void serviceDebugWifi(GfxRenderer& renderer) {
  if (debugWifiConnecting) {
    if (WiFi.status() == WL_CONNECTED) {
      debugWifiConnecting = false;
      LOG_INF("DEBUGHOOK", "WiFi connected, IP=%s", WiFi.localIP().toString().c_str());
      debugWebServer.reset(new CrossPointWebServer());
      debugWebServer->begin(renderer);
      LOG_INF("DEBUGHOOK", "Web server running: %d", debugWebServer->isRunning());
    } else if (millis() - debugWifiStartedAt > kWifiDebugConnectTimeoutMs) {
      // Invalid credentials must not hold the device awake indefinitely.
      debugWifiConnecting = false;
      WiFi.mode(WIFI_OFF);
      LOG_ERR("DEBUGHOOK", "WiFi connect timed out after %lu ms", kWifiDebugConnectTimeoutMs);
    } else {
      static unsigned long lastWifiLog = 0;
      if (millis() - lastWifiLog > 2000) {
        lastWifiLog = millis();
        LOG_DBG("DEBUGHOOK", "WiFi status: %d", WiFi.status());
      }
    }
  }
  if (debugWebServer && debugWebServer->isRunning()) {
    // Mirror CrossPointWebServerActivity::loop()'s watchdog-safe burst
    // handling so this debug hook doesn't trip the watchdog on its own.
    resetTaskWatchdogIfSubscribed();
    for (int i = 0; i < 500 && debugWebServer->isRunning(); i++) {
      debugWebServer->handleClient();
      if ((i & 0x1F) == 0x1F) resetTaskWatchdogIfSubscribed();
      if ((i & 0x3F) == 0x3F) yield();
    }
  }
}

struct Context {
  GfxRenderer& renderer;
  MappedInputManager& mappedInput;
};

// `end` must be a terminator or point into a terminated buffer: strtol stops at
// the first non-digit, so a token ending at whitespace or '\0' is read bounded.
bool parseSerialNumber(const char* start, const char* end, long& value) {
  char* next;
  errno = 0;
  value = strtol(start, &next, 10);
  return next != start && next == end && errno != ERANGE && value >= 0;
}

// Takes the next whitespace-separated token out of [cursor, end), leaving cursor
// just after it. The view is empty once only whitespace is left.
std::string_view nextSerialToken(const char*& cursor, const char* end) {
  while (cursor < end && isspace(static_cast<unsigned char>(*cursor))) ++cursor;
  const char* start = cursor;
  while (cursor < end && !isspace(static_cast<unsigned char>(*cursor))) ++cursor;
  return {start, static_cast<size_t>(cursor - start)};
}

// Parses a whole token as a 0..1 fraction, in decimal or scientific notation.
// NaN and infinity parse but fail the range test, so they are rejected too.
bool parseSerialFraction(const std::string_view token, float& value) {
  return tryParseNumber(token, value) && value >= 0.0f && value <= 1.0f;
}

// The input hooks KEY, LIGHT, TAP and WIFI have their own replies or log lines.

// CMD:KEY CONFIRM|BACK|HOME|NEXT|PREV: one click, as from a page turner.
void pressKey(const SerialCommand& cmd, const Context& context) {
  String key(cmd.arg.data(), cmd.arg.size());
  key.toUpperCase();
  const RemoteButton button = key == "CONFIRM" ? RemoteButton::Confirm
                              : key == "BACK"  ? RemoteButton::Back
                              : key == "HOME"  ? RemoteButton::Home
                              : key == "NEXT"  ? RemoteButton::Next
                              : key == "PREV"  ? RemoteButton::Previous
                                               : RemoteButton::None;
  logSerial.print(context.mappedInput.injectRemoteClick(button) ? "KEY_OK\n" : "KEY_ERR\n");
}

// CMD:LIGHT percent: frontlight brightness, 0 = off. Not saved.
void setLight(const SerialCommand& cmd, const Context&) {
  const String arg(cmd.arg.data(), cmd.arg.size());
  long percent;
  if (Frontlight.present() && parseSerialNumber(arg.c_str(), arg.c_str() + arg.length(), percent) && percent <= 100) {
    if (percent > 0) Frontlight.setBrightness(static_cast<uint8_t>(percent));
    Frontlight.setOn(percent > 0);
    logSerial.print("LIGHT_OK\n");
  } else {
    logSerial.print("LIGHT_ERR\n");
  }
}

// CMD:TAP fx fy [ms]: touch at a fraction (0..1) of the screen as it is shown, from the
// top left, held ms milliseconds (default: lifted on the next loop pass).
void tapScreen(const SerialCommand& cmd, const Context& context) {
  const String arg(cmd.arg.data(), cmd.arg.size());
  float fx = -1.0f;
  float fy = -1.0f;
  long holdMs = 0;
  const char* cursor = arg.c_str();
  const char* const end = cursor + arg.length();
  const std::string_view xToken = nextSerialToken(cursor, end);
  const std::string_view yToken = nextSerialToken(cursor, end);
  const std::string_view holdToken = nextSerialToken(cursor, end);
  const std::string_view extraToken = nextSerialToken(cursor, end);
  if (extraToken.empty() && parseSerialFraction(xToken, fx) && parseSerialFraction(yToken, fy) &&
      (holdToken.empty() || parseSerialNumber(holdToken.data(), holdToken.data() + holdToken.size(), holdMs))) {
    // Inverse of GfxRenderer::tapToLogical's orientation mapping.
    float nx = fx;
    float ny = fy;
    switch (context.renderer.getOrientation()) {
      case GfxRenderer::Portrait:
        nx = fy;
        ny = 1.0f - fx;
        break;
      case GfxRenderer::PortraitInverted:
        nx = 1.0f - fy;
        ny = fx;
        break;
      case GfxRenderer::LandscapeClockwise:
        nx = 1.0f - fx;
        ny = 1.0f - fy;
        break;
      default:
        break;
    }
    logSerial.print(gpio.injectTap(nx, ny, holdMs) ? "TAP_OK\n" : "TAP_ERR\n");
  } else {
    logSerial.print("TAP_ERR\n");
  }
}

void joinWifi(const SerialCommand& cmd, const Context&) {
  const size_t sep = cmd.arg.find(':');
  if (sep == std::string_view::npos) {
    LOG_ERR("DEBUGHOOK", "Usage: CMD:WIFI:<ssid>:<password>");
    return;
  }
  const String ssid(cmd.arg.data(), sep);
  const String password(cmd.arg.data() + sep + 1, cmd.arg.size() - sep - 1);
  LOG_INF("DEBUGHOOK", "Connecting to WiFi SSID '%s'", ssid.c_str());
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(), password.c_str());
  debugWifiConnecting = true;
  debugWifiStartedAt = millis();
}

bool homePending = false;
unsigned long homeRequestedAt = 0;
constexpr unsigned long HOME_REPLY_TIMEOUT_MS = 10000;

void finishHome() {
  if (!homePending) return;
  if (activityManager.isForegroundHomeShown()) {
    homePending = false;
    replyOk("HOME");
  } else if (millis() - homeRequestedAt >= HOME_REPLY_TIMEOUT_MS) {
    homePending = false;
    replyErr("HOME", "Home did not appear");
  }
}

void goHome(const SerialCommand&, const Context&) {
  // finishHome() answers once Home has painted, so a script's next step never
  // races the reader closing. A custom home launcher is skipped: it is not Home.
  activityManager.goHome(HomeMenuItem::NONE, /*cleanInitialRefresh=*/false, /*forceDefaultHome=*/true);
  homeRequestedAt = millis();
  homePending = true;
}

void sendPing(const SerialCommand& cmd, const Context&) {
  char detail[32];
  snprintf(detail, sizeof(detail), "uptime=%lu", millis());
  replyOk(cmd.name, detail);
}

void sendState(const SerialCommand& cmd, const Context&) {
  const auto heap = HalMemory::getInternalHeap();
  char detail[384];
  // The book path goes last: it may contain spaces.
  snprintf(detail, sizeof(detail), "activity=%s reading=%d uptime=%lu heap=%u maxblock=%u minheap=%u book=%s",
           activityManager.foregroundName(), activityManager.isReaderActivity() ? 1 : 0, millis(),
           static_cast<unsigned>(heap.freeBytes), static_cast<unsigned>(heap.largestBlockBytes),
           static_cast<unsigned>(heap.minFreeBytes), APP_STATE.openEpubPath.c_str());
  replyOk(cmd.name, detail);
}

void click(const SerialCommand& cmd, const Context&) {
  RemoteButton button = RemoteButton::None;
  if (!serial_command::parseClick(cmd.arg, button)) return replyErr(cmd.name, BAD_ARGUMENT);
  return activityManager.consoleClick(button) ? replyOk(cmd.name) : replyErr(cmd.name, "busy");
}

void turnPage(const SerialCommand& cmd, const Context&) {
  bool forward = true;
  bool chapter = false;
  if (!serial_command::parseTurn(cmd.arg, forward, chapter)) return replyErr(cmd.name, BAD_ARGUMENT);
  if (!activityManager.isForegroundReader()) return replyErr(cmd.name, "no book in front");
  return activityManager.remoteTurn(forward, chapter) ? replyOk(cmd.name) : replyErr(cmd.name, "busy or no such page");
}

void openMenu(const SerialCommand& cmd, const Context&) {
  return activityManager.remoteShortcut(true) ? replyOk(cmd.name) : replyErr(cmd.name, "busy or no EPUB in front");
}

void openBook(const SerialCommand& cmd, const Context&) {
  std::string_view target;
  bool cold = false;
  if (!serial_command::parseOpen(cmd.arg, target, cold)) return replyErr(cmd.name, BAD_ARGUMENT);
  const std::string path(target);
  if (!Storage.exists(path.c_str())) return replyErr(cmd.name, "no such file");
  if (cold) {
    if (!FsHelpers::hasEpubExtension(path)) return replyErr(cmd.name, "COLD supports EPUB only");
    // The reader keeps its chapter file open; drop the layouts only once it has closed.
    if (activityManager.isReaderActivity()) return replyErr(cmd.name, "close the book first (HOME)");
    const std::string sections = Epub(path, "/.crosspoint").getCachePath() + "/sections";
    if (Storage.exists(sections.c_str()) && !Storage.removeDir(sections.c_str())) {
      return replyErr(cmd.name, "could not remove the laid-out chapters");
    }
  }
  if (!activityManager.goToReader(path)) return replyErr(cmd.name, "the reader could not open it");
  replyOk(cmd.name);
}

void restart(const SerialCommand& cmd, const Context&) {
  SerialRestartTarget target = SerialRestartTarget::Boot;
  if (!serial_command::parseRestart(cmd.arg, target)) return replyErr(cmd.name, BAD_ARGUMENT);
  if (target == SerialRestartTarget::Reader && APP_STATE.openEpubPath.empty()) {
    return replyErr(cmd.name, "no open book");
  }
  // Let a frame in progress finish: the silent restarts draw a popup, and a
  // reboot could interrupt the frame's SD writes.
  RenderLock lock;
  replyOk(cmd.name);
  delay(50);  // time for the reply to go out; flush() could drop it instead
  switch (target) {
    case SerialRestartTarget::Boot:
      ESP.restart();
      break;
    case SerialRestartTarget::Home:
      silentRestart();
      break;
    case SerialRestartTarget::Reader:
      silentRestartToReader();
      break;
  }
}

// A new command needs a row here, a handler and a line in SerialCommand.h.
struct Command {
  std::string_view name;
  bool takesArgument;  // false: any argument is refused before the handler runs
  void (*run)(const SerialCommand& cmd, const Context& context);
};
constexpr Command COMMANDS[] = {
    {"PING", false, sendPing},
    {"STATE", false, sendState},
    {"SCREENSHOT", false, [](const SerialCommand&, const Context&) { sendScreenshot(); }},
    {"CLICK", true, click},
    {"TURN", true, turnPage},
    {"MENU", false, openMenu},
    {"HOME", false, goHome},
    {"OPEN", true, openBook},
    {"RESTART", true, restart},
    {"KEY", true, pressKey},
    {"TAP", true, tapScreen},
    {"LIGHT", true, setLight},
    {"WIFI", true, joinWifi},
};

void runCommand(const SerialCommand& cmd, const Context& context) {
  for (const Command& command : COMMANDS) {
    if (command.name != cmd.name) continue;
    if (!command.takesArgument && !cmd.arg.empty()) return replyErr(cmd.name, BAD_ARGUMENT);
    return command.run(cmd, context);
  }
  replyErr(cmd.name, "unknown command");
}
#endif  // CROSSPOINT_SERIAL_TEST_HOOKS

// Reads and runs at most one command; true as pollSerialConsole() describes.
bool readCommand([[maybe_unused]] GfxRenderer& renderer, [[maybe_unused]] MappedInputManager& mappedInput) {
  // Act only on a full line, so a slow or partial write never stalls the main
  // loop or runs a cut-off command.
#if defined(CROSSPOINT_SERIAL_TEST_HOOKS) || CROSSPOINT_GRAY16_TUNING
  static SerialLineBuffer<256> input;  // room for OPEN with a long path, or a hook line
#else
  static SerialLineBuffer<32> input;  // CMD:SCREENSHOT is all a release build takes
#endif
  while (logSerial.available() > 0) {
    const int byte = logSerial.read();
    if (byte < 0 || !input.feed(static_cast<char>(byte))) continue;
    const std::string_view text = input.line();
    if (text.substr(0, 4) != "CMD:") continue;
    // At the idle clock the USB link can briefly look unplugged and lose output.
    powerManager.setPowerSaving(false);
#if CROSSPOINT_GRAY16_TUNING
    // Has its own build flag, so it also works without the test hooks.
    const std::string_view tuning = serial_command::trim(text.substr(4));
    if (!input.overflowed() && handleGray16Command(String(tuning.data(), tuning.size()))) return true;
#endif
#ifdef CROSSPOINT_SERIAL_TEST_HOOKS
    const SerialCommand cmd = serial_command::split(text.substr(4));
    if (input.overflowed()) {
      replyErr(cmd.name, "line too long");
      continue;
    }
    runCommand(cmd, {renderer, mappedInput});
    // One command per main-loop pass, so an injected click reaches its frame.
    return true;
#else
    if (!input.overflowed() && serial_command::trim(text.substr(4)) == "SCREENSHOT") sendScreenshot();
    return false;
#endif
  }
  return false;
}

}  // namespace

bool pollSerialConsole(GfxRenderer& renderer, MappedInputManager& mappedInput) {
#ifdef CROSSPOINT_SERIAL_TEST_HOOKS
  finishHome();
#endif
  const bool acted = readCommand(renderer, mappedInput);
#ifdef CROSSPOINT_SERIAL_TEST_HOOKS
  serviceDebugWifi(renderer);
#endif
  return acted;
}

bool serialConsoleKeepsAwake() {
#ifdef CROSSPOINT_SERIAL_TEST_HOOKS
  return debugWifiConnecting || (debugWebServer && debugWebServer->isRunning());
#else
  return false;
#endif
}
