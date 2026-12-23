#!/usr/bin/env python3
"""Locking and pending-jump rules of the reader that host tests cannot execute."""

import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
READER = (ROOT / "src/activities/reader/EpubReaderActivity.cpp").read_text()


def body(signature):
    start = READER.index(signature)
    return READER[start : READER.index("\n}\n", start)]


class BookmarkReaderGlueTest(unittest.TestCase):
    def test_list_reload_holds_the_render_lock(self):
        load = body("void EpubReaderActivity::loadCachedBookmarks()")
        self.assertLess(load.index("RenderLock lock;"), load.index("BookmarkFile::load"))

    def test_icon_asks_every_entry_so_lookups_do_not_wait_for_later_pages(self):
        flag = body("void EpubReaderActivity::updateBookmarkFlag()")
        self.assertIn("for (const BookmarkEntry& bookmark : cachedBookmarks)", flag)
        self.assertNotIn("any_of", flag)

    def test_toggle_rechecks_the_chapter_after_relocking(self):
        toggle = body("void EpubReaderActivity::addBookmark()")
        relock = toggle.index("toggleLock(std::in_place)")
        self.assertRegex(toggle[relock : toggle.index("Matcher matcher")], r"if \(!section \|\|.*return;")

    def test_toggle_finishes_an_unfinished_chapter_first(self):
        toggle = body("void EpubReaderActivity::addBookmark()")
        self.assertLess(toggle.index("finishLayoutForToggle()"), toggle.index("Matcher matcher"))

    def test_toggle_stores_the_offset_of_the_page_it_stores(self):
        toggle = body("void EpubReaderActivity::addBookmark()")
        self.assertNotIn("currentPageVisibleOffset", toggle)
        self.assertIn("getVisibleTextOffsetForPage(static_cast<uint16_t>(currentPage))", toggle)

    def test_pending_jump_ends_with_a_failed_build_or_another_move(self):
        error = READER[READER.index("const auto showBuildError") :]
        self.assertIn("pendingBookmarkJump.reset();", error[: error.index("  };")])
        self.assertIn("pendingBookmarkJump.reset();", body("void EpubReaderActivity::clearDeferredReposition()"))

    def test_progress_change_rejects_an_invalid_chapter_and_reads_no_xpath(self):
        apply = body("void EpubReaderActivity::applyProgressChange")
        # Every accepted result has a checked chapter, and clippings an offset.
        self.assertRegex(apply, r"!sync\.bookmark && !sync\.hasVisibleTextOffset")
        self.assertNotIn("currentSpineIndex = sync.spineIndex;\n    nextPageNumber = sync.page", apply)
        self.assertNotIn("toCrossPoint", apply)


if __name__ == "__main__":
    unittest.main()
