# SD Card Fonts

The built-in fonts work without files on the SD card. For another typeface or
script, install one `.inkfont` per family. The reader draws the outlines at
every whole size from 8 to 22 pt. The file can include regular, bold, italic
and bold italic faces. Devices with external RAM can also use TTF, OTF and TTC.

**Upgrading from bitmap fonts** — This firmware ignores `.cpfont` files.
Download the family again through **Manage Fonts** or convert the original
font. Renaming a bitmap file will not convert it. Your existing files stay on
the card until you remove them.

Use the reader’s **Text** panel to change size. Swipe or use the navigation
buttons to reach other sizes, then tap the size or press Select.

The font releases include a `LICENSE` file with the original font notices.
If you distribute font copies, keep the applicable notices with those copies.
The source notices are in [licenses/fonts.txt](../licenses/fonts.txt).

## Installing Fonts

There are three ways to install converted fonts. On devices with external RAM,
you can copy TTF, OTF, and TTC files to the SD card. You can also upload TTF and
OTF files through File Transfer.

### Option 1: Download from device (recommended)

1. Connect your CrossPoint reader to Wi-Fi
2. Go to **Settings > Reader > Manage Fonts**
3. Browse available font families and tap to download
4. Downloaded fonts appear immediately in **Settings > Reader > Text Settings > Font**

### Option 2: Upload via web browser

1. Start **File Transfer** and connect through **Join Network** or **Create Hotspot**
2. Open the web interface URL shown on the reader
3. Navigate to the **Fonts** tab
4. Choose one `.inkfont` file. On devices with external RAM you can also select the `.ttf` or `.otf` files of one family.

### Option 3: Manual SD card copy

1. Get an `.inkfont` file from the [font catalog](https://github.com/crosspoint-reader/crosspoint-fonts/releases/tag/sd-fonts-m1-ink3) or convert your own.
2. Put the file in a folder with the same name and case. Use the lowercase extension `.inkfont`. For example, install `Libron.inkfont` at `/.fonts/Libron/Libron.inkfont`.
3. Insert the card, start the reader and open **Settings > Reader > Text Settings > Font**.

Both `/.fonts/` and `/fonts/` are scanned. The hidden folder wins when both
contain the same family. A matching `.inkfont` takes precedence over TTF, OTF
and TTC files in the same folder. Keep different versions in separate folders.

### Regional collections

The SDK can add regional Han drawings to a family. When a book has no language
tag, the reader uses the file’s default form. Japanese and Korean tags select
the Japanese form. Chinese tags can select Traditional or Simplified forms by
script or region. Cantonese defaults to Traditional. Other tags default to
Simplified. In Chinese books, the reader gives each curly double quote a
full character cell when the regional family includes these marks.
The Han-only file has no Latin face. Use a combined family for
mixed text.

For the full collection, copy the file to
`/.fonts/FreeInkSerif/FreeInkSerif.inkfont` and choose **FreeInkSerif**.
This download covers the basic Han block, modern Hangul syllables and ten
Indic scripts. The built-in **FreeInk Serif** is a separate choice.
Keep the card inserted.
The reader fetches outlines for the current page and reuses the same indexes
at every size.

On devices with external RAM, the reader copies the indexes there. On X3 and
X4, it copies the indexes to the existing `spiffs` flash partition on first
use. FreeInk Han uses one index, FreeInk Sans uses two and the full FreeInk
Serif uses five (466,107 bytes before rounding each to a 4 KiB boundary).
The cache uses one 4 KiB sector for its directory and recycles idle tables
when it runs out of space. Layout tables load when a script needs them.
If a copy fails, check the file and card, restart the reader and select
the family again. The reader waits for a font rescan before retrying.
See [SD card font formats](./file-formats.md#inkfont-families).

### Direct TTF/OTF/TTC fonts

If CrossPoint enables external RAM on your device, copy a `.ttf`, `.otf`, or
`.ttc` file directly into `/fonts/` or `/.fonts/`. The filename without its
extension becomes the family name. For example, `/fonts/Bookerly.ttf` appears as
`Bookerly` in **Settings > Reader > Text Settings > Font**.

For a family with separate styles, put its files in one subfolder. The folder
name becomes the family name. For example:

    /fonts/Bookerly/Bookerly-Regular.ttf
    /fonts/Bookerly/Bookerly-Bold.ttf
    /fonts/Bookerly/Bookerly-Italic.ttf
    /fonts/Bookerly/Bookerly-BoldItalic.ttf

The reader selects regular, bold, italic and bold italic faces from the files.
With one regular file the reader can derive missing styles.

**Manage Fonts** shows a direct font family as installed when its name matches a
downloadable family. It does not offer to update it with converted files, or to
delete a loose font file.

Direct fonts offer every whole point size from 8 pt up to a device-dependent
maximum. The maximum is 22 pt at the standard UI scale and increases on boards
with a larger UI scale.

On devices with external RAM, the **Fonts** tab in File Transfer accepts `.ttf`
and `.otf` uploads as well as converted fonts. To remove a loose font file, delete
that file from the SD card. The Fonts page can delete families stored in subfolders.

## Menu Fonts

Choose a font under **Settings > Display > UI Font**, below **UI Theme**.
An installed `.inkfont` supplies the menu sizes from the same file. On devices
with external RAM, installed TTF, OTF and TTC families also appear in the picker.

The selected font is used for menus, library titles, and other interface text.
The reader uses the built-in font for any characters missing from the selected
font. If neither font covers a character, the reader skips it. USB Drive uses
built-in fonts. File Transfer switches to built-in fonts when the web server starts.

The standard firmware includes **FreeInk Sans** (the default) and **FreeInk Serif**.
You can choose either one for menus and a different one for books. Both draw
letters at the requested size and reuse the results in RAM. Neither requires
files on the card.

FreeInk Serif includes Latin letters and accents, digits, common punctuation
and ligatures. Books can use regular, bold, italic and bold italic. The two
families use the same spacing in books, so changing the family at the same
size keeps line breaks in place. Black and white menus adjust the spacing
for each face. Characters outside the Serif set use the existing Sans
drawings, including Chinese, Japanese and Korean.

## Non-Latin Scripts Fallback in the User Interface

The built-in UI font covers all 11,172 modern Korean syllables and over
10,300 Han characters, including common written Cantonese. It also covers
kana, Bopomofo, Korean jamo and punctuation. Indic scripts and other Han
characters can show as
a box or `�` in titles and file names, even when an SD card font draws them in
the book text.

When **UI Font** is set to either built-in family, CrossPoint can reuse the font you
selected for reading. If a title contains a character the built-in font
cannot draw, CrossPoint can use your SD card font for the whole title.
Chinese, Japanese and Korean titles also use the SD card font when it has every
character in the title, including Latin letters and digits.

The reader matches the menu size for each title. The SD family must cover a
script the reader probes for fallback. See `kFallbackProbes` in
`src/SdCardFontSystem.cpp` and the probes in `indic::SCRIPTS`. Include Latin
letters and digits for mixed titles such as `हिन्दी Vol.1`. Add a Latin
fallback during conversion if the source font lacks them.

If the active reader font is built in, no SD font is available for this fallback.

## Indic scripts

Indic scripts use vowel reordering, marks and conjuncts such as क्ष, ক্ষ and ஸ்ரீ.
CrossPoint uses the font's shaping tables with its OpenType shaper in `lib/OtShaper`.
The following families include both shaping tables and Latin letters.

| Script | Languages (examples) | Preset | Download families |
|---|---|---|---|
| Devanagari | Hindi, Marathi, Nepali, Sanskrit, Konkani | `devanagari` | `NotoSansDevanagari`, `NotoSerifDevanagari` |
| Bengali | Bengali (Bangla), Assamese, Manipuri | `bengali` | `NotoSansBengali`, `NotoSerifBengali` |
| Gurmukhi | Punjabi | `gurmukhi` | `NotoSansGurmukhi`, `NotoSerifGurmukhi` |
| Gujarati | Gujarati | `gujarati` | `NotoSansGujarati`, `NotoSerifGujarati` |
| Odia | Odia (Oriya) | `oriya` | `NotoSansOriya`, `NotoSerifOriya` |
| Tamil | Tamil | `tamil` | `NotoSansTamil`, `NotoSerifTamil` |
| Telugu | Telugu | `telugu` | `NotoSansTelugu`, `NotoSerifTelugu` |
| Kannada | Kannada, Tulu | `kannada` | `NotoSansKannada`, `NotoSerifKannada` |
| Malayalam | Malayalam | `malayalam` | `NotoSansMalayalam`, `NotoSerifMalayalam` |
| Sinhala | Sinhala | `sinhala` | `NotoSansSinhala`, `NotoSerifSinhala` |

- **Fonts.** The families above are on the font download page and already
  carry shaping data and Latin letters. Select one under
  **Settings > Reader > Text Settings > Font**.
- **Language.** Text is shaped in the book's language (its `dc:language`), so
  fonts that draw a script differently per language get it right: Marathi and
  Nepali use their own Devanagari letterforms and digits.
- **Your own `.inkfont`.** Convert with the script's preset and a Latin fallback, as shown under
  [Outline fonts](#outline-fonts-inkfont). All sizes are included.
  To cover several scripts in one source, combine presets such as
  `--intervals devanagari,bengali,latin-ext`. The `--no-shaping` option
  omits shaping tables.
- **Direct TTF/OTF/TTC fonts** (devices with external RAM) shape straight from
  the font file.
- **Fonts without shaping data** still get their vowel signs in the right
  order, but conjuncts show a visible virama (प्‌र, প্‌র).

The reader caches shaping tables in internal flash on smaller devices. The
128 KiB limit applies to each table set. A first chapter layout can take
longer while the reader shapes the words. Reopening the cached chapter reuses
that layout. If a chapter was laid out under memory pressure and some words
remain unshaped, use **Delete Book Cache** and reopen it.

## Available Pre-Built Fonts

The current list of pre-built fonts is maintained in the
[crosspoint-fonts repository](https://github.com/crosspoint-reader/crosspoint-fonts).

## Converting Custom Fonts

Convert your TrueType/OpenType fonts to use them on any device.

### Prerequisites

    pip install freetype-py fonttools

### Outline fonts (.inkfont)

One file holds all styles and sizes:

    python3 lib/EpdFont/scripts/inkfont.py MyFont.inkfont \
      --regular MyFont-Regular.ttf \
      --bold MyFont-Bold.ttf \
      --italic MyFont-Italic.ttf \
      --bolditalic MyFont-BoldItalic.ttf \
      --intervals latin-ext

Only `--regular` is required. For an Indic script, include a Latin face so
that the same file can also draw mixed titles.

    python3 lib/EpdFont/scripts/inkfont.py MyHindi.inkfont \
      --regular MyHindi-Regular.ttf --fallback-regular NotoSans-Regular.ttf \
      --intervals devanagari,latin-ext,punctuation

- A variable font can be given as `FILE@wght=700`.
- The converter names characters that are too complex to store, such as ▩. They are left out.
- A version 3 family uses a single index of at most 128 KiB. If it is too large,
  reduce the selected ranges or the number of styles.
- To add a regional bank, follow the [SDK instructions](../freeink-sdk/libs/font/FreeInkNoto/CARD-FONTS.md).

### Available Unicode interval presets

| Preset | Coverage |
|--------|----------|
| `ascii` | U+0020–U+007E (Basic Latin) |
| `latin1` | U+0080–U+00FF (Latin-1 Supplement) |
| `latin-ext` | European languages (Latin + Extended-A/B + combining diacritical marks + punctuation + currency + letterlike symbols such as ™ and № + minus sign + ligatures) |
| `greek` | Greek + Extended Greek |
| `cyrillic` | Cyrillic + Supplement |
| `hebrew` | Hebrew + Alphabetic Presentation Forms |
| `arabic` | Arabic + Supplement + Extended-A + Presentation Forms A/B (RTL, contextual shaping) |
| `devanagari`, `bengali`, `gurmukhi`, `gujarati`, `oriya`, `tamil`, `telugu`, `kannada`, `malayalam`, `sinhala` | One Indic script's block + dandas + joiners; embeds OpenType shaping data (see [Indic scripts](#indic-scripts)) |
| `georgian` | Georgian + Georgian Supplement |
| `armenian` | Armenian |
| `ethiopic` | Ethiopic + Extended |
| `vietnamese` | Vietnamese subset (ơ/ư and combining marks) |
| `ipa-chars` | IPA Extensions + Spacing Modifier Letters (phonetic transcription) |
| `punctuation` | General punctuation (U+2000–U+206F) |
| `cjk` | CJK Unified Ideographs + Hiragana + Katakana + Fullwidth, plus kanbun marks ㆑, small katakana ㇰ, enclosed ㈱ ㉑ ㋐, ㍉ ㎡, sesame dots ﹅﹆ and 𠮟 |
| `hangul` | Korean Hangul syllables + Jamo + Compatibility Jamo |
| `cherokee` | Cherokee (historic + supplement block) |
| `tifinagh` | Tifinagh |
| `symbols` | Math, currency, letterlike (℃ №), circled numbers and letters (① Ⓐ), arrows, box-drawing, misc symbols, dingbats |
| `reading` | Literary fiction coverage: Latin, Greek, Cyrillic, math/symbol blocks, supplemental punctuation, and CJK quote marks |
| `builtin` | Latin, Vietnamese, Cyrillic, punctuation, currency, arrows and math |

Combine presets with commas: `--intervals latin-ext,greek,cyrillic`

You can also specify arbitrary Unicode ranges directly:
`--intervals 'latin-ext,(0x2190-0x21FF)'`

To list all presets with codepoint counts:

    python3 lib/EpdFont/scripts/fontconvert_sdcard.py --list-presets
