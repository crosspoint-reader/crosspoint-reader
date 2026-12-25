#include "SerialConsole.h"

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

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <string>

#include "CrossPointState.h"
#include "MappedInputManager.h"
#include "SilentRestart.h"
#include "activities/Activity.h"
#include "activities/ActivityManager.h"
#include "activities/RenderLock.h"
#include "util/SerialCommand.h"
#include "util/SerialLineBuffer.h"

#ifdef CROSSPOINT_SERIAL_TEST_HOOKS
#include <WiFi.h>

#include <memory>

#include "network/CrossPointWebServer.h"
#include "util/ButtonPressQueue.h"
#include "util/IdleGate.h"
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
  logSerial.printf("SCREENSHOT_START:%u:%u:%u\n", static_cast<unsigned>(bufferSize),
                   static_cast<unsigned>(display.getDisplayWidth()), static_cast<unsigned>(display.getDisplayHeight()));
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

bool parseSerialNumber(const char* start, const char* end, long& value) {
  char* next;
  errno = 0;
  value = strtol(start, &next, 10);
  return next != start && next == end && errno != ERANGE && value >= 0;
}

// BTN's presses, played out at the input sampler's pace.
ButtonPressQueue presses;
IdleGate idleGate;
constexpr uint32_t IDLE_DEFAULT_TIMEOUT_MS = 10000;
constexpr uint32_t IDLE_MAX_TIMEOUT_MS = 600000;

// Called for every input sample (HalGPIO::setSyntheticButtons).
uint8_t heldButtons() {
  if (presses.idle()) return 0;
  uint8_t committed = 0;
  for (uint8_t i = HalGPIO::BTN_BACK; i <= HalGPIO::BTN_POWER; ++i) {
    if (gpio.isPressed(i)) committed |= static_cast<uint8_t>(1u << i);
  }
  return presses.step(millis(), committed);
}

// For a command whose effect comes through the input path: IDLE then waits until it is handled.
void followInput() { idleGate.noteEffect(presses.takenPresses()); }

void pressButton(const SerialCommand& cmd, const Context&) {
  static constexpr struct {
    std::string_view name;
    uint8_t index;
  } KEYS[] = {{"BACK", HalGPIO::BTN_BACK},   {"CONFIRM", HalGPIO::BTN_CONFIRM}, {"LEFT", HalGPIO::BTN_LEFT},
              {"RIGHT", HalGPIO::BTN_RIGHT}, {"UP", HalGPIO::BTN_UP},           {"DOWN", HalGPIO::BTN_DOWN},
              {"POWER", HalGPIO::BTN_POWER}};
  std::string_view name;
  uint8_t times = 0;
  uint16_t holdMs = 0;
  if (!serial_command::parsePress(cmd.arg, name, times, holdMs)) return replyErr(cmd.name, BAD_ARGUMENT);
  const auto* key = std::find_if(std::begin(KEYS), std::end(KEYS), [&](const auto& k) { return k.name == name; });
  if (key == std::end(KEYS)) return replyErr(cmd.name, BAD_ARGUMENT);
  if (!gpio.setSyntheticButtons(heldButtons)) return replyErr(cmd.name, "not supported on this board");
  if (presses.freeSlots() < times) return replyErr(cmd.name, "busy");
  for (uint8_t i = 0; i < times; ++i) presses.push(key->index, holdMs);
  followInput();
  replyOk(cmd.name);
}

void waitIdle(const SerialCommand& cmd, const Context&) {
  uint32_t timeout = IDLE_DEFAULT_TIMEOUT_MS;
  if (!cmd.arg.empty() && !serial_command::parseMilliseconds(cmd.arg, IDLE_MAX_TIMEOUT_MS, timeout)) {
    return replyErr(cmd.name, BAD_ARGUMENT);
  }
  // One wait at a time, so that each IDLE gets its own answer.
  if (!idleGate.begin(millis(), timeout)) replyErr(cmd.name, "busy");
}

// Answers a waiting IDLE. The screen has handled the input of the pass before by now.
void finishIdle(const MappedInputManager& mappedInput) {
  if (!idleGate.active()) return;
  IdleGate::Sample sample;
  sample.nowMs = millis();
  sample.busy = activityManager.hasPendingTransition() ? "transition"
                : activityManager.isRenderBusy()       ? "render"
                                                       : nullptr;
  sample.effectHandled = presses.idle() && !mappedInput.hasRemoteClick() && !gpio.injectedTapPending();
  sample.renderPasses = activityManager.renderPassCount();
  sample.droppedPresses = presses.droppedPresses();
  sample.takenPresses = presses.takenPresses();
  char detail[32];
  switch (idleGate.step(sample)) {
    case IdleGate::Verdict::Waiting:
      break;
    case IdleGate::Verdict::Idle:
      snprintf(detail, sizeof(detail), "%lu", static_cast<unsigned long>(idleGate.elapsedMs(sample.nowMs)));
      replyOk("IDLE", detail);
      break;
    case IdleGate::Verdict::TimedOut:
      snprintf(detail, sizeof(detail), "timeout %s", idleGate.reason());
      replyErr("IDLE", detail);
      break;
    case IdleGate::Verdict::PressDropped:
      replyErr("IDLE", "press dropped");
      break;
  }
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
  const bool clicked = context.mappedInput.injectRemoteClick(button);
  if (clicked) followInput();
  logSerial.print(clicked ? "KEY_OK\n" : "KEY_ERR\n");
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
  int afterX = 0, afterY = 0;
  const char* args = arg.c_str();
  const char* end = args + arg.length();
  if (sscanf(args, "%f%n %f%n", &fx, &afterX, &fy, &afterY) == 2 && isspace(static_cast<unsigned char>(args[afterX])) &&
      fx >= 0 && fx <= 1 && fy >= 0 && fy <= 1 &&
      (args + afterY == end ||
       (isspace(static_cast<unsigned char>(args[afterY])) && parseSerialNumber(args + afterY, end, holdMs)))) {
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
    const bool tapped = gpio.injectTap(nx, ny, holdMs);
    if (tapped) followInput();
    logSerial.print(tapped ? "TAP_OK\n" : "TAP_ERR\n");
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

const char* orientationName(const GfxRenderer::Orientation orientation) {
  switch (orientation) {
    case GfxRenderer::Portrait:
      return "portrait";
    case GfxRenderer::LandscapeClockwise:
      return "landscape_cw";
    case GfxRenderer::PortraitInverted:
      return "portrait_inverted";
    case GfxRenderer::LandscapeCounterClockwise:
      return "landscape_ccw";
  }
  return "";
}

void sendState(const SerialCommand& cmd, const Context& context) {
  ScreenshotInfo info;
  GfxRenderer::Orientation orientation;
  {
    RenderLock lock;  // the render task writes these too
    info = activityManager.getScreenshotInfo();
    orientation = context.renderer.getOrientation();
  }
  char position[56] = "";
  int used = 0;
  if (info.spineIndex >= 0) used = snprintf(position, sizeof(position), " spine=%d", info.spineIndex + 1);
  if (info.readerType != ScreenshotInfo::ReaderType::None) {
    snprintf(position + used, sizeof(position) - used, " page=%d pages=%d", info.currentPage, info.totalPages);
  }
  const auto heap = HalMemory::getInternalHeap();
  char detail[512];
  // The book path goes last: it may contain spaces.
  snprintf(detail, sizeof(detail),
           "activity=%s stack=%s reading=%d%s orientation=%s uptime=%lu heap=%u maxblock=%u minheap=%u book=%s",
           activityManager.foregroundName(), activityManager.stackedNames().c_str(),
           activityManager.isReaderActivity() ? 1 : 0, position, orientationName(orientation), millis(),
           static_cast<unsigned>(heap.freeBytes), static_cast<unsigned>(heap.largestBlockBytes),
           static_cast<unsigned>(heap.minFreeBytes), APP_STATE.openEpubPath.c_str());
  replyOk(cmd.name, detail);
}

void turnPage(const SerialCommand& cmd, const Context&) {
  bool forward = true;
  bool chapter = false;
  if (!serial_command::parseTurn(cmd.arg, forward, chapter)) return replyErr(cmd.name, BAD_ARGUMENT);
  if (!activityManager.isForegroundReader()) return replyErr(cmd.name, "no book in front");
  if (!activityManager.remoteTurn(forward, chapter)) return replyErr(cmd.name, "busy or no such page");
  followInput();
  replyOk(cmd.name);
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
    {"BTN", true, pressButton},
    {"IDLE", true, waitIdle},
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
#ifdef CROSSPOINT_SERIAL_TEST_HOOKS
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
  finishIdle(mappedInput);
#endif
  const bool acted = readCommand(renderer, mappedInput);
#ifdef CROSSPOINT_SERIAL_TEST_HOOKS
  serviceDebugWifi(renderer);
#endif
  return acted;
}

bool serialConsoleKeepsAwake() {
#ifdef CROSSPOINT_SERIAL_TEST_HOOKS
  return !presses.idle() || idleGate.isWaiting() || debugWifiConnecting ||
         (debugWebServer && debugWebServer->isRunning());
#else
  return false;
#endif
}
