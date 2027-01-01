# SD card fonts

The built-in neural model draws text on demand. Across ten families it covers
41,503 characters, including all 20,992 basic Han characters and 11,172
modern Hangul syllables. No font files are required on the card.

The default is Noto Sans.
Choose a font for books in **Settings > Reader > Text Settings > Font** and a
separate one for menus in **Settings > Display > UI Font**.

A neural `.inkpack` adds one family to both lists. One file supplies all whole
sizes from 8 to 22 pt and up to four styles. The reader generates each letter
when needed. A pack can change Latin, Greek and Cyrillic letters and common
symbols. The built-in model supplies missing characters and shared scripts.

Every board also reads version 4 `.cpfont` bitmap fonts. Keep your existing
files. Each file holds one size and up to four styles. Only the sizes you
installed appear in the book size picker.

The [web converter](https://font.ink/convert/) produces `.inkfont` outlines
for the FreeInk SDK. CrossPoint cannot install those outline files. To [make a neural family](#converting-custom-fonts), start with
the original TTF or OTF faces. Devices with external RAM also support
direct TTF, OTF and TTC files.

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
3. Choose a bitmap family from the [version 4 `.cpfont` catalog](https://github.com/crosspoint-reader/crosspoint-fonts/releases/tag/sd-fonts-m1-b4). For a neural family, use File Transfer or copy the folder to the card.
4. Downloaded fonts appear in **Settings > Reader > Text Settings > Font**

### Option 2: Upload via web browser

1. Start **File Transfer** and connect through **Join Network** or **Create Hotspot**
2. Open the web interface URL shown on the reader
3. Navigate to the **Fonts** tab
4. Select one `.inkpack` or one family’s `.cpfont` files. Use filenames like `Lora_12.cpfont` and `Lora_14.cpfont`. Extract any ZIP first.
5. Devices with external RAM also accept a family’s `.ttf` or `.otf` files in a separate upload.

### Option 3: Manual SD card copy

1. Use an existing bitmap family, extract a [sample family ZIP](https://font.ink/#families) or [convert your own font](#converting-custom-fonts).
2. Copy the family folder to `/fonts/` on the card. Match the family name and case and use lowercase extensions.
   - Neural example — `/fonts/FreeInkBook/FreeInkBook.inkpack`
   - Bitmap example — `/fonts/Lora/Lora_12.cpfont` and `/fonts/Lora/Lora_14.cpfont`
3. Insert the card, start the reader and open **Settings > Reader > Text Settings > Font**.

Both `/.fonts/` and `/fonts/` are scanned. The hidden folder wins when both
contain the same family. Within a folder the reader uses a matching `.inkpack` first,
then `.cpfont`, then direct fonts. Use distinct family names to keep both
formats selectable. For duplicate bitmap sizes, the reader prefers the exact
`<family>_<size>.cpfont` name without leading zeros.

Manage Fonts marks a same-named neural pack as installed and offers deletion
instead of a bitmap update. Confirming deletion removes the entire family folder
from both roots, including any neural pack.

A catalog download needs enough free card space for the whole family. Cancelling
during the download leaves the installed sizes in place. After all sizes pass
validation, the reader replaces them one at a time. If the card fails during
replacement, retry the update to complete the family.

### Storage

Keep the card inserted. For bitmap files, the reader loads glyphs for the
current text from the card and caches them in memory.

Each neural pack fits one 128 KiB cache slot. The reader
checks its contents and maps a copy using the existing internal flash cache.
A device with external RAM can also keep a copy in that memory. All sizes
and styles of an open pack share the same copy. Changing the text size
does not make the reader copy the pack again while it is open.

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
An installed `.inkpack` supplies the menu sizes from the same file. At standard
UI scale a bitmap family needs 8, 10 and 12 pt files for menus. Boards with
a larger UI scale use the nearest installed sizes. On devices
with external RAM, installed TTF, OTF and TTC families also appear in the picker.

The selected font is used for menus, library titles, and other interface text.
The reader uses the built-in font for any characters missing from the selected
font. If neither font covers a character, the reader skips it. USB Drive uses
built-in fonts. File Transfer switches to built-in fonts when the web server starts.

The menu lists built-in families by name. The **SD card /** prefix identifies an
installed family even when a built-in family has the same name. Menus use
black and white text. A book can use grayscale antialiasing independently.

## Shared scripts

The built-in model covers all 20,992 characters in the basic Han block.
For EPUBs the first nonempty language tag selects the regional forms in
the book and its title. Japanese (`ja`, `ja-JP` or `jpn`) selects 4,231
Japanese forms. Other characters use the shared drawing. An untagged book
uses the default forms.

All 11,172 modern Hangul syllables follow the selected family, even in
mixed-language text. For Korean serif, choose Literata, Bitter,
Merriweather, Alegreya or Gentium Book Plus. They share a design trained on
Noto Serif KR. The five sans families share the original sans design.
An installed `.inkpack` uses the same serif or sans model according to its
style. Kana, Bopomofo, Arabic and Hebrew also use built-in data.

## Indic scripts

Bengali, Devanagari, Gujarati, Gurmukhi, Kannada, Malayalam, Odia, Sinhala,
Tamil and Telugu share the firmware's layout rules and drawings. The reader
uses these rules to reorder and position text in supported runs. A pack
cannot override an individual part of a syllable. A missing character or a
sequence the reader cannot shape may still display incorrectly.

## Converting custom fonts

### Neural families

You can [train an `.inkpack` with the standalone FreeInkType CLI](https://github.com/Free-Ink/FreeInkType/blob/main/docs/reader.md#train-a-family)
using the original TTF or OTF faces.

To use the reader's conversion script, initialize the `freeink-type` submodule
and activate a Python virtual environment. Run these commands from the root
of the reader checkout.

```sh
python3 -m pip install -r lib/EpdFont/scripts/requirements.txt
python3 lib/EpdFont/scripts/inkpack.py MyFont.inkpack \
    --regular MyFont-Regular.ttf --bold MyFont-Bold.ttf \
    --italic MyFont-Italic.ttf --bolditalic MyFont-BoldItalic.ttf
```

Only `--regular` is required. The reader can synthesize missing styles.
For a serif family add `--serif`. For a variable font use a path such as
`MyFont.ttf@wght=700`.

The default selects Latin letters, Vietnamese and common punctuation. To
choose a different set, use a comma-separated list such as
`--intervals latin-ext,greek,cyrillic`. The converter selects supported
characters present in the source. It excludes joining scripts, combining
marks and private layout codes. If the pack exceeds 128 KiB even at the
smallest training grid, choose fewer ranges or styles.

See [the file format](./file-formats.md#inkpack-families) for the header
and validation steps.

### Bitmap families

Use the same Python environment and reader checkout. This command creates
three menu sizes and two additional book sizes.

```sh
python3 lib/EpdFont/scripts/fontconvert_sdcard.py \
    --regular MyFont-Regular.ttf --intervals latin-ext --sizes 8,10,12,14,18 \
    --name MyFont --output-dir MyFont/
```

Copy the resulting `MyFont` folder to `/fonts/`. To include more styles,
pass `--bold`, `--italic` and `--bolditalic` with the corresponding files.
Use `--list-presets` to see the available character sets.
