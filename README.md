# CrossPoint Reader

[![Fund contributors](https://img.shields.io/badge/%F0%9F%91%91_Fund_contributors-royalty.dev-BB953A?style=for-the-badge&labelColor=1a1a1a)](https://app.royalty.dev/crosspoint-reader/crosspoint-reader)

CrossPoint is open-source e-reader firmware - community-built, fully hackable, free forever. It's maintained by a growing community of developers and readers who believe your device should do what you want - not what a manufacturer decided for you.

> [!IMPORTANT]
> **This is a fork: A/B firmware updates for the Boox Picco.** Work in progress; nothing below is
> implemented yet. The rest of this README is upstream's, unchanged.

## This fork: A/B updates on the Boox Picco

CrossPoint cannot update itself on the Boox Picco. Boox's partition table has a single app slot
(`app`, 0xE0000, 14.4 MiB), and writing that slot from the running firmware would erase the code
that is running. So upstream hides *Check for updates* and *SD firmware update* on the Picco
(`src/activities/settings/SettingsActivity.cpp`), and updates go over USB.

This fork adds the CrossPoint side of the **Picco A/B loader**:
[github.com/dbenjaminb/PiccoLoader](https://github.com/dbenjaminb/PiccoLoader). The loader is a
61 KB image at the start of the `app` slot. Behind it are two copies of CrossPoint. Boox's own
bootloader, partition table and recovery partition stay untouched.

```
0xE0000  loader (64 KB)  |  0xF0000  boot state (2 × 4 KB)  |  0x100000  copy A (7.125 MiB)  |  0x820000  copy B (7.125 MiB)
```

- The **boot state** is a small record (two sectors; the newest valid one wins) that names the
  active copy, its state (`VALID` or `TRIAL`), and the fallback copy.
- An update is always written to the copy that is **not** running, checked, and then booted on
  **trial**. The new copy must confirm itself (write a `VALID` record). If it crashes or loses
  power three times before that, the loader goes back to the old copy by itself.
- Measured on a dev board: the loader makes boots and deep-sleep wakes **faster**. Wake to
  `app_main` takes 173 ms instead of 975 ms for a CrossPoint-sized image, because Boox's
  bootloader otherwise verifies the whole 5 MB image on every wake.

Details for implementing and checking the changes below (record format, the loader's boot
rules, the update sequence, toolchain facts, code touched, how to verify):
[docs/picco-ab-updates.md](docs/picco-ab-updates.md). The full design, install steps and test
results are in the loader repository:
[plan draft 0.2](https://github.com/dbenjaminb/PiccoLoader/blob/main/docs/plan-draft-0.2.md)
(section 5 is the CrossPoint side) and
[PROGRESS.md](https://github.com/dbenjaminb/PiccoLoader/blob/main/PROGRESS.md).

> [!WARNING]
> On a Picco with the loader installed, the web installer and `pio run -e picco -t upload` write
> CrossPoint at 0xE0000 and so replace the loader with a plain install. That is a safe way back,
> but A/B updates stop until the loader is installed again.

### Status

| Step | Where | Status |
|---|---|---|
| Loader written; phases 0–4 (emulator, hand-over behind Boox's bootloader, 200 deep-sleep wakes, rollback, updates written by the running copy) | Loader repo | Pass |
| Phase 5: 190 power cuts during updates (erase, write, verify, record writes, trial boot) | Loader repo | Pass |
| Phase 6: a real CrossPoint image behind the loader, on an ESP32-S3 dev board | Loader repo | Not started |
| Baseline: unchanged fork builds for the Picco; image fits a copy (5.41 MB of 7.125 MiB) | This fork | Pass |
| CrossPoint changes (below) | This fork | Design, for review |
| Phase 7: install on a Picco; SD update, Wi-Fi update, a broken build that must roll back | Picco | Not started |

### Planned changes in this fork

All of these apply to Picco builds only (`FREEINK_DEVICE_PICCO`). Other boards compile exactly
as before.

1. **Detect the loader.** A new Picco-only module (`src/network/PiccoLoader.{h,cpp}`) reads the
   two boot-state records at 0xF0000/0xF1000 (magic and CRC-32, same layout as the loader's
   `common/boot_state/boot_state.h`, pinned with `static_assert`s), and checks that the running
   code sits in copy A or copy B. Both must hold. When CrossPoint is installed the normal way,
   0xF0000 is inside its own image, and the CRC check keeps that from looking like a record.
2. **Show the update actions** on the Picco when the loader is present: change the
   `!BoardConfig::isPicco()` condition at `SettingsActivity.cpp:211`. Without the loader the
   Picco behaves as today.
3. **Allow writes to the inactive copy, and nowhere else.** The Arduino core this build uses is
   prebuilt with `CONFIG_SPI_FLASH_DANGEROUS_WRITE_ABORTS=y`: any write inside the running
   partition (on the Picco, both copies and the boot state) aborts. `custom_sdkconfig` can't
   change that for the Picco, because the custom core rebuild drops the TinyUSB component that
   USB mass storage needs (`platformio.ini`, `[firmware_tuned]`). Instead, the Picco
   environments link with `-Wl,--wrap=esp_partition_main_flash_region_safe`. That function is
   called from `libspi_flash.a` and defined in `libesp_partition.a`, so the wrap takes effect.
   The wrapper allows a range only if it lies entirely inside the other copy or the two
   boot-state sectors, and otherwise falls through to the real check, which still aborts.
4. **Write updates to the inactive copy.** `firmware_flash::flashFromSdPath()`
   (`src/network/FirmwareFlasher.cpp`) gets a Picco branch:
   - destination: the other copy (7.125 MiB), not `esp_ota_get_next_update_partition()`;
   - the existing file check (`validateImageFile()`: header, segments, checksum, SHA-256 trailer,
     board tag) runs first, with the copy's size as the limit;
   - erase and write stay interleaved per 64 KB, so only the blocks the image needs are erased;
   - new: read the written copy back **from flash** and compare its SHA-256 with the image's
     appended hash;
   - then write a `TRIAL` record (active = new copy, fallback = running copy, the image's length
     and hash) instead of switching otadata, and restart.
5. **Wi-Fi updates go through the same path.** `OtaUpdater::installUpdate()` streams into
   `esp_ota_begin()`, which can't work on the Picco (its only OTA partition is the running one).
   On the Picco it would instead download the image to the SD card
   (`HttpDownloader::downloadToFile()`) and call `flashFromSdPath()`. Then one write path covers
   both kinds of update, and the image is checked before any flash is touched. (The comment in
   `FirmwareFlasher.h` already describes it this way, but the code does not do this today.)
   Picco builds must also fetch **this fork's** releases: `OtaUpdater.cpp:23` points at
   upstream's, and an upstream build has no confirm step, so it would roll back after three
   boots every time.
6. **Confirm the new copy.** At the end of `setup()`, once the first screen is shown, a trial
   copy writes its `VALID` record. Not after a crash (`rebootedFromPanic`), so a build that
   crashes at start-up still rolls back. `enterDeepSleep()` also confirms if the copy is still on
   trial: otherwise every wake uses up a try and runs a full SHA-256, and three sleeps would roll
   the update back.
7. **Audit for "my image starts at the partition start".** Found so far:
   - `firmware_flash::runningPartitionChipId()` reads the chip id from the start of `app`, which
     is the loader's header. The loader is an ESP32-S3 image too, so the id matches.
   - `esp_ota_get_running_partition()` returns the whole `app` slot, not the running copy.
   - The SDK's recovery hatch (`RecoveryBoot`) switches otadata. It is already off on the Picco
     (`main.cpp:758`) and must stay off.
   - The core is built with `CONFIG_APP_ROLLBACK_ENABLE`, so start-up may mark otadata valid.
     That is harmless: the loader never reads otadata.
   - No use of `ESP.getSketchSize()` / `getSketchMD5()`.
8. **USB upload.** `pio run -e picco -t upload` (`scripts/app_only_upload.py`) writes at 0xE0000
   and so replaces the loader with a plain install. That is a safe way back, but it ends A/B
   updates. First step: document it. Later, maybe: a loader-aware upload that writes the inactive
   copy and a trial record.
9. **Refuse images that can't confirm.** Picco builds carry an "A/B-capable" marker, embedded
   and scanned like the board tag (`src/network/FirmwareBoardTag.*`), and the updater refuses a
   file without it. Otherwise an upstream `.bin` from the SD card would boot on trial three times
   and roll back without a clear message.
10. **Releases on this fork.** The existing `.github/workflows/release.yml` already builds
    `picco-gh_release` and uploads `crosspoint-<version>-picco.bin` when a release is published.
    The fork needs its first release, in a version scheme the updater can order (see below).

Open questions, for the maintainer of this fork:

- Is "first screen shown" late enough to confirm, or should a new copy run for a while first?
- Wi-Fi updates through an SD-card file (proposed), or streamed straight into flash?
- Should *About* show which copy is running (A or B)?
- A loader-aware USB upload now, or later?
- Which version scheme for this fork's releases? `ota_version::isNewerThan()` compares only
  major.minor.patch and pre-release vs stable, so `2.1.0-ab.1` and `2.1.0-ab.2` count as equal.
  Own patch numbers, or extend the comparison?

The steps, in order (decisions, baseline build, one commit per change, releases, tests, docs), are
in the [implementation plan](docs/picco-ab-updates.md#implementation-plan).

### Building and testing

The Picco build is the normal one: `pio run -e picco` (see *Development quick start* below; this
fork changes nothing about the setup).

- **On a dev board** (ESP32-S3 N16R8 with Boox's bootloader): the loader repository's tools
  flash a build into copy A or B and check the hand-over (phase 6).
- **On the Picco:** human checks, per the plan's phase 7: install the loader, read and
  sleep/wake 50 times, an SD update, a Wi-Fi update, then a deliberately broken build that must
  roll back by itself. Keep a full flash backup first (the plan's section 8.2).

### Now running on:

- **ESP32C3-based** Xteink X4 and X3.
- **ESP32S3-based** Xteink X4Pro and X4Classic, Seeed reTerminal Sticky, M5PaperMono, Metalio E-Ink 4, EEGOREAD A4, Boox Picco and the Waveshare ESP32-S3-ePaper-3.97 dev board.
- **ESP32C61-based** OnePage Reader

Check [our Devices page](https://crosspointreader.com/devices) for the full list.

![CrossPoint Reader running on Xteink device](./docs/images/cover.jpg)

> If you're planning to buy an Xteink device, consider purchasing an **X3/X4 Developer Edition** through https://crosspointreader.com. CrossPoint receives a small share of each sale, helping fund development costs.

## What can CrossPoint do?

- **Reader engine**: EPUB 2/3 rendering with embedded-style option, image handling, hyphenation, kerning, adaptive table layouts, native CJK ruby annotations, chapter navigation, footnotes, bookmarks, dictionary lookups ([StarDict](docs/dictionary.md)), go-to-percent, auto page turn, orientation control, focus reading, KOReader progress sync and more.

- **Various formats**: native handling for `.epub`, `.xtc/.xtch`, `.txt`, and `.bmp`.

- **Touch reading**: follow EPUB links and look up words in the dictionary on touch-enabled devices.

- **Highlights and clippings**: highlight text in EPUBs and save excerpts as clippings. Use the reader menu on button devices, or hold a word and drag the selection handles on touch devices. Look up selected words or phrases in the dictionary. Enable Sync Clippings to sync saved excerpts through a compatible CrossPoint Sync server. See [Clippings and Highlights](USER_GUIDE.md#53-clippings-and-highlights).

- **Screenshots.**

- **Custom fonts**: install your favorite fonts on the SD card.

- **Tilt page turn (X3 and Sticky)**.

- **Bluetooth page turners**: pair a remote under Settings → Connectivity → Bluetooth Page Turner. Map short and long presses to page turns, chapter navigation, the reader menu, or clipping selection.

- **Display calibration (EEGO A4)**. Open Settings → Display → Calibrate Display. Keep the reader on while it takes three readings. The screen can fade for about 35 seconds. If calibration fails, the reader keeps the previous setting.

- **USB Drive mode (X4Pro)**: access the SD card as USB mass storage.

- **Library workflow**: indexed title/author search, recently-added and alphabetical views, multilingual grouping, folder browser, recent books, and SD-cache management.

- **Wireless workflows**:
  
  - File transfer web UI
  - EPUB Optimizer
  - Web settings UI/API (edit many device settings from browser)
  - WebSocket fast uploads
  - WebDAV handler
  - AP mode (hotspot) and STA mode (join existing Wi-Fi), both with QR helpers
  - Calibre wireless connect flow
  - OPDS browser with saved servers (up to 8), search, pagination, and direct download; hold Back for one second and release in a catalog to return to the main menu
  - OTA update checks and installs from GitHub releases

- **Customization**: night mode, multiple themes (Classic, Lyra, Lyra Extended, RoundedRaff), sleep screen modes including transparent overlays, front/side button remapping, status bar controls, power-button behavior, refresh cadence, and more.

- **Localization**: 34 UI languages and counting, including CJK font fallback and RTL support.

- **SD card plugins**: install plugins for book catalogs, downloads, and tools in the device's web interface. Enable Plugins under Settings → Connectivity to show them on Home. On-device plugins use existing firmware screens and operations. JavaScript runs in a browser on your phone or computer, and its page must stay open while it works. Plugins follow [CrossPoint's reading-focused scope](SCOPE.md#out-of-scope). See the [plugin guide](docs/sd-plugins.md).

### Coming soon:

- More themes.

- Much more! stay tuned.

---

## USB-locked devices (Xteink Unlocker)

Some Xteink units purchased from third-party stores (e.g. AliExpress) ship with USB flashing locked from the factory.
If your device is locked, you will need to use the **Xteink Unlocker** tool available at
https://crosspointreader.com/#unlock-tool before you can flash CrossPoint.

**You do not need this tool if you bought your device directly from xteink.com.** Those units are not locked.

**Not sure if your device is locked?** Power it on, connect the USB-C cable, and try flashing via the web flasher first (see
[Install firmware](#install-firmware) below). If the browser's serial device picker does not show your device, try a different
USB port or browser before assuming the device is locked. Only reach for the unlocker if the device still doesn't appear.

> ### ⚠️ WARNING: READ THIS BEFORE USING THE UNLOCKER ⚠️
> 
> **The only officially supported firmwares in the unlock tool are CrossPoint and CrossInk.**
> 
> Flashing any other firmware on a USB-locked device may **permanently brick the device** or leave it **permanently
> stuck on that firmware with no recovery path**. Once USB flashing is re-locked, your only way back is via OTA, and if
> the firmware you flashed doesn't support OTA, **there is no way out**.

## Install firmware

### Web installer (recommended)

1. Connect your device to your computer via USB-C and wake/unlock the device
2. Go to https://crosspointreader.com/#flash-tools, select your device (X3, X4, Xteink X4Pro, Seeed reTerminal Sticky, or M5PaperMono), and choose an official CrossPoint release.

### Web installer (specific version)

1. Connect your device to your computer via USB-C and wake/unlock the device
2. Download the firmware file for your device from [Releases](https://github.com/crosspoint-reader/crosspoint-reader/releases), or compile yourself.
3. Go to https://crosspointreader.com/#flash-tools, select your device, click "Custom .bin" and upload the firmware file.

### Revert to Official Firmware

To revert to the official firmware, you can also flash the latest official firmware using https://crosspointreader.com/#flash-tools.

### Command line

1. Install [`esptool`](https://github.com/espressif/esptool):

```bash
pip install esptool
```

2. Download the firmware file for your device from the [releases page](https://github.com/crosspoint-reader/crosspoint-reader/releases).
3. Connect your device via USB-C.
4. Find the device port. On Linux, run `dmesg` after connecting. On macOS:

```bash
log stream --predicate 'subsystem == "com.apple.iokit"' --info
```

5. Flash an X3 or X4:

```bash
esptool.py --chip esp32c3 --port /dev/ttyACM0 --baud 921600 write_flash 0x10000 /path/to/firmware.bin
```

   Flash an Xteink X4Pro, Seeed reTerminal Sticky, or M5PaperMono:

```bash
esptool.py --chip esp32s3 --port /dev/ttyACM0 --baud 921600 write_flash 0x10000 /path/to/firmware.bin
```

### Manual

See [Development quick start](#development-quick-start) below.

---

## Custom SD-card fonts

On devices with external RAM enabled in CrossPoint, copy `.ttf`, `.otf`, or `.ttc` files to the SD card and select them as reader fonts. Put one file in `/fonts/` or `/.fonts/`, or put one family's files in a subfolder. See the [SD card font guide](./docs/sd-card-fonts.md) for the folder layout and styles.

On other devices, convert the font to `.cpfont` first. `.cpfont` files also work on devices with external RAM enabled and have better performance. No firmware reflash is needed to add fonts.

To make `.cpfont` files:

1. Go to https://crosspointreader.com/fonts and open the "SD-card font builder" form.
2. Upload up to four styles (regular, bold, italic, bold-italic), set the family name, point sizes, and Unicode range.
3. Download the generated `.cpfont` files.
4. Copy them to your SD card under `/fonts/YourFont/` (or `/.fonts/YourFont/` to hide the folder).
5. Select the font on the device from the font settings.

Conversion runs the firmware repo's `lib/EpdFont/scripts/fontconvert_sdcard.py` script unmodified, so output matches a local host build.

---

## Documentation

- [User Guide](./USER_GUIDE.md)
- [Web server usage](./docs/webserver.md)
- [Web server endpoints](./docs/webserver-endpoints.md)
- [Project scope](./SCOPE.md)
- [Contributing docs](./docs/contributing/README.md)
- [Touch and UI development](./docs/contributing/touch-and-ui.md) - how to build new screens on the FreeInkUI activity bases (UiListActivity and friends), plus build envs for the non-Xteink touch devices

---

## Development quick start

### Prerequisites

- [pioarduino PlatformIO Core](https://github.com/pioarduino/platformio-core) or [VS Code + pioarduino IDE](https://github.com/pioarduino/pioarduino-vscode-ide)
- Python 3.8+
- `clang-format` 21
- USB-C cable supporting data transfer

### Setup

```bash
git clone --recursive https://github.com/crosspoint-reader/crosspoint-reader
cd crosspoint-reader

# if cloned without --recursive:
git submodule update --init --recursive
```

### Nix/NixOS

Nix/NixOS users can enter the development shell with either `nix develop` (flakes) or `nix-shell`:

```bash
nix develop -f nix
# or
nix-shell nix
```

To flash a connected ESP32-C3 device, enable PlatformIO's udev rules in your NixOS configuration:

```nix
services.udev.packages = with pkgs; [ platformio-core.udev ];
```

After rebuilding the system configuration, reconnect the device or reload udev rules.

### Build / flash / monitor

```bash
pio run --target upload
```

### Contributor pre-PR checks

```bash
./bin/clang-format-fix
pio check -e default
pio run -e default
```

### Debugging

After flashing the new features, it’s recommended to capture detailed logs from the serial port.

First, make sure all required Python packages are installed:

```python
python3 -m pip install pyserial colorama matplotlib
```

After that run the script:

```sh
# For Linux
# This was tested on Debian and should work on most Linux systems.
python3 scripts/debugging_monitor.py

# For macOS
python3 scripts/debugging_monitor.py /dev/cu.usbmodem2101
```

Minor adjustments may be required for Windows.

---

## Internals

CrossPoint Reader is pretty aggressive about caching data down to the SD card to minimise RAM usage. The ESP32-C3 only has ~380KB of usable RAM, so we have to be careful. A lot of the decisions made in the design of the firmware were based on this constraint.

### Data caching

The first time chapters of a book are loaded, they are cached to the SD card. Subsequent loads are served from the
cache. This cache directory exists at `.crosspoint` on the SD card. The structure is as follows:

```text
.crosspoint/
├── epub_<hash>_<size>_<mtime>/ # one directory per book path and source identity
│   ├── progress.bin     # reading position (chapter, page, etc.)
│   ├── cover.bmp        # generated cover image
│   ├── book.bin         # metadata: title, author, spine, TOC
│   ├── css_rules.cache  # parsed CSS rule cache
│   ├── img_*            # rendered image cache files
│   └── sections/        # per-chapter layout cache
│       ├── 0.bin
│       ├── 1.bin
│       └── ...
├── settings.json        # device settings
├── state.json           # resume/runtime state
└── recent.json          # recent books list
```

CrossPoint 2.0.0 stores bookmarks and clippings outside the book cache, so they stay available after an upgrade. The first time CrossPoint uses a book after upgrading, it moves its older `epub_<hash>` cache to the new size-and-date key and keeps the reading position. Chapter layout is rebuilt once. Replacing a book outside CrossPoint selects a new cache when the file size or modification time changes.

To remove old caches, use **Clear Reading Cache** in reader settings. This clears all saved reading positions, but keeps bookmarks and clippings. Do not delete `/.crosspoint` to clear the cache. That folder also holds bookmarks, clippings, and device settings.

For more details on the internal file structures, see the [file formats document](./docs/file-formats.md).

---

## Contributing

Contributions are welcome. If you're new to the codebase, start with the [contributing docs](./docs/contributing/README.md). For things to work on, check the [ideas discussion board](https://github.com/crosspoint-reader/crosspoint-reader/discussions/categories/ideas) — leave a comment before starting so we don't duplicate effort.

Everyone here is a volunteer, so please be respectful and patient. For governance and community expectations, see [GOVERNANCE.md](./GOVERNANCE.md).

---

## Community forks

One of the best things about open source is that anyone can take the code in a different direction. If you need something outside CrossPoint's [scope](./SCOPE.md), check out the community forks:

- [CrossInk](https://github.com/uxjulia/CrossInk) — UX focused with minimal reading stats and broader customizations for the reading experience.

- [papyrix-reader](https://github.com/bigbag/papyrix-reader) — Adds FB2 and MD format support. Actively maintained with Arabic script support. Custom themes.

- [inx](https://github.com/obijuankenobiii/inx) — Completely reimagines the user interface with tabbed navigation.

- [Witch(hunt) Reader](https://github.com/jpirnay/witchhunt-reader) — More faithful CSS styling and background work for slightly snappier interaction. Weather information panel. Markdown support.

**Note:** Many of these features will make their way into CrossPoint over time. Each project chooses its own priorities and tradeoffs.

Want to build your own device? Be sure to check out the [Silkscreen](https://silkscreenreader.com) project or [OnePage Reader](https://github.com/MoveCall/onepage-reader).

---

CrossPoint Reader is **not affiliated with Xteink or any device manufacturer**.
