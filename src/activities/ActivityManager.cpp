#include "ActivityManager.h"

#include <BlePageTurner.h>
#include <BoardConfig.h>
#include <FontCacheManager.h>
#include <FsHelpers.h>
#include <HalDisplay.h>
#include <HalFrontlight.h>
#include <HalPowerManager.h>
#include <Memory.h>
#include <VectorFontSupport.h>

#include <algorithm>
#include <utility>

#include "Activity.h"
#include "CrossPointSettings.h"
#include "HapticFeedback.h"
#include "OpdsServerStore.h"
#include "SdCardFontSystem.h"
#include "boot_sleep/BootActivity.h"
#include "boot_sleep/SleepActivity.h"
#include "browser/OpdsBookBrowserActivity.h"
#include "components/HeaderBackTapTarget.h"
#include "components/UiAppHelpers.h"
#include "home/CrashActivity.h"
#include "home/FileBrowserActivity.h"
#include "home/HomeActivity.h"
#include "library/LibraryListActivity.h"
#include "network/CrossPointWebServerActivity.h"
#include "network/UsbDriveActivity.h"
#include "plugins/PluginCatalogActivity.h"
#include "reader/ReaderActivity.h"
#include "reader/RemoteTurnGate.h"
#include "settings/OpdsServerListActivity.h"
#include "settings/SettingsListActivity.h"
#include "util/BmpViewerActivity.h"
#include "util/FrontlightPanelActivity.h"
#if CROSSPOINT_DESSEN_APPS
#include "plugins/DessenAppActivity.h"
#include "util/PluginEvents.h"
#include "util/PluginLocations.h"
#endif
#include "util/FullScreenMessageActivity.h"

static portMUX_TYPE activityManagerSpinlock = portMUX_INITIALIZER_UNLOCKED;

ActivityManager::ActivityManager(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : renderer(renderer), mappedInput(mappedInput), renderingMutex(xSemaphoreCreateMutex()) {
  assert(renderingMutex != nullptr && "Failed to create rendering mutex");
  stackActivities.reserve(10);
}

ActivityManager::~ActivityManager() { assert(false); /* should never be called */ }

void ActivityManager::begin() {
#if defined(configNUM_CORES) && configNUM_CORES > 1
  constexpr BaseType_t renderTaskCore = 1;
#else
  constexpr BaseType_t renderTaskCore = 0;
#endif
#if CROSSPOINT_VECTOR_FONTS
  // FreeType rasterization and bitmap UI fonts share this task. The bitmap
  // path peaks at 6.2KB (task high-water, S31). The vector-font chain — a
  // glyph fault during layout: expat + parser + layout frames plus the scan
  // converter's 4KB stack-resident FT_RENDER_POOL_SIZE band pool — measured
  // about 8KB on Xtensa boards and is unmeasured on RISC-V, where frames run
  // deeper. 16KB keeps headroom over both; measure the vector chain on this
  // architecture before trimming.
  constexpr uint32_t renderTaskStackBytes = 16384;
#else
  constexpr uint32_t renderTaskStackBytes = 8192;
#endif
  xTaskCreatePinnedToCore(&renderTaskTrampoline, "ActivityManagerRender",
                          renderTaskStackBytes,  // Stack size
                          this,                  // Parameters
                          1,                     // Priority
                          &renderTaskHandle,     // Task handle
                          renderTaskCore  // Keep long renders/cover decodes off CPU 0's idle watchdog when available
  );
  assert(renderTaskHandle != nullptr && "Failed to create render task");
}

void ActivityManager::renderTaskTrampoline(void* param) {
  auto* self = static_cast<ActivityManager*>(param);
  self->renderTaskLoop();
}

void ActivityManager::renderTaskLoop() {
  while (true) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    // Acquire the lock before reading currentActivity to avoid a TOCTOU race
    // where the main task deletes the activity between the null-check and render().
    RenderLock lock;
    if (currentActivity) {
      HalPowerManager::Lock powerLock;  // Ensure we don't go into low-power mode while rendering
      // Night mode is a global output polarity applied to every activity.
      // The sleep screen forces normal polarity itself (SleepActivity).
      display.setInverted(SETTINGS.screenInverted != 0);
      const uint32_t renderingVisit = screenVisit;
#if CROSSPOINT_GRAY_UI
      // Frames this render shows go out as 16-level images.
      const bool grayFrame = currentActivity->wantsGrayFrame() && renderer.beginGrayFrame();
#endif
      currentActivity->render(std::move(lock));
#if CROSSPOINT_GRAY_UI
      if (grayFrame) renderer.endGrayFrame();
#endif
      paintedVisit.store(renderingVisit, std::memory_order_release);
    }
    // Notify any task blocked in requestUpdateAndWait() that the render is done.
    TaskHandle_t waiter = nullptr;
    taskENTER_CRITICAL(&activityManagerSpinlock);
    waiter = waitingTaskHandle;
    waitingTaskHandle = nullptr;
    taskEXIT_CRITICAL(&activityManagerSpinlock);
    if (waiter) {
      xTaskNotify(waiter, 1, eIncrement);
    }
  }
}

void ActivityManager::loop() {
#if CROSSPOINT_VECTOR_FONTS
  if (sdFontSystem.uiTtfFailed()) {
    RenderLock lock(RenderLock::Mode::Try);
    if (lock.ownsLock()) {
      sdFontSystem.recoverUiFont(renderer);
      refreshSharedUiThemeTokens(makeUiTarget(renderer));
      requestUpdate();
    }
  }
#endif
  if (mappedInput.consumeSuppressedRelease()) return;

#if CROSSPOINT_DESSEN_APPS
  // A launch-mode plugin-event handler asked to open its app (see PluginEvents).
  // Only when idle between screen changes, so it stacks cleanly over whatever is
  // on top; the app's queued event(s) wait in its app-events.jsonl to be read.
  if (pendingAction == PendingAction::None && SETTINGS.pluginsEnabled &&
      !(currentActivity && currentActivity->requiresExclusiveStorageLoop())) {
    std::string launch = pluginevents::takePendingLaunch();
    // Not over an app a book waits for: the event stays queued for its app's next run.
    if (!launch.empty() && !(currentActivity && currentActivity->opensBookNext()) && Storage.exists(launch.c_str())) {
      if (auto app = makeUniqueNoThrow<DessenAppActivity>(renderer, mappedInput, std::move(launch))) {
        // In place of Home, which is built again after it: on a board without PSRAM
        // the app's memory does not fit beside a home launcher's.
        if (currentActivity && currentActivity->isHomeScreen() && stackActivities.empty())
          replaceActivity(std::move(app));
        else
          pushActivity(std::move(app));
        return;
      }
      LOG_ERR("DSN", "OOM: event-launch app");
    }
    if (runBackgroundApp()) return;
  }
#endif

  if (currentActivity && currentActivity->requiresExclusiveStorageLoop()) {
    currentActivity->loop();
    // An exclusive-storage activity must restart rather than navigate away:
    // processing a pending action here could re-enable filesystem users while
    // the USB host still owns the raw SD card.
    if (requestedUpdate.exchange(false) && renderTaskHandle) {
      xTaskNotify(renderTaskHandle, 1, eIncrement);
    }
    return;
  }

  // Radio shutdown can defer a screen change after the outgoing activity has released its resources.
  if (currentActivity && pendingAction == PendingAction::None) {
#if FREEINK_CAP_TOUCH && FREEINK_CAP_FRONTLIGHT
    // Reading screens only.
    if (SETTINGS.edgeLightSwipes && mappedInput.hasTouch() && Frontlight.present() &&
        currentActivity->isReaderActivity()) {
      edgeLightSlide.update(mappedInput, renderer);
    } else {
      edgeLightSlide.cancel(mappedInput);
    }
#endif

    if (!currentActivity->isHomeActivity() && mappedInput.wasHomeGesture()) {
      if (currentActivity->handleHomeGesture()) {
        return;
      }
      goHome();
      return;
    }

    // Tap-first control-center entry: a tap on the status-bar band of the
    // top-level tab screens opens it, mirroring the top-edge swipe (which some
    // panels' etched glass makes unreliable). The reader keeps its clean page
    // (no status bar there to tap). Touch boards only, like the swipe itself.
    bool statusBarTap = false;
    if (mappedInput.hasTouch() && (currentActivity->name == "Home" || currentActivity->name == "FileBrowser" ||
                                   currentActivity->name == "Settings" || currentActivity->name == "SettingsList" ||
                                   currentActivity->name == "NetworkModeSelection")) {
      int tx = 0;
      int ty = 0;
      // The header back button shares this band; its taps stay Back.
      statusBarTap = mappedInput.wasScreenTapped(tx, ty) && ty < 44 && !HeaderBackTapTarget::contains(tx, ty);
    }
    if (mappedInput.hasTouch() && currentActivity->name != "FrontlightPanel" &&
        (statusBarTap || mappedInput.wasLightPanelGesture())) {
      haptic_feedback::touchAction();
      pushActivity(std::make_unique<FrontlightPanelActivity>(renderer, mappedInput));
      return;
    }

    // Note: do not hold a lock here, the loop() method must be responsible for acquire one if needed
    currentActivity->loop();
  }

#if FREEINK_CAP_TOUCH && FREEINK_CAP_FRONTLIGHT
  // A screen change or sleep ends a slide in progress and saves its level,
  // including a change the activity requested in this pass.
  if (pendingAction != PendingAction::None) edgeLightSlide.cancel(mappedInput);
#endif

  while (pendingAction != PendingAction::None) {
    // The page turner's radio gives its heap back before the next screen allocates. Its teardown
    // can span loop passes and runs outside the render lock.
    if (pendingAction != PendingAction::ReplaceForSleep &&
        !bleturner::beforeScreenChange(0, pendingActivity && pendingActivity->isReaderActivity())) {
      return;
    }
    if (pendingAction == PendingAction::Pop) {
      RenderLock lock;

      if (!currentActivity) {
        // Should never happen in practice
        LOG_ERR("ACT", "Pop set but currentActivity is null; ignoring pop request");
        pendingAction = PendingAction::None;
        continue;
      }

      mappedInput.discardBufferedTouch();
      ++screenVisit;
      ActivityResult pendingResult = std::move(currentActivity->result);
#if CROSSPOINT_DESSEN_APPS
      const bool afterBackgroundApp = noteBackgroundAppEnd(pendingResult);
#endif

      // A missing book can pop the reader before it paints over the A4 splash.
      const bool cleanHome = BoardConfig::isEegoA4() && stackActivities.empty() && currentActivity->isReaderActivity();
      exitActivity(lock);
      pendingAction = PendingAction::None;

      if (stackActivities.empty()) {
        LOG_DBG("ACT", "No more activities on stack, going home");
        lock.unlock();  // goHome may acquire its own lock
        goHome(HomeMenuItem::NONE, cleanHome);
        continue;  // Will launch goHome immediately

      } else {
        currentActivity = std::move(stackActivities.back());
        stackActivities.pop_back();
        LOG_DBG("ACT", "Popped from activity stack, new size = %zu", stackActivities.size());
        // Handle result if necessary
        if (currentActivity->resultHandler) {
          LOG_DBG("ACT", "Handling result for popped activity");

          // Move it here to avoid the case where handler calling another startActivityForResult()
          auto handler = std::move(currentActivity->resultHandler);
          currentActivity->resultHandler = nullptr;
          lock.unlock();  // Handler may acquire its own lock
          handler(pendingResult);
        }
#if CROSSPOINT_DESSEN_APPS
        if (afterBackgroundApp && pendingAction == PendingAction::None) {
          if (lock.ownsLock()) lock.unlock();  // the screen takes its own to read its list again
          currentActivity->afterBackgroundApp();
        }
#endif

        // Request an update to ensure the popped activity gets re-rendered
        if (pendingAction == PendingAction::None) {
          requestUpdate();
        }

        // Handler may request another pending action, we will handle it in the next loop iteration
        continue;
      }

    } else if (pendingActivity) {
      // Current activity has requested a new activity to be launched
      RenderLock lock;

      if (pendingAction == PendingAction::Replace || pendingAction == PendingAction::ReplaceForSleep) {
        // Destroy the current activity
        exitActivity(lock);
        // Clear the stack
        while (!stackActivities.empty()) {
          stackActivities.back()->onExit();
          stackActivities.pop_back();
        }
      } else if (pendingAction == PendingAction::Push) {
        // Move current activity to stack
        if (currentActivity) currentActivity->onCovered();
        stackActivities.push_back(std::move(currentActivity));
        // The parent's header back rect must not route taps on the pushed
        // screen (which may draw no header of its own).
        HeaderBackTapTarget::clear();
        LOG_DBG("ACT", "Pushed to activity stack, new size = %zu", stackActivities.size());
      }
      mappedInput.discardBufferedTouch();
      ++screenVisit;
      pendingAction = PendingAction::None;
      currentActivity = std::move(pendingActivity);

      lock.unlock();  // onEnter may acquire its own lock
      currentActivity->onEnter();

      // onEnter may request another pending action, we will handle it in the next loop iteration
      continue;
    }
  }

  if (requestedUpdate.exchange(false)) {
    // Using direct notification to signal the render task to update
    // Increment counter so multiple rapid calls won't be lost
    if (renderTaskHandle) {
      xTaskNotify(renderTaskHandle, 1, eIncrement);
    }
  }
}

#if CROSSPOINT_DESSEN_APPS
bool ActivityManager::runBackgroundApp() {
  constexpr unsigned long QUIET_MS = 2000;
  constexpr unsigned long LATE_MS = 10000;
  const unsigned long now = millis();
  if (auto launch = pluginevents::takeBackgroundLaunch(); !launch.app.empty()) {
    backgroundApp = std::move(launch);
    backgroundSince = now;
  }
  const bool pressed = gpio.wasAnyPressed() || gpio.wasAnyReleased() || gpio.wasTouchActivity();
  if (pressed || quietVisit != screenVisit) {
    // Not the release of the key that led here.
    visitTouched = gpio.wasAnyPressed() || gpio.wasTouchActivity() || (visitTouched && quietVisit == screenVisit);
    quietVisit = screenVisit;
    quietSince = now;
  }
  // Behind Home, or a list on it, once its picture is up and nothing was pressed for a moment. Not
  // behind the reader, which runs its own ("reader.progress"): it waits for the book to be closed.
  if (backgroundApp.app.empty() || !currentActivity || now - quietSince < QUIET_MS ||
      paintedVisit.load(std::memory_order_acquire) != screenVisit || RenderLock::peek() || isReaderActivity() ||
      currentActivity->opensBookNext() || currentActivity->preventAutoSleep()) {
    return false;
  }
  const bool home = currentActivity->isHomeScreen() && stackActivities.empty();
  // Home is built again after the app, so not once something was selected on it.
  if (home ? visitTouched : currentActivity->name != "FileBrowser" && currentActivity->name != "Library") return false;
  // The plugin may have been updated while the launch waited: its manifest as it is now decides.
  if (!DessenAppActivity::backgroundRunAllowed() || !backgroundApp.granted() ||
      !Storage.exists(backgroundApp.app.c_str())) {
    backgroundApp = {};
    return false;
  }
  // The app only goes by a fresh event.
  if ((backgroundApp.tries > 0 || now - backgroundSince > LATE_MS) && !backgroundApp.requeue()) {
    backgroundApp = {};
    return false;
  }
  auto app = makeUniqueNoThrow<DessenAppActivity>(renderer, mappedInput, backgroundApp.app, false, std::string(),
                                                  /*background=*/true);
  if (!app) {
    LOG_ERR("DSN", "OOM: background app");
    backgroundApp = {};
    return false;
  }
  runningApp = std::exchange(backgroundApp, {});
  runningApp.tries++;
  // In place of Home, as an app that is launched: their memory does not fit side by side.
  if (home)
    replaceActivity(std::move(app));
  else
    pushActivity(std::move(app));
  return true;
}

bool ActivityManager::noteBackgroundAppEnd(const ActivityResult& result) {
  const auto* ended = std::get_if<BackgroundAppResult>(&result.data);
  if (!ended) return false;
  constexpr uint8_t MAX_TRIES = 3;
  const auto ran = std::exchange(runningApp, {});
  // The reader's own run, which it retries itself. runningApp, if set, is a run of
  // ours that never came back here (it opened a book): not this one to retry.
  if (!stackActivities.empty() && stackActivities.back()->isReaderActivity()) return true;
  if (ended->end == BackgroundAppResult::End::Interrupted && backgroundApp.app.empty() && ran.tries < MAX_TRIES) {
    backgroundApp = ran;
  }
  return true;
}
#endif

void ActivityManager::exitActivity(const RenderLock& lock) {
  // Note: lock must be held by the caller
  if (currentActivity) {
    currentActivity->onExit();
    currentActivity.reset();
  }
  // The outgoing screen's header back button must not eat taps on the next
  // screen; the next header draw re-records it.
  HeaderBackTapTarget::clear();
}

void ActivityManager::replaceActivity(std::unique_ptr<Activity>&& newActivity) {
  mappedInput.resetHomeButtonInput();
  // Note: no lock here, this is usually called by loop() and we may run into deadlock
  if (currentActivity) {
    // Defer launch if we're currently in an activity, to avoid deleting the current activity
    // leading to the "delete this" problem
    pendingActivity = std::move(newActivity);
    pendingAction = PendingAction::Replace;
  } else {
    // No current activity, safe to launch immediately
    mappedInput.discardBufferedTouch();
    currentActivity = std::move(newActivity);
    currentActivity->onEnter();
  }
}

void ActivityManager::goToFileTransfer() {
  replaceActivity(std::make_unique<CrossPointWebServerActivity>(renderer, mappedInput));
}

void ActivityManager::goToJoinNetwork() {
  // Post heap-defrag reboot: enter the web-server activity straight in Join
  // Network mode (skips mode selection, does not reboot again).
  replaceActivity(std::make_unique<CrossPointWebServerActivity>(renderer, mappedInput, /*startInJoinNetwork=*/true));
}

void ActivityManager::goToUsbDrive() {
#if FREEINK_CAP_USB_MSC
  auto activity = makeUniqueNoThrow<UsbDriveActivity>(renderer, mappedInput);
  if (!activity) {
    LOG_ERR("ACT", "OOM: USB Drive activity");
    return;
  }
  replaceActivity(std::move(activity));
#else
  LOG_ERR("ACT", "USB Drive requested in a build without USB Drive capability");
#endif
}

void ActivityManager::goToSettings(const SettingsSection openSection) {
  replaceActivity(std::make_unique<SettingsListActivity>(renderer, mappedInput, openSection));
}

void ActivityManager::goToFileBrowser(std::string path) {
  replaceActivity(std::make_unique<FileBrowserActivity>(renderer, mappedInput, std::move(path)));
}

bool ActivityManager::goToLibrary() {
  auto activity = makeUniqueNoThrow<LibraryListActivity>(renderer, mappedInput);
  if (!activity) {
    LOG_ERR("ACT", "OOM: library activity");
    return false;
  }
  replaceActivity(std::move(activity));
  return true;
}

void ActivityManager::goToBrowser() {
  const auto& servers = OPDS_STORE.getServers();
  // Skip the server picker when there's only one server configured
  if (servers.size() == 1) {
    replaceActivity(std::make_unique<OpdsBookBrowserActivity>(renderer, mappedInput, servers[0]));
  } else {
    replaceActivity(std::make_unique<OpdsServerListActivity>(renderer, mappedInput, true));
  }
}

void ActivityManager::goToPlugins() {
  replaceActivity(std::make_unique<PluginCatalogActivity>(renderer, mappedInput, /*rootMode=*/true));
}

bool ActivityManager::goToReader(std::string path, const bool allowFastInitialRefresh) {
  if (path.empty()) {
    goToFileBrowser("/");
    return true;
  }

  if (FsHelpers::hasImageExtension(path)) {
    auto activity = makeUniqueNoThrow<BmpViewerActivity>(renderer, mappedInput, std::move(path));
    if (!activity) {
      LOG_ERR("ACT", "OOM: bitmap viewer activity");
      return false;
    }
    replaceActivity(std::move(activity));
    return true;
  }

  auto activity = ReaderActivity::create(renderer, mappedInput, std::move(path), allowFastInitialRefresh);
  if (!activity) return false;
  activity->noteOpened();
  replaceActivity(std::move(activity));
  return true;
}

bool ActivityManager::returnToReader(std::string path, const bool allowFastInitialRefresh) {
  auto activity = ReaderActivity::create(renderer, mappedInput, std::move(path), allowFastInitialRefresh);
  if (!activity) return false;
  replaceActivity(std::move(activity));
  return true;
}

bool ActivityManager::goToSleep(bool fromTimeout) {
  auto sleep = std::make_unique<SleepActivity>(renderer, mappedInput, fromTimeout);
  auto* screen = sleep.get();
  replaceActivity(std::move(sleep));
  if (pendingAction == PendingAction::Replace) pendingAction = PendingAction::ReplaceForSleep;
  loop();  // Important: sleep screen must be rendered immediately, the caller will go to sleep right after this returns
  return currentActivity.get() == screen && !screen->drewGray16Image;
}

void ActivityManager::goToBoot() { replaceActivity(std::make_unique<BootActivity>(renderer, mappedInput)); }

void ActivityManager::goToFullScreenMessage(std::string message, EpdFontFamily::Style style) {
  replaceActivity(std::make_unique<FullScreenMessageActivity>(renderer, mappedInput, std::move(message), style));
}

void ActivityManager::goHome(HomeMenuItem initialMenuItem, bool cleanInitialRefresh, bool forceDefaultHome) {
  if (initialMenuItem == HomeMenuItem::NONE && currentActivity) {
    const auto& activityName = currentActivity->name;
    if (activityName == "FileBrowser") {
      initialMenuItem = HomeMenuItem::FILE_BROWSER;
    } else if (activityName == "Library") {
      initialMenuItem = HomeMenuItem::LIBRARY;
    } else if (activityName == "PluginCatalog") {
      initialMenuItem = HomeMenuItem::PLUGINS;
    } else if (activityName == "OpdsBookBrowser") {
      initialMenuItem = HomeMenuItem::OPDS_BROWSER;
    } else if (activityName == "CrossPointWebServer") {
      initialMenuItem = HomeMenuItem::FILE_TRANSFER;
    } else if (activityName == "Settings" || activityName == "SettingsList") {
      initialMenuItem = HomeMenuItem::SETTINGS_MENU;
    }
  }
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  // Leaving a book: its anti-aliased greys and the fast page turns before them
  // leave traces that a changed-pixels-only update keeps, so draw Home clean
  // (every pixel), as the vendor firmware does on a screen change from greys.
  if (BoardConfig::isMetalioEInk4Plus() && (isReaderActivity() || initialMenuItem == HomeMenuItem::SETTINGS_MENU)) {
    cleanInitialRefresh = true;
  }
#endif
  // EEGO A4: after a gray reader page, a fast refresh leaves the page ghosting
  // in Home's dithered areas.
  if (BoardConfig::isEegoA4() && isReaderActivity()) cleanInitialRefresh = true;
#if CROSSPOINT_DESSEN_APPS
  if (!forceDefaultHome && SETTINGS.pluginsEnabled && SETTINGS.customHomeApp[0] != '\0') {
    std::string path = SETTINGS.customHomeApp;
    const size_t fileSlash = path.find_last_of('/');
    if (fileSlash != std::string::npos && fileSlash > 0 &&
        path.compare(fileSlash, std::string::npos, "/app.bin") == 0) {
      const std::string dir = path.substr(0, fileSlash);
      const std::string name = dir.substr(dir.find_last_of('/') + 1);
      if (!name.empty() && name.front() != '.' && PluginLocations::findPluginDir(name.c_str()) == dir &&
          Storage.exists((dir + "/manifest.json").c_str()) && Storage.exists(path.c_str())) {
        if (auto launcher =
                makeUniqueNoThrow<DessenAppActivity>(renderer, mappedInput, std::move(path), /*homeLauncher=*/true)) {
          replaceActivity(std::move(launcher));
          return;
        }
        LOG_ERR("DSN", "OOM: home launcher");
      }
    }
  }
#endif
  replaceActivity(std::make_unique<HomeActivity>(renderer, mappedInput, initialMenuItem, cleanInitialRefresh));
}
void ActivityManager::goToCrashReport() { replaceActivity(std::make_unique<CrashActivity>(renderer, mappedInput)); }

void ActivityManager::pushActivity(std::unique_ptr<Activity>&& activity) {
  mappedInput.resetHomeButtonInput();
  if (pendingActivity) {
    // Should never happen in practice
    LOG_ERR("ACT", "pendingActivity while pushActivity is not expected");
    pendingActivity.reset();
  }
  pendingActivity = std::move(activity);
  pendingAction = PendingAction::Push;
}

void ActivityManager::popActivity() {
  mappedInput.resetHomeButtonInput();
  if (pendingActivity) {
    // Should never happen in practice
    LOG_ERR("ACT", "pendingActivity while popActivity is not expected");
    pendingActivity.reset();
  }
  pendingAction = PendingAction::Pop;
}

bool ActivityManager::preventAutoSleep() const { return currentActivity && currentActivity->preventAutoSleep(); }

bool ActivityManager::requiresExclusiveStorageLoop() const {
  return currentActivity && currentActivity->requiresExclusiveStorageLoop();
}

bool ActivityManager::isReaderActivity() const {
  return std::any_of(stackActivities.begin(), stackActivities.end(),
                     [](const auto& activity) { return activity->isReaderActivity(); }) ||
         (currentActivity && currentActivity->isReaderActivity());
}

bool ActivityManager::isForegroundReader() const {
  return pendingAction == PendingAction::None && currentActivity && currentActivity->isReaderActivity();
}

bool ActivityManager::isRemoteReaderContext() const {
  return pendingAction == PendingAction::None && currentActivity && currentActivity->acceptsRemoteInput();
}

bool ActivityManager::remoteClick(const RemoteButton button) {
  if (!isRemoteReaderContext() || RenderLock::peek() || requestedUpdate.load()) return false;
  return mappedInput.injectRemoteClick(button);
}

bool ActivityManager::isForegroundHomeShown() const {
  return pendingAction == PendingAction::None && currentActivity && currentActivity->name == "Home" &&
         paintedVisit.load(std::memory_order_acquire) == screenVisit;
}

bool ActivityManager::remoteShortcut(const bool readerMenu) {
  if (!isForegroundReader()) return false;
  auto* reader = static_cast<ReaderActivity*>(currentActivity.get());
  if (!remoteTurnAccepted(reader->pageRendered.load(std::memory_order_acquire), RenderLock::peek(),
                          reader->inputOverPage())) {
    return false;
  }
  return reader->remoteShortcut(readerMenu);
}

bool ActivityManager::remoteTurn(const bool forward, const bool chapter) {
  if (!isRemoteReaderContext() || mappedInput.hasRemoteClick()) return false;
  auto* reader = isForegroundReader() ? static_cast<ReaderActivity*>(currentActivity.get()) : nullptr;
  if (!reader || reader->inputOverPage()) {
    return !chapter && remoteClick(forward ? RemoteButton::Next : RemoteButton::Previous);
  }
  if (!remoteTurnAccepted(reader->pageRendered.load(std::memory_order_acquire), RenderLock::peek(),
                          reader->inputOverPage())) {
    return false;
  }
  const bool turned = chapter ? reader->skipPages(forward ? 1 : -1) : reader->pageTurn(forward);
  if (turned) requestUpdate();
  return turned;
}

bool ActivityManager::handleForcedRefresh() { return currentActivity && currentActivity->handleForcedRefresh(); }

bool ActivityManager::skipLoopDelay() const { return currentActivity && currentActivity->skipLoopDelay(); }

ScreenshotInfo ActivityManager::getScreenshotInfo() const {
  if (currentActivity) {
    return currentActivity->getScreenshotInfo();
  }
  return {};
}

void ActivityManager::prepareForSleep() {
  RenderLock lock;
  for (const auto& activity : stackActivities) activity->prepareForSleep();
  if (currentActivity) currentActivity->prepareForSleep();
}

void ActivityManager::requestUpdate(bool immediate) {
  if (immediate) {
    if (renderTaskHandle) {
      xTaskNotify(renderTaskHandle, 1, eIncrement);
    }
  } else {
    // Deferring the update until current loop is finished
    // This is to avoid multiple updates being requested in the same loop
    requestedUpdate = true;
  }
}
void ActivityManager::requestUpdateAndWait() {
  if (!renderTaskHandle) {
    return;
  }

  // Atomic section to perform checks
  taskENTER_CRITICAL(&activityManagerSpinlock);
  auto currTaskHandler = xTaskGetCurrentTaskHandle();
  auto mutexHolder = xSemaphoreGetMutexHolder(renderingMutex);
  bool isRenderTask = (currTaskHandler == renderTaskHandle);
  bool alreadyWaiting = (waitingTaskHandle != nullptr);
  bool holdingRenderLock = (mutexHolder == currTaskHandler);
  if (!alreadyWaiting && !isRenderTask && !holdingRenderLock) {
    waitingTaskHandle = currTaskHandler;
  }
  taskEXIT_CRITICAL(&activityManagerSpinlock);

  // Render task cannot call requestUpdateAndWait() or it will cause a deadlock
  assert(!isRenderTask && "Render task cannot call requestUpdateAndWait()");

  // There should never be the case where 2 tasks are waiting for a render at the same time
  assert(!alreadyWaiting && "Already waiting for a render to complete");

  // Cannot call while holding RenderLock or it will cause a deadlock
  assert(!holdingRenderLock && "Cannot call requestUpdateAndWait() while holding RenderLock");

  xTaskNotify(renderTaskHandle, 1, eIncrement);
  ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
}

// RenderLock

RenderLock::RenderLock(Mode mode) {
  isLocked = xSemaphoreTake(activityManager.renderingMutex, mode == Mode::Try ? 0 : portMAX_DELAY) == pdTRUE;
  assert((mode == Mode::Try || isLocked) && "Blocking render lock acquisition failed");
}

RenderLock::RenderLock(Activity&) : RenderLock(Mode::Blocking) {}

RenderLock::~RenderLock() {
  if (isLocked) {
    xSemaphoreGive(activityManager.renderingMutex);
    isLocked = false;
  }
}

void RenderLock::unlock() {
  if (isLocked) {
    xSemaphoreGive(activityManager.renderingMutex);
    isLocked = false;
  }
}

/**
 *
 * Checks if renderingMutex is busy.
 *
 * @return true if renderingMutex is busy, otherwise false.
 *
 */
bool RenderLock::peek() { return xQueuePeek(activityManager.renderingMutex, NULL, 0) != pdTRUE; };
