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

Modules need an ESP32-S3 or ESP32-S31 with PSRAM.

- ESP32-S3: Xteink X4 Pro and X4 Classic, Sticky, Waveshare 3.97, Metalio E-Ink4, Paper Mono, EEGO Reader A4, Picco,
  LilyGo T5 S3 and M5Stack PaperS3. An earlier version was tested on an EEGO Reader A4 (PDF only). All formats, and
  zoom, links and bookmarks in a PDF, were tested on an emulated X4 Pro. The others are not tested.
- ESP32-S31: Metalio E-Ink4-Plus. PDF was tested on the device; the other modules have only run in an emulator.

Other targets, such as the X3, X4, M5Paper v1.1 and OnePage, do not contain the loader: `CROSSPOINT_BOOK_MODULES` in `lib/BookModule/BookModuleSupport.h` is 0 there.

## Installation

Copy the `.cpm` files to `/modules` (or `/.crosspoint/modules`) on the SD card.
Use modules with the same interface version as the firmware, and for the chip of the reader. The files have the
same names for every chip; the firmware does not load one for another chip. Without the module, or
with an outdated one, a book does not open and a message says why. Only Markdown differs: without its module it opens
as plain text. With the module, a Markdown file can have up to 2 MB. The library does not list files in `/modules`.

**A module is native code with full access to the device. CrossPoint checks that the file is complete, not who
made it. Only install modules from a source that you trust.** Anyone who can write to the SD card, also through
File Transfer, can replace a module.

## How it works

The modules have their own repository, `crosspoint-format-modules`, with the build script, the tests and the notices of
the libraries. The firmware does not contain any code of a module.

The loader (`ModuleImage` in `lib/BookModule`) reads the `.cpm` file into PSRAM and checks its version, chip and CRC.
The file has a list of the 32-bit values that depend on the load address. The loader adjusts them and synchronizes the
caches.

The interface is `lib/BookModule/BookModuleAbi.h`. The modules have a copy of this file: always change both together.
Change `CPM_ABI_VERSION` when it changes in an incompatible way.

- Each call runs in a temporary task with a 96 KB stack in PSRAM.
- When memory runs out, or a parser gives up, the call ends with an error. The firmware then loads the module and the
  book again for the next call.
- A call may take 60 seconds, the first one, which opens the book, 5 minutes. After that the firmware asks the module to
  stop. Until then the reader does not react to buttons.
- A module leaves 256 KB of the PSRAM to the firmware.
- Only one module is loaded at a time for a book. Closing the book frees all of its memory.

### Reflowable formats

Markdown, FB2 and MOBI modules present a book as the parts of an EPUB: a spine of XHTML items, a table of contents,
images and style sheets. `ModuleBook` connects them to `Epub`, so the EPUB reader and its cache do the rest.

### PDF

The PDF module draws pages to gray pixels. `PdfReaderActivity` shows them. It has four views: fit width, fit page,
two columns, and the whole page. All but the last cut off the margins. Two fingers zoom from there; a zoom is kept on
the next pages until a view is chosen or the book is closed. Taps on links to other pages come from the module's `findLink`. Bookmarks use the same file format
as EPUB books, with the page number as the text offset. They mark pages, because the firmware never sees the text.

These PDF features are not supported:

- JPEG 2000 images (a gray box is shown), JBIG2 with Huffman coding or halftones
- mesh shadings (types 4 to 7) and color-key masks
- text in fonts that are not in the file, for scripts other than Latin, Greek, Cyrillic and Hebrew
- files that need a password, and files with AES-256 encryption
- pages whose drawing commands are larger than about 6 MB, and fax or JBIG2 scans above about 40 megapixels
- links to web pages, form fields, search, text selection, clippings, dictionary and progress sync

MOBI files with DRM do not open.

## Add a format

1. Add the module to the module repository. Its README describes how.
2. Add the file extension to `BOOK_MODULE_FORMATS` in `lib/BookModule/BookModuleSupport.h`.
