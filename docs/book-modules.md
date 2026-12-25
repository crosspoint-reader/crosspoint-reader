# Book-format modules

A module is a file on the SD card that contains the code to read one book format.
The firmware loads it into PSRAM when a book needs it, and runs it from there.
A format therefore costs almost no flash. The firmware contains the loader and the screens.

| Module | Files | Library |
| --- | --- | --- |
| `markdown.cpm` | `.md` | [MD4C](https://github.com/mity/md4c) |
| `fb2.cpm` | `.fb2` | Expat |
| `mobi.cpm` | `.mobi`, `.azw`, `.azw3`, `.prc` | own code |
| `pdf.cpm` | `.pdf` | [PDFio](https://github.com/michaelrsweet/pdfio), FreeType, zlib, stb_image |

Modules need an ESP32-S3 with PSRAM: Xteink X4 Pro and X4 Classic, Sticky, Waveshare 3.97, Metalio, Paper Mono,
EEGO Reader A4 and Picco. So far they were only run on an emulated X4 Pro, not on a real device.
Other targets, such as the X3 and X4, do not contain the loader: `CROSSPOINT_BOOK_MODULES` in `lib/BookModule/BookModuleSupport.h` is 0 there.

## Installation

Copy the `.cpm` files to `/modules` (or `/.crosspoint/modules`) on the SD card.
Use modules that were built from the same source as the firmware. Without the module, a book shows a message.
Markdown without its module opens as plain text. With it, a Markdown file can have up to 2 MB.

**A module is native code with full access to the device. CrossPoint checks that the file is complete, not who
made it. Only install modules from a source that you trust.** Anyone who can write to the SD card, also through
File Transfer, can replace a module.

## Build

```bash
modules/build.py                  # all modules, to build/modules/esp32s3
modules/build.py pdf              # one module
python3 test/book_modules/test_book_modules.py    # host tests
```

The build uses the ESP32-S3 compiler and ESP-IDF files that PlatformIO installed, and needs the `patch` command.
It downloads the libraries in `modules/deps.json` once and checks their SHA-256.
Sources are in `modules/<name>`; `module.json` lists the source files and libraries.

## How it works

`modules/build.py` links a module at three addresses. A word that differs between the first two needs relocation.
The third link proves that adding the load address to those words is enough; otherwise the build stops.
The `.cpm` file is a header (`CpmFileHeader`), the image, and the list of words.
The loader (`lib/BookModule`) reads it into PSRAM, checks the CRC, adjusts the words and synchronizes the caches.
The ESP32-S3 shows the same PSRAM page on the data bus and on the instruction bus, so the code runs in place.

The interface is `lib/BookModule/BookModuleAbi.h`. Change `CPM_ABI_VERSION` when it changes in an incompatible way.
Change `version` in `module.json` when the output of a module changes, so that cached Markdown, FB2 and MOBI books are
built again. PDF pages are not stored. A PDF's cover and thumbnail stay until the file changes or its cache is cleared.

- A module links to nothing in the firmware. It gets four functions: allocate, release, log, and one that tells it to
  stop.
- Each call runs in a temporary task with a 96 KB stack in PSRAM. The build rejects functions with a stack frame
  larger than 20 KB.
- `malloc()` never returns null in a module. When memory runs out, or a parser gives up, the call ends with an error.
  The firmware then loads the module and the book again for the next call.
- A call may take 60 seconds, the first one, which opens the book, 5 minutes. Long loops must call `cpm::poll()`,
  which ends the call after that.
  Until then the reader does not react to buttons.
- A module leaves 256 KB of the PSRAM to the firmware.
- Modules use the `longjmp()` of ESP-IDF, because a task switch can corrupt the one of newlib.
- Only one module is loaded at a time for a book. Closing the book frees all of its memory.

### Reflowable formats

Markdown, FB2 and MOBI modules present a book as the parts of an EPUB: a spine of XHTML items, a table of contents,
images and style sheets. `ModuleBook` connects them to `Epub`, so the EPUB reader and its cache do the rest.

### PDF

The PDF module draws pages to gray pixels. `PdfReaderActivity` shows them. It has four views: fit width, fit page,
two columns, and the whole page. All but the last cut off the margins.

These PDF features are not supported:

- JPEG 2000 images (a light gray box is shown), JBIG2 with Huffman coding or halftones
- mesh shadings (types 4 to 7) and color-key masks
- text in fonts that are not in the file, for scripts other than Latin, Greek, Cyrillic and Hebrew
- files that need a password, and files with AES-256 encryption
- pages whose drawing commands are larger than about 6 MB, and fax or JBIG2 scans above about 40 megapixels
- links, form fields, search, text selection, bookmarks, clippings, dictionary and progress sync

MOBI files with DRM do not open.

## Add a format

1. Create `modules/<name>` with a `module.json` and a `CpmFormat cpmFormat` (see `modules/sdk/Runtime.h`).
2. Add the file extension to `BOOK_MODULE_FORMATS` in `lib/BookModule/BookModuleSupport.h`.
3. Add a test to `test/book_modules`.
