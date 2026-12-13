#!/usr/bin/env python3
"""Check RowWindow serves rows byte-identically to unbuffered reads (host only)."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[4]
code = r'''
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

#include "GfxRenderer/RowWindow.h"

// A fake file: pattern-filled, optionally serving short reads.
struct FakeFile {
  std::vector<uint8_t> data;
  size_t pos = 0;
  size_t maxChunk = static_cast<size_t>(-1);

  explicit FakeFile(size_t size) : data(size) {
    for (size_t i = 0; i < size; ++i) data[i] = static_cast<uint8_t>((i * 31 + 7) & 0xFF);
  }
  int read(uint8_t* dst, size_t want) {
    const size_t n = std::min(std::min(want, maxChunk), data.size() - pos);
    memcpy(dst, data.data() + pos, n);
    pos += n;
    return static_cast<int>(n);
  }
  void seek(size_t p) { pos = p; }
};

// Rows served through the window must equal the file's bytes, and the
// window must report end-of-data exactly when an unbuffered read of the
// next row would come up short.
void checkGeometry(size_t rowBytes, size_t totalBytes, size_t maxChunk, const char* label) {
  printf("checking %s ... ", label);
  fflush(stdout);
  FakeFile file(totalBytes);
  file.maxChunk = maxChunk;
  RowWindow win;
  const size_t window = rowBytes * 128 < 8192 ? rowBytes * 128 : 8192;
  assert(win.allocate(rowBytes > window ? rowBytes : window));

  std::vector<uint8_t> row(rowBytes);
  size_t served = 0;
  while (win.serveRow(row.data(), rowBytes,
                      [&file](uint8_t* dst, size_t want) { return file.read(dst, want); })) {
    assert(memcmp(row.data(), file.data.data() + served * rowBytes, rowBytes) == 0);
    ++served;
  }
  assert(served == totalBytes / rowBytes);
  assert(totalBytes % rowBytes != 0 || file.pos == totalBytes);
  printf("ok (%zu rows)\n", served);
  fflush(stdout);
}

int main() {
  // The Plus cover geometry: rowBytes divides the window exactly.
  checkGeometry(32, 32 * 200, static_cast<size_t>(-1), "32B rows, exact-divide window");
  // Geometries where the window cap is NOT a whole number of rows: the
  // refill must keep the fetched-but-unconsumed tail bytes.
  checkGeometry(152, 152 * 60, static_cast<size_t>(-1), "152B rows, tail on refill");
  checkGeometry(300, 300 * 40, static_cast<size_t>(-1), "300B rows, tail on refill");
  checkGeometry(61, 61 * 200, static_cast<size_t>(-1), "61B rows, tail on refill");
  // Short reads mid-stream (smaller than the window) must lose nothing.
  checkGeometry(152, 152 * 60, 1000, "152B rows, 1000B short reads");
  checkGeometry(29, 29 * 300, 512, "29B rows, 512B short reads");
  // End of data: a partial trailing row fails the read; full rows succeed.
  checkGeometry(152, 152 * 20 + 37, static_cast<size_t>(-1), "152B rows, partial tail row");
  // invalidate(): after a seek, the next rows come from the new position.
  {
    printf("checking invalidate-after-seek ... ");
    fflush(stdout);
    FakeFile file(8192);
    RowWindow win;
    assert(win.allocate(4096));
    std::vector<uint8_t> row(32);
    auto reader = [&file](uint8_t* dst, size_t want) { return file.read(dst, want); };
    for (int i = 0; i < 60; ++i) assert(win.serveRow(row.data(), 32, reader));
    // 60*32 = 1920 bytes consumed, 2176 still buffered; a seek moves the file.
    file.seek(8000);
    win.invalidate();
    for (int i = 0; i < 6; ++i) {
      assert(win.serveRow(row.data(), 32, reader));
      assert(memcmp(row.data(), file.data.data() + 8000 + i * 32, 32) == 0);
    }
    printf("ok\n");
  }
  puts("RowWindow: rows byte-identical to unbuffered reads, tails and seeks intact");
  return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='row-window-') as tmp:
    p = Path(tmp)
    (p / 'test.cpp').write_text(code)
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    f'-I{root}/lib', str(p / 'test.cpp'), '-o', str(p / 'test')], check=True)
    subprocess.run([str(p / 'test')], check=True)
