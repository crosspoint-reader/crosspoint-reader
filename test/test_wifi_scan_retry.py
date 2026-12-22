"""Run with python3 test/test_wifi_scan_retry.py (requires a host C++ compiler)."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
# Compile the production scan start and scan-failure handling without the radio.
source = (ROOT / "src/activities/network/WifiSelectionActivity.cpp").read_text()
methods = "void WifiSelectionActivity::startWifiScan(" + source.split("void WifiSelectionActivity::startWifiScan(", 1)[1]
methods = methods.split("  // Scan complete, process results", 1)[0] + "  ++resultsProcessed;\n}\n"
harness = r"""
#include <cassert>
#include <cstdint>
#include <string>
#include <vector>
#define LOG_DBG(...)
enum { WIFI_SCAN_RUNNING = -1, WIFI_SCAN_FAILED = -2, WIFI_STA = 1 };
unsigned long now = 0;
unsigned long millis() { return now; }
void delay(unsigned long ms) { now += ms; }
struct FakeWiFi {
  int startsRefused = 0;  // scans the radio turns down before it accepts one
  bool stalls = false;    // the scan starts but never finishes
  int scanStarts = 0;
  bool running = false;
  unsigned long startedAt = 0;
  void mode(int) {}
  void disconnect() {}
  int16_t scanNetworks(bool) {
    ++scanStarts;
    if (startsRefused > 0) {
      --startsRefused;
      return WIFI_SCAN_FAILED;
    }
    running = true;
    startedAt = now;
    return WIFI_SCAN_RUNNING;
  }
  // Like the Arduino core: a scan still running after its timeout reports a failure.
  int16_t scanComplete() const {
    if (!running) return WIFI_SCAN_FAILED;
    if (!stalls) return 2;
    return now - startedAt > 60000 ? WIFI_SCAN_FAILED : WIFI_SCAN_RUNNING;
  }
} WiFi;
enum class WifiSelectionState { SCANNING, NETWORK_LIST };
struct WifiNetworkInfo {};
struct ListNav {
  void reset() {}
};
struct WifiSelectionActivity {
  static constexpr uint8_t SCAN_RETRIES = 3;
  static constexpr unsigned long SCAN_RETRY_DELAY_MS = 500;
  static constexpr unsigned long SCAN_REFUSED_WITHIN_MS = 5000;
  uint8_t scanRetriesLeft = 0;
  unsigned long scanRequestedAt = 0;
  WifiSelectionState state = WifiSelectionState::SCANNING;
  std::vector<WifiNetworkInfo> networks;
  std::vector<std::string> networkStatuses;
  std::vector<int> networkRowItems;
  size_t realNetworkCount = 0;
  size_t selectedNetworkIndex = 0;
  bool autoConnecting = false;
  bool manualNetworkListRequested = false;
  ListNav listNav;
  int resultsProcessed = 0;
  void requestUpdate() {}
  void appendHiddenNetworkEntry() { networks.emplace_back(); }
  void rebuildNetworkRowItems() {}
  void startWifiScan(bool autoScan = false);
  void requestScan();
  void processWifiScanResults();
};
""" + methods + r"""
// Polls like the activity loop does until the scan is read or the list is shown.
static WifiSelectionActivity poll(const int startsRefused) {
  WiFi = FakeWiFi{};
  WiFi.startsRefused = startsRefused;
  WifiSelectionActivity activity;
  activity.startWifiScan(true);
  for (int i = 0; i < 1000 && activity.state == WifiSelectionState::SCANNING && !activity.resultsProcessed; ++i) {
    activity.processWifiScanResults();
    now += 10;
  }
  return activity;
}

int main() {
  // A scan that starts at once is read with no second request.
  auto activity = poll(0);
  assert(activity.resultsProcessed == 1 && WiFi.scanStarts == 1);

  // A scan refused after a failed join is asked for again, and auto-connect goes on.
  for (int refused = 1; refused <= 3; ++refused) {
    activity = poll(refused);
    assert(activity.resultsProcessed == 1 && WiFi.scanStarts == refused + 1);
    assert(activity.autoConnecting && activity.state == WifiSelectionState::SCANNING);
  }

  // A radio that never scans still ends on the list, with only the hidden-network entry.
  const unsigned long started = now;
  activity = poll(100);
  assert(activity.resultsProcessed == 0 && WiFi.scanStarts == 4);
  assert(activity.state == WifiSelectionState::NETWORK_LIST && !activity.autoConnecting);
  assert(activity.networks.size() == 1 && now - started < 3000);

  // A scan that ran and timed out is not started again.
  WiFi = FakeWiFi{};
  WiFi.stalls = true;
  WifiSelectionActivity timedOut;
  timedOut.startWifiScan(true);
  timedOut.processWifiScanResults();
  assert(WiFi.running && timedOut.state == WifiSelectionState::SCANNING);
  now += 60001;
  timedOut.processWifiScanResults();
  assert(WiFi.scanStarts == 1 && timedOut.state == WifiSelectionState::NETWORK_LIST);
  assert(timedOut.resultsProcessed == 0 && timedOut.networks.size() == 1);
}
"""

with tempfile.TemporaryDirectory() as tmp:
    src = Path(tmp) / "test.cpp"
    exe = Path(tmp) / "test"
    src.write_text(harness)
    subprocess.run(["c++", "-std=c++17", str(src), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print("Wi-Fi scan retry checks passed")
