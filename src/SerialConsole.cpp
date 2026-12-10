#include "SerialConsole.h"

#include <Epub.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalFrontlight.h>
#include <HalGPIO.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <Logging.h>

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
#include <HalPowerManager.h>
#include <WiFi.h>

#include <memory>

#include "network/CrossPointWebServer.h"
#include "util/TaskWatchdog.h"
#endif

namespace {

// The name as echoed in replies and the log: up to its first ':', so a refused
// WIFI:<ssid>:<password> line never echoes the password.
std::string_view replyName(const SerialCommand& cmd) { return cmd.name.substr(0, cmd.name.find(':')); }

void replyOk(const SerialCommand& cmd, const char* detail = "") {
  const std::string_view name = replyName(cmd);
  logSerial.printf("CMD_OK %.*s%s%s\n", static_cast<int>(name.size()), name.data(), *detail ? " " : "", detail);
}

void replyErr(const SerialCommand& cmd, const char* reason) {
  const std::string_view name = replyName(cmd);
  // Also in the device log, worded so the host never mistakes it for the reply.
  // A busy click is routine (the host retries), so it stays at debug level.
  if (std::strcmp(reason, "busy") == 0) {
    LOG_DBG("CON", "%.*s refused: %s", static_cast<int>(name.size()), name.data(), reason);
  } else {
    LOG_ERR("CON", "%.*s refused: %s", static_cast<int>(name.size()), name.data(), reason);
  }
  logSerial.printf("CMD_ERR %.*s %s\n", static_cast<int>(name.size()), name.data(), reason);
}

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
    const size_t n = logSerial.write(frame + sent, bufferSize - sent);
    if (n > 0) {
      sent += n;
      lastProgress = millis();
    } else if (millis() - lastProgress >= STALL_LIMIT_MS) {
      break;
    } else {
      delay(1);
    }
  }
  logSerial.printf("SCREENSHOT_END\n");
  if (sent < bufferSize) LOG_ERR("CON", "Screenshot stalled after %u of %u bytes", sent, bufferSize);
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

bool parseSerialNumber(const char* start, const char* end, long& value) {
  char* next;
  errno = 0;
  value = strtol(start, &next, 10);
  return next != start && next == end && errno != ERANGE && value >= 0;
}

// KEY, LIGHT, TAP and WIFI, with their own replies or log lines. Returns false
// for any other command.
bool runInputHook(const SerialCommand& parsed, const std::string_view line, GfxRenderer& renderer,
                  MappedInputManager& mappedInput) {
  if (parsed.name != "KEY" && parsed.name != "LIGHT" && parsed.name != "TAP" && parsed.name.substr(0, 5) != "WIFI:") {
    return false;
  }
  String cmd(line.data(), line.size());
  cmd.trim();
  if (cmd == "KEY" || cmd.startsWith("KEY ")) {
    // CMD:KEY CONFIRM|BACK|HOME|NEXT|PREV: one click, as from a page turner.
    String key = cmd.substring(4);
    key.trim();
    key.toUpperCase();
    const RemoteButton button = key == "CONFIRM" ? RemoteButton::Confirm
                                : key == "BACK"  ? RemoteButton::Back
                                : key == "HOME"  ? RemoteButton::Home
                                : key == "NEXT"  ? RemoteButton::Next
                                : key == "PREV"  ? RemoteButton::Previous
                                                 : RemoteButton::None;
    logSerial.print(mappedInput.injectRemoteClick(button) ? "KEY_OK\n" : "KEY_ERR\n");
  } else if (cmd == "LIGHT" || cmd.startsWith("LIGHT ")) {
    // CMD:LIGHT percent: frontlight brightness, 0 = off. Not saved.
    long percent;
    if (Frontlight.present() && parseSerialNumber(cmd.c_str() + 5, cmd.c_str() + cmd.length(), percent) &&
        percent <= 100) {
      if (percent > 0) Frontlight.setBrightness(static_cast<uint8_t>(percent));
      Frontlight.setOn(percent > 0);
      logSerial.print("LIGHT_OK\n");
    } else {
      logSerial.print("LIGHT_ERR\n");
    }
  } else if (cmd == "TAP" || cmd.startsWith("TAP ")) {
    // CMD:TAP fx fy [ms]: touch at a fraction (0..1) of the screen as it is shown, from the
    // top left, held ms milliseconds (default: lifted on the next loop pass).
    float fx = -1.0f;
    float fy = -1.0f;
    long holdMs = 0;
    int afterX = 0, afterY = 0;
    const char* args = cmd.c_str() + 3;
    const char* end = cmd.c_str() + cmd.length();
    if (sscanf(args, "%f%n %f%n", &fx, &afterX, &fy, &afterY) == 2 &&
        isspace(static_cast<unsigned char>(args[afterX])) && fx >= 0 && fx <= 1 && fy >= 0 && fy <= 1 &&
        (args + afterY == end ||
         (isspace(static_cast<unsigned char>(args[afterY])) && parseSerialNumber(args + afterY, end, holdMs)))) {
      // Inverse of GfxRenderer::tapToLogical's orientation mapping.
      float nx = fx;
      float ny = fy;
      switch (renderer.getOrientation()) {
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
  } else if (cmd.startsWith("WIFI:")) {
    const String rest = cmd.substring(5);
    const int sep = rest.indexOf(':');
    if (sep < 0) {
      LOG_ERR("DEBUGHOOK", "Usage: CMD:WIFI:<ssid>:<password>");
    } else {
      const String ssid = rest.substring(0, sep);
      const String password = rest.substring(sep + 1);
      LOG_INF("DEBUGHOOK", "Connecting to WiFi SSID '%s'", ssid.c_str());
      powerManager.setPowerSaving(false);  // avoid WiFi init during clock-scaled low-power mode
      WiFi.mode(WIFI_STA);
      WiFi.begin(ssid.c_str(), password.c_str());
      debugWifiConnecting = true;
      debugWifiStartedAt = millis();
    }
  }
  return true;
}
#endif  // CROSSPOINT_SERIAL_TEST_HOOKS

#ifdef ENABLE_SERIAL_CONTROL
bool homePending = false;
unsigned long homeRequestedAt = 0;
constexpr unsigned long HOME_REPLY_TIMEOUT_MS = 10000;

void finishHome() {
  if (!homePending) return;
  constexpr SerialCommand home = parseSerialCommand("HOME");
  if (activityManager.isForegroundHomeShown()) {
    homePending = false;
    replyOk(home);
  } else if (millis() - homeRequestedAt >= HOME_REPLY_TIMEOUT_MS) {
    homePending = false;
    replyErr(home, "Home did not appear");
  }
}

void sendState(const SerialCommand& cmd) {
  const auto heap = HalMemory::getInternalHeap();
  char detail[384];
  // The book path goes last: it may contain spaces.
  snprintf(detail, sizeof(detail), "activity=%s reader=%d uptime=%lu free=%u largest=%u minfree=%u book=%s",
           activityManager.foregroundName(), activityManager.isReaderActivity() ? 1 : 0, millis(),
           static_cast<unsigned>(heap.freeBytes), static_cast<unsigned>(heap.largestBlockBytes),
           static_cast<unsigned>(heap.minFreeBytes), APP_STATE.openEpubPath.c_str());
  replyOk(cmd, detail);
}

void openBook(const SerialCommand& cmd) {
  const std::string path(cmd.path);
  if (!Storage.exists(path.c_str())) return replyErr(cmd, "no such file");
  if (cmd.cold) {
    if (!FsHelpers::hasEpubExtension(path)) return replyErr(cmd, "COLD supports EPUB only");
    // The reader keeps its chapter file open; drop the layouts only once it has closed.
    if (activityManager.isReaderActivity()) return replyErr(cmd, "close the book first (HOME)");
    const std::string sections = Epub(path, "/.crosspoint").getCachePath() + "/sections";
    if (Storage.exists(sections.c_str()) && !Storage.removeDir(sections.c_str())) {
      return replyErr(cmd, "could not remove the laid-out chapters");
    }
  }
  if (!activityManager.goToReader(path)) return replyErr(cmd, "the reader could not open it");
  replyOk(cmd);
}

void restart(const SerialCommand& cmd) {
  if (cmd.restart == SerialCommand::RestartTarget::Reader && APP_STATE.openEpubPath.empty()) {
    return replyErr(cmd, "no open book");
  }
  replyOk(cmd);
  logSerial.flush();
  delay(50);
  switch (cmd.restart) {
    case SerialCommand::RestartTarget::Boot:
      ESP.restart();
      break;
    case SerialCommand::RestartTarget::Home:
      silentRestart();
      break;
    case SerialCommand::RestartTarget::Reader:
      silentRestartToReader();
      break;
  }
}
#endif  // ENABLE_SERIAL_CONTROL

void runCommand(const SerialCommand& cmd) {
#ifndef ENABLE_SERIAL_CONTROL
  // Release builds keep only the screenshot.
  if (cmd.type == SerialCommand::Type::Screenshot) return sendScreenshot();
  return replyErr(cmd, "serial control is not in this build");
#else
  switch (cmd.type) {
    case SerialCommand::Type::Invalid:
      return replyErr(cmd, cmd.error);
    case SerialCommand::Type::Ping: {
      char detail[32];
      snprintf(detail, sizeof(detail), "uptime=%lu", millis());
      return replyOk(cmd, detail);
    }
    case SerialCommand::Type::State:
      return sendState(cmd);
    case SerialCommand::Type::Screenshot:
      return sendScreenshot();
    case SerialCommand::Type::Click:
      // Busy while a frame is pending or drawing; the host retries.
      return activityManager.consoleClick(cmd.click) ? replyOk(cmd) : replyErr(cmd, "busy");
    case SerialCommand::Type::Turn:
      // Page turns only; menus take CLICK NEXT/PREV.
      if (!activityManager.isForegroundReader()) return replyErr(cmd, "no book in front");
      return activityManager.remoteTurn(cmd.forward, cmd.chapter) ? replyOk(cmd) : replyErr(cmd, "busy");
    case SerialCommand::Type::Menu:
      return activityManager.remoteShortcut(true) ? replyOk(cmd) : replyErr(cmd, "busy or no book in front");
    case SerialCommand::Type::Home:
      // Answered once Home has painted (pollSerialConsole), so a script's next
      // step never races the reader closing.
      activityManager.goHome();
      homeRequestedAt = millis();
      homePending = true;
      return;
    case SerialCommand::Type::Open:
      return openBook(cmd);
    case SerialCommand::Type::Restart:
      return restart(cmd);
  }
#endif
}

// Reads and runs at most one command; true as pollSerialConsole() describes.
bool readCommand([[maybe_unused]] GfxRenderer& renderer, [[maybe_unused]] MappedInputManager& mappedInput) {
  // Act only on a full line, so a slow or partial write never stalls the main
  // loop or runs a cut-off command.
#if defined(ENABLE_SERIAL_CONTROL) || defined(CROSSPOINT_SERIAL_TEST_HOOKS)
  static SerialLineBuffer<256> input;  // room for OPEN with a long path, or a hook line
#else
  static SerialLineBuffer<32> input;  // CMD:SCREENSHOT is all a release build takes
#endif
  while (logSerial.available() > 0) {
    const int byte = logSerial.read();
    if (byte < 0 || !input.feed(static_cast<char>(byte))) continue;
    const std::string_view text = input.line();
    if (text.substr(0, 4) != "CMD:") continue;
    const std::string_view body = text.substr(4);
    const SerialCommand cmd = parseSerialCommand(body);
    if (input.overflowed()) {
      replyErr(cmd, "line too long");
      continue;
    }
#ifdef CROSSPOINT_SERIAL_TEST_HOOKS
    if (runInputHook(cmd, body, renderer, mappedInput)) return true;
#endif
    runCommand(cmd);
    // One command per main-loop pass, so an injected click reaches its frame.
#ifdef ENABLE_SERIAL_CONTROL
    return true;
#else
    return false;
#endif
  }
  return false;
}

}  // namespace

bool pollSerialConsole(GfxRenderer& renderer, MappedInputManager& mappedInput) {
#ifdef ENABLE_SERIAL_CONTROL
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
