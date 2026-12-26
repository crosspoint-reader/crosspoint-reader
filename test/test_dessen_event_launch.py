"""Event-launched dessen apps: Home's memory, the frame it leaves, Wi-Fi it owns, downloads."""

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1] / "src/activities"
MANAGER = (ROOT / "ActivityManager.cpp").read_text(encoding="utf-8")
APP = (ROOT / "plugins/DessenAppActivity.cpp").read_text(encoding="utf-8")
SERVICES = (ROOT / "plugins/CrosspointServices.cpp").read_text(encoding="utf-8")
SERVICES_H = (ROOT / "plugins/CrosspointServices.h").read_text(encoding="utf-8")
APP_H = (ROOT / "plugins/DessenAppActivity.h").read_text(encoding="utf-8")
ACTIVITY_H = (ROOT / "Activity.h").read_text(encoding="utf-8")
MAIN = (ROOT.parent / "main.cpp").read_text(encoding="utf-8")


def body(source, start, end):
    return source.split(start, 1)[1].split(end, 1)[0]


class EventLaunchTests(unittest.TestCase):
    def test_app_takes_homes_place(self):
        launch = body(MANAGER, "pluginevents::takePendingLaunch()", 'LOG_ERR("DSN", "OOM: event-launch app")')
        self.assertRegex(
            launch,
            r"if \(currentActivity && currentActivity->isHomeScreen\(\) && stackActivities\.empty\(\)\)\s*"
            r"replaceActivity\(std::move\(app\)\);\s*else\s*pushActivity\(std::move\(app\)\);",
        )

    def test_only_a_home_launcher_is_the_home_screen(self):
        # Home is the home screen; any other screen only when it says so.
        self.assertIn("virtual bool isHomeScreen() const { return isHomeActivity(); }", ACTIVITY_H)
        self.assertIn("virtual bool isHomeActivity() const { return false; }", ACTIVITY_H)
        # A dessen app is the home screen only as a home launcher.
        self.assertIn("bool isHomeScreen() const override { return homeLauncher; }", APP_H)
        self.assertIn("bool homeLauncher = false", APP_H)

    def test_sleep_keeps_the_apps_wifi_for_sync_on_sleep(self):
        # prepareForSleep() hands the radio to sleep, so the app's teardown under the
        # sleep screen leaves the connection to Sync On Sleep.
        self.assertIn("void prepareForSleep() override;", APP_H)
        prepare = body(APP, "void DessenAppActivity::prepareForSleep() {", "\n}\n")
        self.assertIn("if (services) services->handWifiToSleep();", prepare)
        self.assertIn("void handWifiToSleep() { wifiOurs_ = false; }", SERVICES_H)
        # Order in enterDeepSleep(): hand over, sleep screen, sync, then the radio goes off.
        sleep = body(MAIN, "void enterDeepSleep(bool fromTimeout", "\n}\n")
        deliver = body(MAIN, "static void deliverSleepPluginEvents(", "\n}\n")
        self.assertIn("activityManager.prepareForSleep();", deliver)
        steps = [
            "deliverSleepPluginEvents(",
            "activityManager.goToSleep(",
            "syncBookOnSleep(",
            "WiFi.mode(WIFI_OFF);",
        ]
        at = [sleep.index(step) for step in steps]
        self.assertEqual(at, sorted(at))

    def test_replaced_launcher_frees_its_frame(self):
        # A launcher replaced by an event launch never runs leaveApp(): onExit()
        # gives the stored frame back. The manager already holds the RenderLock.
        exit_ = body(APP, "void DessenAppActivity::onExit() {", "\n}\n")
        self.assertRegex(exit_, r"if \(frameStored\) \{\s*renderer\.discardStoredBwBuffer\(\);\s*frameStored = false;")
        self.assertNotIn("RenderLock", exit_)
        self.assertIn("Activity::onExit();", exit_)

    def test_only_a_radio_the_app_turned_on_goes_off(self):
        start = body(SERVICES, "case Op::WifiStart: {", "case Op::WifiConnecting:")
        connected = start.index("WiFi.status() == WL_CONNECTED")
        was_off = start.index("const bool radioWasOff = WiFi.getMode() == WIFI_MODE_NULL;")
        mode = start.index("WiFi.mode(WIFI_STA)")
        self.assertLess(connected, was_off)
        self.assertLess(was_off, mode)  # read before the app turns it on
        # Already the app's from an earlier join, or off until now; never claimed otherwise.
        self.assertIn("wifiOurs_ = wifiOurs_ || radioWasOff;", start)
        self.assertNotIn("wifiOurs_ = true", SERVICES)
        teardown = body(SERVICES, "CrosspointServices::~CrosspointServices() {", "\n}\n")
        self.assertRegex(teardown, r"if \(!wifiOurs_\) return;\s*WiFi\.disconnect\(true\);\s*WiFi\.mode\(WIFI_OFF\);")

    def test_download_makes_its_folder_and_shows_in_the_library(self):
        fetch = body(SERVICES, "case Op::Fetch", "case Op::Keygen")
        self.assertLess(fetch.index("Storage.ensureDirectoryExists"), fetch.index("HttpDownloader::downloadToFile"))
        # Only a whole download of a book file marks the Library out of date.
        self.assertRegex(
            fetch,
            r"if \(error == HttpDownloader::OK && library::isLibraryBookFile\(dest_\)\) library::markLibraryIndexDirty\(\);",
        )
        self.assertEqual(len(re.findall(r"markLibraryIndexDirty", fetch)), 1)


if __name__ == "__main__":
    unittest.main()
