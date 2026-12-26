"""Background dessen runs: presses go to the screen behind, requests end, the reader repaints."""

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1] / "src/activities"
MANAGER = (ROOT / "ActivityManager.cpp").read_text(encoding="utf-8")
APP = (ROOT / "plugins/DessenAppActivity.cpp").read_text(encoding="utf-8")
SERVICES = (ROOT / "plugins/CrosspointServices.cpp").read_text(encoding="utf-8")
READER = (ROOT / "reader/EpubReaderActivity.cpp").read_text(encoding="utf-8")
BROWSER = (ROOT / "home/FileBrowserActivity.cpp").read_text(encoding="utf-8")
MAIN = (ROOT.parent / "main.cpp").read_text(encoding="utf-8")


def body(source, start, end):
    return source.split(start, 1)[1].split(end, 1)[0]


class BackgroundRunTests(unittest.TestCase):
    def test_a_press_read_by_a_request_ends_the_run(self):
        loop = body(APP, "void DessenAppActivity::loopInBackground() {", "\n}\n")
        check = loop.index("endBackground(End::Interrupted);")
        for take in ("services->takePresses()", "services->takeHome()", "services->takeBack()",
                     "services->takeTouched()"):
            self.assertLess(loop.index(take), check, take)
        self.assertIn("leaveApp(home);", loop)

    def test_a_press_during_the_last_request_is_not_dropped(self):
        # Checked after the work and before any way out of the run: timeout, done or Waiting.
        loop = body(APP, "void DessenAppActivity::loopInBackground() {", "\n}\n")
        pending = loop.index("if (keys.pending() || services->inputPending()) return;")
        self.assertLess(loop.index("services->serviceAsyncWork()"), pending)
        self.assertLess(pending, loop.index("if (state == dessen::State::Waiting) {"))
        self.assertLess(pending, loop.index("const bool late ="))

    def test_requests_nobody_watches_have_a_deadline(self):
        self.assertIn("services->setUnattended(start + limitMs + REQUEST_GRACE_MS, /*pressesStop=*/false);", APP)
        self.assertIn("services->setUnattended(backgroundStart + LIMIT_MS + REQUEST_GRACE_MS, /*pressesStop=*/true);",
                      APP)
        stop = body(SERVICES, "bool CrosspointServices::requestStop(const bool backStops) {", "\n}\n")
        self.assertRegex(stop, r"if \(unattended_ && static_cast<long>\(millis\(\) - deadline_\) >= 0\) \{")
        # Both kinds of request ask it.
        self.assertIn("[this] { return requestStop(false); });", SERVICES)
        self.assertIn("return cancel = cancel || requestStop(true);", SERVICES)

    def test_the_reader_s_own_run_is_not_retried_here(self):
        note = body(MANAGER, "bool ActivityManager::noteBackgroundAppEnd(", "\n}\n")
        own = note.index("stackActivities.back()->isReaderActivity()) return true;")
        self.assertLess(note.index("std::exchange(runningApp, {})"), own)
        self.assertLess(own, note.index("backgroundApp = ran;"))

    def test_reader_reopen_keeps_exit_progress_and_repaints_after_a_popup(self):
        reopen = body(READER, "pageOnPanel = true;  // until a popup", "requestUpdate();\n      });")
        self.assertLess(reopen.index("loaded = loadBook();"), reopen.index("closedForApp = false;"))
        self.assertLess(reopen.index("if (!loaded) {"), reopen.index("closedForApp = false;"))
        # A failed reopen keeps closedForApp: exit progress is the place saved on the way out.
        failure = reopen[reopen.index("if (!loaded) {"):]
        failure = failure[:failure.index("\n        }\n")]
        self.assertNotIn("closedForApp = ", failure)
        self.assertIn("const bool covered = !pageOnPanel || (ended && ended->pageCovered);", reopen)
        # Every popup that can go up while the book reopens or a chapter is rebuilt.
        # (The one inside a full build's callback follows one that cleared it already.)
        drawn = len(re.findall(r"\n\s*GUI\.drawPopup\(renderer, tr\(STR_INDEXING\)\);", READER))
        cleared = re.findall(r"GUI\.drawPopup\(renderer, tr\(STR_INDEXING\)\);\n(?:.*\n){0,2}?\s*pageOnPanel = false;", READER)
        self.assertEqual(len(cleared), drawn)

    def test_reopen_on_another_page_reaches_the_panel(self):
        # The saved page is what the panel shows; a text offset, a deferred
        # reposition or a clamp that moves off it clears pageOnPanel before the page draws.
        reset = "if (pageOnPanel && section->currentPage != nextPageNumber) pageOnPanel = false;"
        at = READER.index(reset)
        moves = [READER.index("section->currentPage = *offsetPage;"),
                 READER.index("section->currentPage = section->pageCount - 1;"),
                 READER.index("  applyDeferredReposition();\n")]
        for move in moves:
            self.assertLess(move, at)
        self.assertLess(at, READER.index("renderContents(std::move(p)", at))

    def test_a_waiting_launch_runs_only_while_the_manifest_grants_it(self):
        # Checked as it would start: a plugin update while it waited can take the grant away.
        run = body(MANAGER, "bool ActivityManager::runBackgroundApp() {", "\n}\n")
        self.assertLess(run.index("!backgroundApp.granted()"), run.index("makeUniqueNoThrow<DessenAppActivity>"))
        self.assertIn("if (!event.retry.granted()) return false;", READER)

    def test_an_app_event_is_queued_once_the_run_can_start(self):
        # Picked first, queued only after the app is allocated and the place saved.
        behind = body(READER, "bool EpubReaderActivity::runBehindPage(", "startActivityForResult(")
        ready = behind.index("if (!section || !savePlaceForApp()) {")
        self.assertLess(behind.index("makeUniqueNoThrow<DessenAppActivity>"), ready)
        for queue in ("event.retry.requeue()", "pluginevents::appForOpening(", "pluginevents::appForProgress("):
            self.assertLess(ready, behind.index(queue), queue)
        self.assertLess(behind.index("pluginevents::appForProgress("), behind.index("if (launch.app != app) {"))
        self.assertLess(behind.index("if (launch.app != app) {"), behind.index("closeBookForApp();"))
        sync = body(READER, "bool EpubReaderActivity::runSyncApp(", "\n}\n")
        self.assertLess(sync.index("makeUniqueNoThrow<DessenAppActivity>"), sync.index("if (!savePlaceForApp()) {"))
        self.assertLess(sync.index("if (!savePlaceForApp()) {"), sync.index("pluginevents::appForSync("))
        self.assertLess(sync.index("pluginevents::appForSync("), sync.index("leavingForApp = true;"))
        # The callers only ask which app; KOReader keeps Sync Progress when none.
        reading = body(READER, "bool EpubReaderActivity::syncWhileReading() {", "\n}\n")
        launch = body(READER, "bool EpubReaderActivity::launchKOReaderSync() {", "\n}\n")
        for caller in (reading, launch):
            self.assertIn("pluginevents::callerApp(", caller)
            self.assertNotIn("pluginevents::appFor", caller)
            self.assertNotIn(".requeue()", caller)
        self.assertIn("if (!app.empty()) return runSyncApp(app);", launch)

    def test_progress_is_checked_per_handler_on_each_new_page(self):
        # Each page, not only chapter starts: a 10-point handler must see its mark mid-chapter.
        reading = body(READER, "bool EpubReaderActivity::syncWhileReading() {", "\n}\n")
        self.assertIn(
            "if (!pluginevents::progressDue(currentSpineIndex, section->currentPage, getProgressBasisPoints())) "
            "return false;", reading)
        self.assertNotIn("readingMark", READER)

    def test_an_opening_survives_the_loan_time_reboot(self):
        # The first load failed, so "reader.opening" never ran: the reboot carries it.
        sync = body(READER, "void EpubReaderActivity::beginLoanTimeSync() {", "\n}\n")
        self.assertIn("silentRestartToReader(openingPending);", sync)
        self.assertIn(
            'silentRestartTo(SILENT_REBOOT_TARGET_READER, "reader", opening ? SILENT_REBOOT_READER_OPENING : 0);',
            MAIN)
        # Read before the RTC payload is cleared, once per boot.
        setup = body(MAIN, "const bool isSilentReboot =", "gpio.begin();")
        self.assertLess(setup.index("silentRebootPayload & SILENT_REBOOT_READER_OPENING"),
                        setup.index("silentRebootPayload = 0;"))
        self.assertRegex(MAIN, r"if \(readerOpening\)\s*activityManager\.goToReader\(APP_STATE\.openEpubPath\);"
                               r"\s*else\s*activityManager\.returnToReader\(APP_STATE\.openEpubPath\);")
        # Reopens after an app run are come back to.
        self.assertIn("silentRestartToReader();  // returns only on the way into sleep", APP)

    def test_file_browser_follows_the_restored_entry(self):
        after = body(BROWSER, "void FileBrowserActivity::afterBackgroundApp() {", "\n}\n")
        self.assertLess(after.index("nav.selected = static_cast<int>(findEntry(entry));"),
                        after.index("nav.follow(listCount());"))


if __name__ == "__main__":
    unittest.main()
