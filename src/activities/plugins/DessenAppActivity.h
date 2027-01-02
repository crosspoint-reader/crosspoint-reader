#pragma once
#if CROSSPOINT_DESSEN_APPS

#include <FreeInkUIGfxRenderer.h>
#include <freeink/DessenFreeInk.h>

#include <memory>
#include <string>

#include "CrosspointServices.h"
#include "activities/Activity.h"
#include "activities/ActivityResult.h"
#include "util/KeyWatch.h"

// Runs one dessen app (a sandboxed RV32IM binary, e.g. <plugin dir>/app.bin)
// full-screen. The app draws through the same FreeInkUI target as the
// firmware's own screens and receives confirm/back/prev/next/tap events.
// Holding Back for a second always leaves, so an app cannot trap the user.
class DessenAppActivity final : public Activity {
 public:
  DessenAppActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string appPath,
                    bool homeLauncher = false, std::string nextBook = {}, bool background = false);

  // A background app runs with nothing shown: the screen it was opened over stays on
  // the panel. A button press ends it at once and goes to that screen. It takes the
  // screen only when it waits for input, to ask something. Ends with a
  // BackgroundAppResult.
  // False below 20% battery, and for half an hour after such a run found no network.
  static bool backgroundRunAllowed();

  void onEnter() override;
  void onExit() override;
  void prepareForSleep() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool handleHomeGesture() override;
  bool skipLoopDelay() override { return background; }
  bool opensBookNext() const override { return !nextBook.empty(); }
  // A screen over a run nobody sees (the light panel) draws over the page behind.
  void onCovered() override { coveredUnseen = coveredUnseen || background; }

  // Runs the app to its end without a screen, on the way into sleep. The activity
  // is not entered, and the caller holds the RenderLock. Nothing the app draws is
  // shown, and it ends where it would wait for input. `joinWifi` is called with
  // the app loaded, while the heap still has a block that large. The limit is
  // looked at between steps: a request that is under way completes.
  // False when the app could not be loaded, WiFi not joined, or time ran out.
  bool runUnattended(bool (*joinWifi)(), uint32_t limitMs);
  bool isHomeScreen() const override { return homeLauncher; }

 private:
  // Every app gets one fixed block; nothing else is allocated while it runs.
  // The app declares how much memory it wants in its image header; we allocate
  // exactly that (one block), capped for sanity. On PSRAM boards a block over
  // ~4 KB lands in PSRAM automatically, so apps can ask for hundreds of KB.
#ifdef BOARD_HAS_PSRAM
  static constexpr uint32_t MAX_APP_MEMORY = 4u * 1024 * 1024;
#else
  static constexpr uint32_t MAX_APP_MEMORY = 128u * 1024;  // C3: internal RAM only
#endif

  bool loadApp();
  void loopInBackground();
  void endBackground(BackgroundAppResult::End end);
  // home: the reader pressed Home, so leave as Home does.
  void leaveApp(bool home = false);
  // Opens a book after an app that ran before it, on a heap the radio is gone from.
  bool returnToReader(const std::string& path);
  void openKeyboard();       // service asked for text input
  bool storeOverlayFrame();  // best effort, under RenderLock
  void showFrame();          // the app's frame to the panel, and kept for overlays

  std::string appPath;
  const bool homeLauncher;
  const std::string nextBook;  // opens when the app ends, however it does; "" = none
  bool background;             // nothing shown yet; false once the app has the screen
  bool revealPending = false;  // its frame is drawn and not on the panel yet (render task)
  bool coveredUnseen = false;  // a screen opened over the background run: the page needs drawing again
  unsigned long backgroundStart = 0;
  KeyWatch keys;
  freeink::ui::GfxRendererTarget uiTarget;
  std::unique_ptr<uint8_t[]> memory;
  // host, pendingInput: written by the render task and by loop() under RenderLock.
  dessen::FreeInkHost host;
  freeink::ui::InputSnapshot pendingInput{};
  dessen::FreeInkHost::Swipe pendingSwipe = dessen::FreeInkHost::SwipeNone;
  std::unique_ptr<CrosspointServices> services;
  // The app's last drawn frame is snapshotted so it can be restored when a
  // system overlay (e.g. the frontlight panel) pops: the app is parked in
  // wait_event and cannot repaint itself, so the overlay would otherwise linger
  // until the app next draws.
  bool frameStored = false;
  // A frame the app refreshed while the Back that stopped its download was
  // on the way: kept off the panel, shown only if that Back draws nothing.
  bool frameHeld = false;
};

#endif  // CROSSPOINT_DESSEN_APPS
