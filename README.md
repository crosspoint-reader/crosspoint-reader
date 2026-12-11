# CrossPoint Reader for the Boox Picco

A personal fork of [CrossPoint Reader](https://github.com/crosspoint-reader/crosspoint-reader), the open-source
e-reader firmware, focused on the **Boox Picco** (ESP32-S3, 3.97" 800x480 e-ink, touch). It tracks upstream `develop`
and adds a few things upstream does not have. Everything else works as in CrossPoint; see the upstream
[user guide](USER_GUIDE.md) and the other files in [docs/](docs/).

This is an unofficial fork, built and used on a Picco. Upstream does not support it, so report problems here, not
upstream. Back up the stock firmware before flashing.

Based on upstream 2.1.0. The version shown in Settings > About is `2.1.0-rc+<commit>` for builds from the
release-candidate workflow.

## What is different from upstream

### Lyra Carousel theme

Settings > UI Theme > **Lyra Carousel**. It keeps Lyra's menus and replaces the home-screen cover area:

- the focused book is large and centred, with its title above it and page dots, author and progress below;
- up to two covers on each side taper out to the screen edges;
- the menu is one horizontal row of icons with a label under each;
- tap the focused cover to open it, tap a side cover to bring it to the centre, or swipe left and right;
- the front step buttons are labelled Left/Right on the home screen.

The carousel shows the five most recent books. Covers are generated at a larger size, so the first visit to Home may take
a moment.

### Reader bars: status bar, bottom bar, progress bar (EPUB and FB2)

Each item belongs to exactly one bar, so nothing is crowded. Settings > Reader has **Reader Bars** (the status bar and
the bottom bar) and, as its own entry, **Progress Bar**:

- **Status bar** (always at the top): battery (icon and percentage), clock, and a title (book or chapter). The battery
  sits in the left or right corner, as you choose. The clock has its own setting: hidden, left or right. On the same
  side as the battery, the clock sits beside it on the inner side (battery then clock on the left, clock then battery
  on the right); on the other side it takes that corner. The clock needs a Picco with a working real-time clock; set
  the time under Settings > System > Clock.
- **Bottom bar:** chapter page count in the left corner, book progress percentage in the right corner, and its own
  title setting in the middle.
- **Progress bar:** book or chapter progress, thickness, and which screen edge it sits on (top or bottom), separately
  from the two bars.

The status bar and bottom bar screens show a live preview of that bar. A bar with nothing switched on is hidden and
takes no space, so the page grows to fill it; changing how much space the bars take rebuilds the cached chapters once.
The bookmark icon sits next to the page count, and the auto page turn and Bluetooth messages replace the bottom (or
top) title while they are active. XTC books keep their own Hide/Bottom/Top setting and one combined bar.

### FB2 books

Plain `.fb2` files open in the normal EPUB reader, so fonts, hyphenation, bookmarks, footnotes and progress work as for
EPUB. The file is converted to HTML on the fly:

- **Encodings:** UTF-8, UTF-16, windows-1251, windows-1252, KOI8-R, KOI8-U, ISO-8859-5 and CP866. Files with no
  declaration, or one that says UTF-8 when the bytes are not, are detected from the text.
- **Chapters:** the table of contents comes from the section titles. The book is split into chunks of about 24 KB at
  section starts and each chunk is built on its own, so jumping to a chapter and resuming do not convert the whole book.
  Links across chunks (footnotes) are rewritten to point at the right one.
- **Metadata and cover:** title, author and language are read from the file. The embedded cover is extracted on first
  open. A `<book name>.jpg/png` or `cover.jpg/png` next to the book is used when there is no embedded cover.
- **Title page:** series (name and number) and the annotation are shown before the first chapter.
- **Styling:** centred headings, right-aligned text authors, indented epigraphs, poems and quotes. These use inline
  styles, so they follow the reader's "Embedded Style" setting.

Not supported yet: `.fb2.zip`, pictures inside the text (they are skipped), and genre. The Library list shows the file
name until a book has been opened once.

### Other changes

- Russian translation completed for the strings that were missing.
- Book caches live in `/.crosspoint/epub_<hash>_<size>_<mtime>/` (upstream 2.1.x): replacing a book file outside the
  firmware selects a fresh cache. Use Clear Reading Cache in the reader settings to remove old ones; do not delete
  `/.crosspoint`, which also holds bookmarks, clippings and settings.
- CI and release workflows build **only Picco** (`picco` / `picco-gh_release` / `picco-gh_release_rc`) instead of every
  supported device.
- Host unit tests for the FB2 converter in [test/fb2](test/fb2).

## Getting firmware for the Picco

The easy way is to let GitHub build it:

1. On GitHub, open the **Actions** tab of this repository (enable workflows if asked).
2. Pick **Compile Release Candidate**, click **Run workflow**, choose `develop`, and enter a release name, for example
   `2.1.0-picco`.
3. When the run finishes, download the artifact `crosspoint-<release name>-picco` from the bottom of the run page and
   unzip it. It contains one file, `crosspoint-<release name>-picco.bin`.

Each push to `develop` also runs **CI (build)**, which builds the Picco firmware and runs the lint and unit-test jobs.

## Flashing

1. Open https://crosspointreader.com/#flash-tools in Chrome or Edge and connect the Picco over USB-C.
2. Use the flasher's backup option first and keep the file.
3. Choose **Custom .bin** and select the `.bin` you built. Only flash a file built for the Picco; a file for another
   device can damage it.
4. After the Picco restarts, check Settings > About: it should show the commit your build came from.

To go back to the official firmware, flash the latest official release from the same page.

## Building locally

You need git, Python and [PlatformIO](https://platformio.org/).

```bash
git clone --recursive https://github.com/georgearn/crosspoint-reader-picco
cd crosspoint-reader-picco
pio run -e picco
```

The firmware is written to `.pio/build/picco/firmware.bin`. `pio run -e picco -t upload` flashes over USB-C and writes
only the app partition, so the stock bootloader and recovery partition are kept.

Host unit tests (they need the submodules from `--recursive`):

```bash
cmake -S test -B build/test
cmake --build build/test
ctest --test-dir build/test
```

Run `clang-format` 21 on changed C++ files; CI checks formatting.

## Keeping up with upstream

```bash
git remote add upstream https://github.com/crosspoint-reader/crosspoint-reader
git fetch upstream develop
git merge upstream/develop
```

Files most likely to conflict are the ones this fork changes on purpose: `.github/workflows/release_candidate.yml`,
`ci.yml` and `release.yml` (Picco-only matrices), and `lib/Txt/TxtToHtml.cpp` (the FB2 cache version tag). Keep upstream's
version of each and re-apply the Picco-only matrix or the FB2 tag line. After a merge, run
`python3 scripts/gen_i18n.py` to check that no Russian strings are missing.

## Credits and license

All of the firmware is the work of the CrossPoint Reader contributors; this fork only adds the changes above. It is
released under the same [MIT license](LICENSE). Upstream also publishes a full device list, an installer and the
documentation at https://crosspointreader.com.
