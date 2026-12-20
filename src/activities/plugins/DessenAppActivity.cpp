#if CROSSPOINT_DESSEN_APPS
#include "DessenAppActivity.h"

#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <esp_random.h>
#include <sdk/dessen_abi.h>  // DSN_HOME_*

#include <utility>

#include "MappedInputManager.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/UiAppHelpers.h"

namespace fui = freeink::ui;

namespace {
constexpr unsigned long FORCE_QUIT_HOLD_MS = 1000;
// Instruction budget per render pass, so a busy app still yields to the UI.
// A compute-heavy app advances STEP_BUDGET*MAX_STEPS_PER_RENDER instructions per
// render pass; passes are separated by the ~10ms UI-loop tick, so fewer, larger
// passes mean less wall-clock spent waiting between them. Force-quit (the Back
// long-press) is checked in loop() before the render lock, so raising this does
// not slow it. ponytail: tuned by eye; raise if a heavy app's first frame drags.
constexpr uint32_t STEP_BUDGET = 200000;
constexpr int MAX_STEPS_PER_RENDER = 16;

bool hasEvent(const fui::InputSnapshot& s) {
  return s.confirm || s.back || s.prev || s.next || (s.touchReleased && s.touchX >= 0);
}
}  // namespace

DessenAppActivity::DessenAppActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string appPath,
                                     bool homeLauncher)
    : Activity("DessenApp", renderer, mappedInput),
      appPath(std::move(appPath)),
      homeLauncher(homeLauncher),
      uiTarget(makeUiTarget(renderer)) {}

bool DessenAppActivity::loadApp() {
  HalFile file;
  if (!Storage.openFileForRead("DSN", appPath, file)) return false;
  const size_t size = file.fileSize();
  // Peek the header for the memory block the app asked for (2nd u32, little-endian).
  uint8_t hdr[DSN_HEADER_SIZE];
  if (size < DSN_HEADER_SIZE || file.read(hdr, DSN_HEADER_SIZE) != static_cast<int>(DSN_HEADER_SIZE)) return false;
  const uint32_t memSize = hdr[4] | hdr[5] << 8 | hdr[6] << 16 | hdr[7] << 24;
  if (memSize < size || memSize > MAX_APP_MEMORY) {
    LOG_ERR("DSN", "App wants %u bytes (file %u, cap %u): out of range", static_cast<unsigned>(memSize),
            static_cast<unsigned>(size), static_cast<unsigned>(MAX_APP_MEMORY));
    return false;
  }
  memory = makeUniqueNoThrow<uint8_t[]>(memSize);  // > ~4 KB -> PSRAM on an S3
  if (!memory) {
    LOG_ERR("DSN", "OOM: %u bytes of app memory", static_cast<unsigned>(memSize));
    return false;
  }
  if (!file.seek(0) || file.read(memory.get(), size) != static_cast<int>(size)) {
    LOG_ERR("DSN", "Unreadable app: %s", appPath.c_str());
    return false;
  }
  if (!host.load(memory.get(), static_cast<uint32_t>(size), memSize)) {
    LOG_ERR("DSN", "Not a valid dessen app: %s", appPath.c_str());
    return false;
  }
  host.setRandom(esp_random);
#ifdef BOARD_HAS_PSRAM
  host.setPsram(true);  // dsn_device's has_psram
#endif
  // appDir = the plugin folder; appName = its basename. These scope the app's
  // device id and key store.
  const size_t slash = appPath.find_last_of('/');
  const std::string appDir = slash == std::string::npos ? "/" : appPath.substr(0, slash);
  const size_t nameSlash = appDir.find_last_of('/');
  const std::string appName = nameSlash == std::string::npos ? appDir : appDir.substr(nameSlash + 1);
  services = makeUniqueNoThrow<CrosspointServices>(appName, appDir);
  if (!services) {
    LOG_ERR("DSN", "OOM: services");
    return false;
  }
  services->setHintContext(&renderer, &mappedInput);
  host.setServices(services.get());
  return true;
}

void DessenAppActivity::onEnter() {
  Activity::onEnter();
  {
    RenderLock lock;
#ifndef BOARD_HAS_PSRAM
    if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseSdFontCaches();
    LOG_INF("DSN", "Guest allocation headroom: free=%u max_block=%u", static_cast<unsigned>(ESP.getFreeHeap()),
            static_cast<unsigned>(ESP.getMaxAllocHeap()));
#endif
    if (loadApp()) {
      requestUpdate();
      return;
    }
  }
  leaveApp();
}

// Also when the screen is replaced without leaving through leaveApp(), as an
// event-launched app replaces a home launcher: its stored frame goes with it.
// The caller holds the RenderLock.
void DessenAppActivity::onExit() {
  if (frameStored) {
    renderer.discardStoredBwBuffer();
    frameStored = false;
  }
  Activity::onExit();
}

// The sleep screen replaces this app before Sync On Sleep runs: the Wi-Fi the app
// joined stays up for it, and goes down with the rest of sleep.
void DessenAppActivity::prepareForSleep() {
  if (services) services->handWifiToSleep();
}

bool DessenAppActivity::runUnattended(bool (*joinWifi)(), const uint32_t limitMs) {
#ifndef BOARD_HAS_PSRAM
  if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseSdFontCaches();
#endif
  if (!loadApp() || !joinWifi()) return false;
  const fui::DeviceContext device = uiTarget.deviceContext();
  const unsigned long start = millis();
  while (millis() - start < limitMs) {
    const dessen::State state =
        host.step(uiTarget, device, fui::InputSnapshot{}, dessen::FreeInkHost::SwipeNone, STEP_BUDGET);
    host.takeRefreshRequest();
    if (state == dessen::State::Busy) {
      if (services->wantsKeyboard())
        services->cancelText();
      else if (!services->serviceAsyncWork())
        delay(10);
    } else if (state == dessen::State::Faulted) {
      LOG_ERR("DSN", "App fault at 0x%08x (pc 0x%08x): %s", static_cast<unsigned>(host.vm().fault_addr),
              static_cast<unsigned>(host.vm().pc), appPath.c_str());
      return false;
    } else if (state != dessen::State::Running) {
      LOG_INF("DSN", "Ran unattended in %lu ms: %s", millis() - start, appPath.c_str());
      return true;
    }
    delay(1);
  }
  LOG_ERR("DSN", "Out of time: %s", appPath.c_str());
  return false;
}

void DessenAppActivity::leaveApp(const bool home) {
  {
    RenderLock lock;  // render() also stores/restores this frame
    if (frameStored) {
      renderer.discardStoredBwBuffer();  // release the app's last frame before the next screen runs
      frameStored = false;
    }
  }
  if (homeLauncher) {
    activityManager.goHome(HomeMenuItem::NONE, /*cleanInitialRefresh=*/false, /*forceDefaultHome=*/true);
  } else if (home) {
    onGoHome();
  } else {
    finish();
  }
}

bool DessenAppActivity::handleHomeGesture() {
  // A home-launcher app IS the home screen, so the Home button does nothing
  // (like pressing Home on the built-in Home) instead of dropping to the default
  // home. The escape hatches are a long Back press and a top-left header long-press (see loop()).
  // A normal plugin app still returns false so the Home gesture exits it.
  return homeLauncher;
}

bool DessenAppActivity::storeOverlayFrame() {
#ifndef BOARD_HAS_PSRAM
  // Keep working memory available for native screens and radio services.
  constexpr size_t reserve = 40000;
  if (ESP.getFreeHeap() < renderer.getBufferSize() + reserve || ESP.getMaxAllocHeap() < 8000) {
    return false;
  }
#endif
  return renderer.storeBwBuffer();
}

void DessenAppActivity::openKeyboard() {
  {
    RenderLock lock;
    // Button-only boards do not need a permanent backup for touch overlays.
    // A keyboard is an explicit native screen, so take a best-effort snapshot here.
    if (!frameStored) frameStored = storeOverlayFrame();
  }
  // The argument types another screen already instantiates this with, so the
  // firmware carries one copy of it.
  const char* prompt = services->keyboardPrompt().c_str();
  auto kbd = makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, prompt);
  if (!kbd) {
    RenderLock lock;
    services->cancelText();
    requestUpdate();
    return;
  }
  startActivityForResult(std::move(kbd), [this](const ActivityResult& result) {
    RenderLock lock;
    if (result.isCancelled || !std::holds_alternative<KeyboardResult>(result.data)) {
      services->cancelText();
    } else {
      services->deliverText(std::get<KeyboardResult>(result.data).text.c_str());
    }
    requestUpdate();
  });
}

void DessenAppActivity::loop() {
  if (mappedInput.wasLongPressed(MappedInputManager::Button::Back, FORCE_QUIT_HOLD_MS)) {
    LOG_INF("DSN", "Force quit: %s", appPath.c_str());
    leaveApp();
    return;
  }

  fui::InputSnapshot snap = touchSnapshotFrom(mappedInput, /*withLongPress=*/true);
  // Escape hatch for a home launcher (where the Home button is a no-op): a
  // press-and-hold in the top-left header "back" area leaves to the default
  // home. A swipe would clash with the app's own paging, so use a long-press
  // on the spot a header back button lives. touchX/Y are panel coordinates;
  // the safe-area origin is the app's (0,0).
  if (homeLauncher && snap.longPress) {
    const fui::DeviceContext dev = uiTarget.deviceContext();
    const int ox = dev.safeArea.left, oy = dev.safeArea.top;
    if (snap.touchX >= ox && snap.touchX < ox + 88 && snap.touchY >= oy && snap.touchY < oy + 72) {
      leaveApp();
      return;
    }
  }
  using Button = MappedInputManager::Button;
  using SwipeDir = MappedInputManager::SwipeDir;
  snap.confirm = mappedInput.wasReleased(Button::Confirm);
  snap.back = mappedInput.wasReleased(Button::Back);
  const bool left = mappedInput.wasReleased(Button::Left);
  const bool right = mappedInput.wasReleased(Button::Right);
  snap.prev = left || mappedInput.wasReleased(Button::Up);
  snap.next = right || mappedInput.wasReleased(Button::Down);
  // Touch swipes are their own events (distinct from the buttons), so an app can
  // use the page keys to move a selection AND a swipe to scroll. Clear the
  // release so the swipe is never also read as a tap on what it passed over.
  const SwipeDir swipe = mappedInput.wasSwipe();
  dessen::FreeInkHost::Swipe appSwipe = dessen::FreeInkHost::SwipeNone;
  if (swipe != SwipeDir::None) {
    snap.touchReleased = false;  // never also read the swipe as a tap on what it passed over
    snap.touchX = -1;
    appSwipe = swipe == SwipeDir::Up     ? dessen::FreeInkHost::SwipeUp
               : swipe == SwipeDir::Down ? dessen::FreeInkHost::SwipeDown
               : swipe == SwipeDir::Left ? dessen::FreeInkHost::SwipeLeft
                                         : dessen::FreeInkHost::SwipeRight;
  }

  dessen::State state;
  bool deliver = false, home = false;
  {
    RenderLock lock;
    state = host.state();
    if (state == dessen::State::Busy) {
      if (services->wantsKeyboard()) {
        lock.unlock();
        openKeyboard();
        return;
      }
      if (frameStored && services->needsNetworkHeap()) {
        renderer.discardStoredBwBuffer();
        frameStored = false;
      }
      // Blocking work uses the loop stack. Keep the render task out of poll().
      if (services->serviceAsyncWork()) requestUpdate();
      // Home stopped a download: leave as Home does (a launcher is home already).
      home = services->takeHome() && !homeLauncher;
      if (!home) return;
    }
    // The Back that stopped a download, now the app waits: it does what Back does.
    if (state == dessen::State::Waiting && services->takeBack()) snap.back = true;
    deliver = state == dessen::State::Waiting && (hasEvent(snap) || appSwipe != dessen::FreeInkHost::SwipeNone);
    if (deliver) {
      pendingInput = snap;
      pendingSwipe = appSwipe;
      // Both key pairs arrive as prev/next; tell the app which pair it was. The
      // step that takes pendingInput consumes the mark.
      if (snap.prev ? left : right) host.markSideways();
    }
  }

  if (home) {
    leaveApp(true);
    return;
  }

  // A launcher/home app asked to open a firmware screen and end. goTo*/goHome
  // replace this activity, so there is nothing to finish afterwards.
  if (state == dessen::State::Launch) {
    switch (host.launch()) {
      case dessen::Launch::Reader:
        if (!activityManager.goToReader(host.launchPath())) leaveApp();
        break;
      case dessen::Launch::App: {
        // A home launcher (or any app) opening another dessen app as a shortcut.
        // Replace this activity like open_book does: when the opened app exits,
        // the stack empties and goHome() re-runs the launcher.
        std::string target = host.launchPath();
        auto app = Storage.exists(target.c_str())
                       ? makeUniqueNoThrow<DessenAppActivity>(renderer, mappedInput, std::move(target))
                       : nullptr;
        if (app)
          activityManager.replaceActivity(std::move(app));
        else
          leaveApp();  // missing binary / OOM: fall back home
        break;
      }
      case dessen::Launch::Settings:
        activityManager.goToSettings();
        break;
      case dessen::Launch::Browser:
        activityManager.goToFileBrowser();
        break;
      case dessen::Launch::Home: {
        // open_home(dest): open the destination directly, the same way the home
        // menu does. goHome(item) only lands on the home menu with the item
        // highlighted, which reads as "back to the default home".
        switch (host.launchHomeDest()) {
          case DSN_HOME_SETTINGS:
            activityManager.goToSettings();
            break;
          case DSN_HOME_LIBRARY:
            if (!activityManager.goToLibrary()) leaveApp();
            break;
          case DSN_HOME_PLUGINS:
            activityManager.goToPlugins();
            break;
          case DSN_HOME_OPDS:
            activityManager.goToBrowser();
            break;
          case DSN_HOME_TRANSFER:
            activityManager.goToFileTransfer();
            break;
          case DSN_HOME_FILES:
          default:
            activityManager.goToFileBrowser();
            break;
        }
        break;
      }
      default:
        leaveApp();
        break;
    }
    return;
  }

  if (state == dessen::State::Exited || state == dessen::State::Faulted) {
    if (state == dessen::State::Faulted) {
      LOG_ERR("DSN", "App fault at 0x%08x (pc 0x%08x): %s", static_cast<unsigned>(host.vm().fault_addr),
              static_cast<unsigned>(host.vm().pc), appPath.c_str());
    }
    leaveApp();
    return;
  }
  if (deliver || state == dessen::State::Running) requestUpdate();
}

void DessenAppActivity::showFrame() {
  renderer.displayBuffer();
  // Only touch devices can open the global control-center overlay.
  // discard first: the slot holds the previous frame and storeBwBuffer()
  // errors on a double store.
  renderer.discardStoredBwBuffer();
  frameStored = mappedInput.hasTouch() && storeOverlayFrame();
}

void DessenAppActivity::render(RenderLock&&) {
  if (!services || host.state() == dessen::State::Launch) return;
  // Carries the board's bezel insets for the current rotation; the app draws inside them.
  const fui::DeviceContext device = uiTarget.deviceContext();
  bool drew = false;
  dessen::State state = dessen::State::Running;
  for (int i = 0; i < MAX_STEPS_PER_RENDER; i++) {
    state = host.step(uiTarget, device, pendingInput, pendingSwipe, STEP_BUDGET);
    pendingInput = fui::InputSnapshot{};
    pendingSwipe = dessen::FreeInkHost::SwipeNone;
    // The Back that stopped a download comes next: the screen it leads to is
    // the one shown, with one refresh; a frame before it is held back.
    if (host.takeRefreshRequest()) {
      frameHeld = services->backPending();
      if (!frameHeld) showFrame();
      drew = true;
    }
    if (state != dessen::State::Running) break;  // still running: loop() asks for another pass
  }
  // That Back drew nothing and the app waits: the frame held for it is shown.
  if (frameHeld && !services->backPending() && state == dessen::State::Waiting) {
    frameHeld = false;
    showFrame();
    drew = true;
  }
  // The app's back button, as these steps left it, for loop() to read taps
  // against; put back on every pass, as a firmware screen pushed over the
  // app (keyboard, frontlight) clears it, and the parked app cannot redo it.
  services->showBackButton();
  // We were re-rendered with no new frame of our own while the app is parked —
  // i.e. a system overlay (the frontlight panel) popped and ActivityManager asked
  // us to repaint. The parked app can't redraw itself, so restore its last frame
  // to wipe the overlay. Gated on a parked state so long in-VM work (e.g. puzzle
  // generation, which also produces no frame) does not repaint every pass.
  if (!drew && frameStored && (state == dessen::State::Waiting || state == dessen::State::Busy)) {
    renderer.restoreBwBuffer();  // repaints the saved frame; frees the slot
    renderer.displayBuffer();
    frameStored = mappedInput.hasTouch() && storeOverlayFrame();  // only touch overlays need a standing copy
  }
}

#endif  // CROSSPOINT_DESSEN_APPS
