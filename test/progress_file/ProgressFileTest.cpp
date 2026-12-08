#include <BookProgress.h>
#include <ProgressFile.h>

#include <cstdint>
#include <cstdio>
#include <vector>

int main() {
  const std::vector<uint8_t> original{40, 0, 0, 0};
  const uint8_t next[]{41, 0, 0, 0};
  storage.files["/book/progress.bin"] = original;
  storage.failFinalRename = true;
  if (ProgressFile::writeAtomic("/book", next, sizeof(next))) {
    std::fprintf(stderr, "FAIL: failed replacement reported success\n");
    return 1;
  }
  if (storage.files["/book/progress.bin"] != original) {
    std::fprintf(stderr, "FAIL: failed replacement lost the last committed progress\n");
    return 1;
  }
  storage.failFinalRename = false;
  storage.failClose = true;
  if (ProgressFile::writeAtomic("/book", next, sizeof(next))) {
    std::fprintf(stderr, "FAIL: failed temp close reported success\n");
    return 1;
  }
  if (storage.files["/book/progress.bin"] != original) {
    std::fprintf(stderr, "FAIL: failed temp close replaced the last committed progress\n");
    return 1;
  }
  storage.files.clear();
  storage.files["/book/progress.bin.bak"] = original;
  HalFile xtcReaderFile;
  uint8_t xtcBytes[4]{};
  if (!ProgressFile::openForRead("XTC", "/book", xtcReaderFile) || xtcReaderFile.read(xtcBytes, 4) != 4 ||
      xtcBytes[0] != 40) {
    std::fprintf(stderr, "FAIL: XTC reader could not open the committed backup\n");
    return 1;
  }
  xtcReaderFile.close();
  if (loadBookProgress("book.xtc") != 40) {
    std::fprintf(stderr, "FAIL: home could not read the XTC backup after interruption\n");
    return 1;
  }
  storage.files["/book/progress.bin"] = {60, 0, 0, 0};
  if (loadBookProgress("book.xtc") != 40) {
    std::fprintf(stderr, "FAIL: home did not prefer the last committed XTC backup\n");
    return 1;
  }
  storage.files["/book/progress.bin.bak"] = {2, 0, 0, 0, 10, 0};
  storage.files.erase("/book/progress.bin");
  HalFile epubReaderFile;
  uint8_t epubBytes[10]{};
  if (!ProgressFile::openForRead("ERS", "/book", epubReaderFile) || epubReaderFile.read(epubBytes, 10) != 6 ||
      epubBytes[0] != 2) {
    std::fprintf(stderr, "FAIL: EPUB reader could not open the committed backup\n");
    return 1;
  }
  epubReaderFile.close();
  if (loadBookProgress("book.epub") != 20) {
    std::fprintf(stderr, "FAIL: home could not read the EPUB backup after interruption\n");
    return 1;
  }
  storage.files["/book/progress.bin.bak"] = {2, 0, 0, 0, 10, 0, 42, 0, 0, 0};
  if (loadBookProgress("book.epub") != 20) {
    std::fprintf(stderr, "FAIL: home could not read 10-byte EPUB progress from backup\n");
    return 1;
  }
  storage.files["/book/progress.bin"] = {4, 0, 0, 0, 10, 0};
  storage.failBackupOpen = true;
  if (loadBookProgress("book.epub") != -1) {
    std::fprintf(stderr, "FAIL: unreadable backup was silently replaced by an uncommitted file\n");
    return 1;
  }

  const auto checkFailure = [&](bool FakeStorage::* flag) {
    storage = FakeStorage{};
    storage.files["/book/progress.bin"] = original;
    storage.*flag = true;
    return !ProgressFile::writeAtomic("/book", next, sizeof(next)) && loadBookProgress("book.xtc") == 40;
  };
  for (auto flag : {&FakeStorage::failOpenWrite, &FakeStorage::shortWrite, &FakeStorage::failClose,
                    &FakeStorage::failBackupRename, &FakeStorage::failFinalRename, &FakeStorage::failBackupRemove}) {
    if (!checkFailure(flag)) {
      std::fprintf(stderr, "FAIL: write failure did not preserve recoverable progress\n");
      return 1;
    }
  }
  storage = FakeStorage{};
  storage.files["/book/progress.bin"] = original;
  storage.failFinalRename = true;
  storage.failRestore = true;
  if (ProgressFile::writeAtomic("/book", next, sizeof(next)) || loadBookProgress("book.xtc") != 40) {
    std::fprintf(stderr, "FAIL: failed restore did not leave the backup readable\n");
    return 1;
  }
  storage = FakeStorage{};
  if (!ProgressFile::writeAtomic("/book", next, sizeof(next)) || loadBookProgress("book.xtc") != 41) {
    std::fprintf(stderr, "FAIL: initial progress write was not readable\n");
    return 1;
  }
  storage.files["/book/progress.bin.bak"] = original;
  const uint8_t newer[]{42, 0, 0, 0};
  if (!ProgressFile::writeAtomic("/book", newer, sizeof(newer)) || loadBookProgress("book.xtc") != 42 ||
      storage.files.count("/book/progress.bin.bak") != 0) {
    std::fprintf(stderr, "FAIL: subsequent write did not recover and replace the committed backup\n");
    return 1;
  }
  return 0;
}
