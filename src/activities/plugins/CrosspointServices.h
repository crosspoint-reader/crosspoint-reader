#pragma once
#if CROSSPOINT_DESSEN_APPS

#include <freeink/DessenServices.h>

#include "components/HeaderBackTapTarget.h"

class GfxRenderer;
class MappedInputManager;

#include <cstdint>
#include <memory>
#include <string>

namespace freeink {
namespace content {
class Crypto;
}
}  // namespace freeink

// Firmware implementation of the dessen capability services: the thin adapter
// between the sandbox's syscall ABI and CrossPoint's own C++ APIs. It reuses
// what the firmware already has — WolfsslCrypto, HalStorage, the board HALs,
// HttpDownloader, bookkey — and performs no crypto or I/O of its own.
//
// Threading: synchronous calls (crypto, storage, board, time) run inline on the
// render task where the app's step() executes — they are CPU/SD-bound and quick.
// The blocking calls (network, RSA keygen, keyboard entry) must NOT run there
// (TLS overflows the render stack; keygen trips the watchdog), so they are
// *queued*: the service returns kPending, DessenAppActivity::serviceAsyncWork()
// runs the work on the loop task, and poll() (cheap) reports completion back to
// the render task. At most one async op is outstanding, matching the VM.
class CrosspointServices : public dessen::Services {
 public:
  // `appName` scopes device_id and the key store; `appDir` is the plugin folder.
  CrosspointServices(std::string appName, std::string appDir);
  ~CrosspointServices() override;
  // Sleep takes the radio the app brought up: Sync On Sleep uses the connection,
  // and enterDeepSleep() turns it off after that.
  void handWifiToSleep() { wifiOurs_ = false; }

  // ---- core ----
  uint32_t timeNow() override;
  int clock(uint8_t* out) override;
  bool randomBytes(uint8_t* out, uint32_t n) override;
  int deviceId(char* out, uint32_t cap) override;
  int locale(char* out, uint32_t cap) override;
  // ---- storage ----
  int fsRead(const char* path, uint8_t* out, uint32_t cap) override;
  int fsReadAt(const char* path, uint32_t offset, uint8_t* out, uint32_t cap) override;
  int fsWrite(const char* path, const uint8_t* data, uint32_t n) override;
  int fsList(const char* path, char* out, uint32_t cap) override;
  int fsDelete(const char* path) override;
  int fsAppDir(char* out, uint32_t cap) override;
  int keystore(const char* path, const uint8_t* key, uint32_t n, uint32_t expires) override;
  // image_convert: the home screen's own cover converter, on the render task as Home runs it.
  int imageConvert(const char* src, const char* dest, uint32_t height) override;
  // launcher / home
  int recents(char* out, uint32_t cap) override;
  int recentShelf(uint32_t first, uint32_t count, char* out, uint32_t cap) override;
  int bookProgress(const char* path) override;
  int bookCover(const char* path, uint32_t height, uint8_t* out, uint32_t cap) override;
  int wifiConnectStart() override;

  // ---- crypto (all wrap freeink::content::Crypto) ----
  int hash(int algo, const uint8_t* data, uint32_t n, uint8_t* out, uint32_t cap) override;
  int aesCbc(int flags, const uint8_t* keyiv, const uint8_t* data, uint32_t n, uint8_t* out, uint32_t cap) override;
  int rsaEncrypt(const uint8_t* cert, uint32_t cn, const uint8_t* data, uint32_t n, uint8_t* out,
                 uint32_t cap) override;
  int rsaDecrypt(int flags, const uint8_t* priv, uint32_t pn, const uint8_t* data, uint32_t n, uint8_t* out,
                 uint32_t cap) override;
  int rsaSign(int algo, const uint8_t* priv, uint32_t pn, const uint8_t* digest, uint32_t dn, uint8_t* out,
              uint32_t cap) override;
  int pkcs12Parse(const uint8_t* p12, uint32_t n, const char* pass, uint8_t* out, uint32_t cap) override;
  // ---- board ----
  int backlightSet(int brightness, int warm) override;
  int backlightGet() override;
  int battery() override;
  int haptic(int ms, int intensity) override;
  int accel(uint8_t* out) override;
  // ---- async: queued on the render task, run on the loop task ----
  int keygenStart(uint32_t bits, uint8_t* pub, uint32_t pubCap, uint8_t* priv, uint32_t privCap) override;
  int netStart(const char* request, uint32_t len, const uint8_t* body, uint32_t bn, uint8_t* resp,
               uint32_t cap) override;
  int fetchStart(const char* request, uint32_t len, const char* dest) override;
  int textInputStart(const char* prompt, char* out, uint32_t cap) override;
  int poll() override;

  // ---- loop-task side, driven by DessenAppActivity ----
  bool wantsKeyboard() const { return pending_ == Op::TextInput && !done_; }
  bool needsNetworkHeap() const {
    return !done_ && (pending_ == Op::Net || pending_ == Op::Fetch || pending_ == Op::WifiStart ||
                      pending_ == Op::WifiConnecting);
  }
  // Run work on the loop task. True when render can resume the VM.
  bool serviceAsyncWork();
  // An app had WiFi on since boot: what WiFi keeps for good is already gone from the free heap.
  static bool wifiStartedBefore();
  // The app's last WiFi join found no network (no saved one, the radio, or a timeout).
  bool wifiFailed() const { return wifiFailed_; }
  // The keyboard prompt the app asked for.
  const std::string& keyboardPrompt() const { return prompt_; }
  // DessenAppActivity delivers the keyboard result (or cancellation) here.
  void deliverText(const char* text);
  void cancelText();
  // Home stopped a download: true once, so the activity leaves as Home does.
  bool takeHome() {
    const bool home = home_;
    home_ = false;
    return home;
  }
  // Back stopped a download: true once, so the activity hands the app that
  // Back when it next waits, and the app does what Back does.
  bool takeBack() {
    const bool back = backPending_;
    backPending_ = false;
    return back;
  }
  bool backPending() const { return backPending_; }

  // ---- a run nobody watches ----  behind a screen, or on the way into sleep.
  // A request still going at `requestDeadline` (millis) is given up, so a server
  // that never finishes cannot hold the device. With pressesStop (behind a
  // screen) a press stops a request too, and is kept for that screen.
  void setUnattended(const unsigned long requestDeadline, const bool pressesStop) {
    unattended_ = true;
    deadline_ = requestDeadline;
    pressesStop_ = pressesStop;
  }
  // The app took the screen: its requests are the user's again.
  void endUnattended() { unattended_ = pressesStop_ = false; }
  // The buttons that stopped a request (a bit per HalGPIO::BTN_*), once.
  uint8_t takePresses() {
    const uint8_t presses = presses_;
    presses_ = 0;
    return presses;
  }
  // A touch stopped a request: true once.
  bool takeTouched() {
    const bool touched = touched_;
    touched_ = false;
    return touched;
  }
  // Something read during a request is still to be taken.
  bool inputPending() const { return presses_ || touched_ || home_ || backPending_; }

  // ---- button hints ----  the active theme's own, over the keys as the user
  // mapped them. Without a renderer (or on a touch board, or turned) none.
  void setHintContext(GfxRenderer* renderer, const MappedInputManager* input) {
    hintRenderer_ = renderer;
    hintInput_ = input;
  }
  int buttonHintsHeight() override;
  void drawButtonHints(freeink::ui::DrawTarget& target, const freeink::ui::Rect& band,
                       const char* const labels[4]) override;

  // ---- back button ----  kept here, and handed to the firmware's header back
  // target (HeaderBackTapTarget) after each render pass by showBackButton:
  // MappedInputManager makes a tap there Back, and ActivityManager clears it
  // when a screen is pushed over the app or the app ends, so each pass puts
  // it back, after a keyboard or the frontlight panel over the app too.
  int backButton(const freeink::ui::Rect& rect) override;
  void showBackButton() const { HeaderBackTapTarget::set(back_[0], back_[1], back_[2], back_[3]); }

 private:
  enum class Op : uint8_t { None, Net, Fetch, Keygen, TextInput, WifiStart, WifiConnecting };

  static int resolve(const char* path, uint32_t maxLen = 255);  // validates an app path (already the SD path)
  // Asked while a request waits or reads: true stops it. backStops: Back does (a download).
  bool requestStop(bool backStops);

  std::string appName_, appDir_;
  GfxRenderer* hintRenderer_ = nullptr;
  const MappedInputManager* hintInput_ = nullptr;
  int16_t back_[4] = {};  // back_button's rect: x, y, width, height (panel pixels)
  std::unique_ptr<freeink::content::Crypto> crypto_;
  struct ShelfOverlap;
  std::unique_ptr<ShelfOverlap> shelfOverlap_;

  // Single outstanding async op. Buffers point into guest memory (valid while
  // the VM is parked). Request strings from the syscall stack are copied.
  Op pending_ = Op::None;
  bool done_ = false;
  bool home_ = false;
  bool backPending_ = false;  // Back stopped a download; the app has not had it yet
  bool unattended_ = false;
  bool pressesStop_ = false;
  bool touched_ = false;
  uint8_t presses_ = 0;
  unsigned long deadline_ = 0;
  int result_ = 0;
  std::string head_, dest_, prompt_;
  const uint8_t* body_ = nullptr;
  uint32_t bodySize_ = 0;
  uint8_t* out_ = nullptr;  // net resp / keygen pub / text buffer
  uint32_t outCap_ = 0;
  uint8_t* priv_ = nullptr;  // keygen private buffer
  uint32_t privCap_ = 0;
  uint32_t bits_ = 0;
  unsigned long wifiStart_ = 0;
  bool wifiFailed_ = false;
  inline static bool wifiStartedBefore_ = false;
  bool wifiOurs_ = false;  // the app brought WiFi up, so it goes down with the app
};

#endif  // CROSSPOINT_DESSEN_APPS
