# A/B updates on the Boox Picco: reference for this fork

This page is the working reference for the CrossPoint side of the
[Picco A/B loader](https://github.com/dbenjaminb/PiccoLoader). The README section
*This fork: A/B updates on the Boox Picco* gives the overview and the list of planned changes;
this page has the details needed to implement and check them.

Sources: the loader's [plan draft 0.2](https://github.com/dbenjaminb/PiccoLoader/blob/main/docs/plan-draft-0.2.md)
(section 5 is the CrossPoint side; section numbers below refer to it), its
[PROGRESS.md](https://github.com/dbenjaminb/PiccoLoader/blob/main/PROGRESS.md) and
`common/boot_state/include/boot_state.h`.

**Status:** design only. No firmware change in this fork yet.

## Flash layout with the loader

Boox's bootloader (ESP-IDF 5.5.4, logging compiled out), partition table, otadata, NVS and the
`safeboot` recovery partition stay as they are. Only the `app` slot (0xE0000, 0xE70000 bytes)
changes:

| Offset | Size | Contents |
|---|---|---|
| 0xE0000 | 64 KB | Loader image (61,504 bytes). Boox's bootloader verifies and starts it like any app. |
| 0xF0000 | 4 KB | Boot-state sector 0 |
| 0xF1000 | 4 KB | Boot-state sector 1 |
| 0xF2000 | 56 KB | Unused |
| 0x100000 | 0x720000 (7.125 MiB) | Copy A |
| 0x820000 | 0x720000 (7.125 MiB) | Copy B |

A CrossPoint image must fit in 7.125 MiB. CrossPoint 2.1.0 for the Picco is 5,358,560 bytes.

## Boot-state record

One record at the start of each boot-state sector. The newest valid record wins: valid means
the magic, format and CRC-32 are right, `active` and `fallback` are 0 or 1, and `state` is 1 or 2;
of two valid records, the higher `seq` wins. Little-endian, 96 bytes:

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `magic` | u32 | `0x52444C50` ("PLDR") |
| 4 | `format` | u32 | 1 |
| 8 | `seq` | u32 | +1 on every new record |
| 12 | `active` | u8 | Copy to boot: 0 = A, 1 = B |
| 13 | `state` | u8 | 1 = VALID, 2 = TRIAL |
| 14 | `fallback` | u8 | Copy to go back to if a trial fails |
| 15 | `max_tries` | u8 | Trial boots allowed (3) |
| 16 | `len[2]` | u32 × 2 | Image length per copy, including the 32-byte appended hash (0 = unknown) |
| 24 | `sha256[2]` | 32 B × 2 | esptool's appended image hash per copy (the last 32 bytes of the `.bin`) |
| 88 | `crc32` | u32 | CRC-32 over bytes 0–87: zlib's `crc32`, which equals `esp_rom_crc32_le(0, …)` |
| 92 | `tries` | u32 | Starts at 0xFFFFFFFF. **Not covered by the CRC.** The loader clears one bit per trial boot. |

Rules for writing a record (CrossPoint and the loader follow the same ones):

1. Read both sectors, pick the newest valid record as above.
2. Copy it, change what is needed, set `seq` to its `seq` + 1, `tries` to 0xFFFFFFFF, and compute
   `crc32`.
3. Erase the **other** sector (the older or invalid one), write the 96 bytes, read them back
   and compare.

A power cut at any point of step 3 leaves the older record in charge: an erased or half-written
sector fails its magic or CRC check. This was tested in phase 5 (records left erased or half
written, and random cuts during the ~17 ms erase-and-write).

## What the loader does at boot (plan §4.2)

- **No valid record:** boot copy A if its header looks right, else copy B.
- **VALID:** quick check of `active` (header: magic, chip id and revision, segment count, hash
  appended; segment table). Pass: boot it. Fail: fully check the other copy, write a VALID record
  for it, boot it.
- **TRIAL:**
  - All `max_tries` used: write a VALID record for `fallback` and boot it (rollback).
  - Otherwise clear one bit of `tries` first, then fully check `active`: quick check, SHA-256
    over the whole image against its appended hash, and against the record's `len` and `sha256`.
    Pass: boot it. Fail: fall back as above.
- The loader never writes otadata and never touches anything outside the two boot-state
  sectors.

So a trial copy has three boots to confirm itself. A crash, a watchdog reset or a power cut
before the confirm uses up a try.

## The update, step by step (plan §5)

| Step | Who | What | Power cut here |
|---|---|---|---|
| 1 | CrossPoint | Check the image file: header, segments, checksum, SHA-256 trailer, board tag, size ≤ 7.125 MiB | Nothing written yet |
| 2 | CrossPoint | Erase and write the **inactive** copy, 64 KB at a time (only the blocks the image needs) | Record still names the running copy: it boots as before |
| 3 | CrossPoint | Read the inactive copy back from flash; SHA-256 must equal the image's appended hash | Same as 2 |
| 4 | CrossPoint | Write a TRIAL record: `active` = new copy, `fallback` = running copy, `len` = file size, `sha256` = appended hash; restart | Torn record: the old one wins. Complete record: trial boots. |
| 5 | Loader | Trial boot: use a try, full check, start the new copy | Try used; next boot tries again |
| 6 | New copy | Confirm: write a VALID record for itself | Torn confirm: the TRIAL record wins, the trial is retried and confirmed |

Measured on the ESP32-S3 dev board with a 5.25 MB image: erase 1.7 s (mostly blank) to 12.3 s
(all written); read-back SHA-256 1.6 s; the loader's trial-boot SHA-256 about 0.4 s (once);
writing one record about 17 ms. Phase 4 measured a full update over a 921600-baud UART at
121 s; SD and Wi-Fi will differ.

**Confirm before deep sleep.** A trial copy that goes to deep sleep before confirming spends a
try and a full SHA-256 on every wake, and the third sleep rolls the update back.

## Toolchain facts that shape the design

Checked on this fork's `picco` environment:

- Platform `espressif32` 55.03.311 (pioarduino), Arduino core 3.3.11, **ESP-IDF 5.5.5**. The
  `picco` environments extend `[base]` only: they use the prebuilt core libraries, with no
  `custom_sdkconfig`. The Arduino variant for the Picco (`memory_type = dio_opi`) is
  `framework-arduinoespressif32-libs/esp32s3/dio_opi/`.
- The prebuilt `esp32s3/sdkconfig` has `CONFIG_SPI_FLASH_DANGEROUS_WRITE_ABORTS=y`.
  `esp_flash_write()` / `esp_flash_erase_region()` (and the `esp_partition_*` calls on top of
  them) **abort** on any range inside the running partition. On the Picco the running partition
  is the whole `app` slot: the loader, the boot state and both copies.
- `custom_sdkconfig` is not an option for the Picco: the custom core rebuild drops the TinyUSB
  component graph that USB mass storage (`FREEINK_CAP_USB_MSC`) needs (see the comment above
  `[firmware_tuned]` in `platformio.ini`).
- The check is `esp_partition_main_flash_region_safe(addr, size)`. It is **defined** in
  `libesp_partition.a` (`partition_target.c.obj`) and **called** from `libspi_flash.a`
  (`spi_flash_os_func_app.c.obj`, `main_flash_region_protected()`). Because the call crosses
  archives, `-Wl,--wrap=esp_partition_main_flash_region_safe` redirects it. The wrapper should:
  - return true only for a range that lies entirely inside the inactive copy, or entirely inside
    the two boot-state sectors, and only when the loader is present;
  - otherwise return `__real_esp_partition_main_flash_region_safe(addr, size)`, so every other
    write inside the running image still aborts.
- The same sdkconfig has `CONFIG_APP_ROLLBACK_ENABLE=y`. Start-up code may mark the running
  OTA entry valid in otadata. The loader never reads otadata, so this is harmless.

The loader's own test app proves the write path works when the check allows it
(`CONFIG_SPI_FLASH_DANGEROUS_WRITE_ALLOWED=y` there): phase 4 passed 9/9, including a 5.25 MB
image and 20 updates in a row, and phase 5 passed 190 power cuts.

## Code this touches (as of `develop` at 7afd5445)

| Place | Today | With the loader |
|---|---|---|
| `src/activities/settings/SettingsActivity.cpp:211` | Hides *Check for updates* and *SD firmware update* on the Picco | Show them when the loader is present |
| `src/network/FirmwareFlasher.cpp` `flashFromSdPath()` | Writes `esp_ota_get_next_update_partition()` with `esp_partition_erase_range/write`, then `ota_boot::switchTo()` (otadata) | Picco: write the inactive copy, read it back, write a TRIAL record |
| `src/network/FirmwareFlasher.cpp` `validateImageFile()` | Checks the file; size limit = destination partition | Size limit = 7.125 MiB on the Picco |
| `src/network/OtaUpdater.cpp` `installUpdate()` | Streams into `esp_ota_begin/write/end`, `esp_ota_set_boot_partition()` | Picco: download to the SD card, then `flashFromSdPath()` (proposed) |
| `src/network/FirmwareFlasher.h` | Comment says Wi-Fi updates go through an SD file first | Stale today; true after the change above |
| `src/network/OtaUpdater.cpp:23` `latestReleaseUrl` | Upstream's latest release, asset `crosspoint-<version>-picco.bin` | This fork's releases on Picco builds (upstream builds can't confirm) |
| `src/network/OtaVersion.h` `isNewerThan()` | Compares major.minor.patch and pre-release vs stable only | Must order this fork's versions (scheme to choose) |
| `src/network/FirmwareBoardTag.*` | Board tag embedded in the image and checked before flashing | Model for an "A/B-capable" marker that the Picco updater requires |
| `src/main.cpp` end of `setup()` (~line 940) | Picks the first screen; `rebootedFromPanic` shows the crash report | Confirm a trial copy after the first screen, not after a panic |
| `src/main.cpp:593` `enterDeepSleep()` | The only deep-sleep path | Confirm a trial copy before sleeping |
| `src/main.cpp:758` | SDK recovery hatch (`RecoveryBoot`, switches otadata) off on the Picco | Must stay off |
| `src/network/FirmwareFlasher.cpp` `runningPartitionChipId()` | Reads the chip id at the start of `app` | That is the loader's header; same chip id (ESP32-S3), so no change |
| `scripts/app_only_upload.py` | USB upload writes at 0xE0000 | Overwrites the loader: document; maybe a loader-aware upload later |

Not found: `ESP.getSketchSize()`, `ESP.getSketchMD5()`, other `esp_ota_*` users on the Picco
path.

## Implementation plan

The steps to bring A/B updates into this fork, in order. Each firmware step is one commit on a
feature branch, goes through this repository's `firmware-handoff` process (see `CLAUDE.md`),
and is committed only with the maintainer's approval.

### Step 0: decisions (maintainer)

- The open questions in the README: when a new copy confirms; Wi-Fi updates through the SD card
  or streamed; whether *About* shows the running copy; a loader-aware USB upload now or later.
- **Where Picco updates come from.** `OtaUpdater.cpp:23` fetches upstream's latest release
  (`crosspoint-reader/crosspoint-reader`) and its `crosspoint-<version>-picco.bin`. Upstream
  builds have no confirm step: on a Picco with the loader, such a copy would boot on trial,
  never confirm, and roll back after three boots, on every update. Picco builds of this fork
  must update from **this fork's** releases.
- **A version scheme for this fork.** `ota_version::isNewerThan()` (`src/network/OtaVersion.h`)
  compares major.minor.patch and only whether a version is a pre-release: `2.1.0-ab.1` and
  `2.1.0-ab.2` count as equal, and build metadata (`+...`) is ignored. Either the fork uses its
  own patch numbers, or the comparison is extended.

### Step 1: baseline

- Build the unchanged fork: `pio run -e picco`. Record the image size; it must fit in
  7.125 MiB.

  **Done (2026-12-19, `develop` at 7afd5445):** builds with no warnings. `firmware.bin` is
  5,407,024 bytes, 72.4% of a copy (2.06 MB to spare; CrossPoint 2.1.0 for the Picco was
  5,358,560). esptool `image-info`: checksum and appended SHA-256 valid, ESP-IDF v5.5.5,
  7 segments. Built on a Raspberry Pi 4 (Linux aarch64) with the pinned pioarduino core 6.1.19:
  41 minutes from scratch, including package downloads and a 5-minute link; later builds reuse
  the cache. The link line already uses `-Wl,--wrap=` (for example `panic_print_backtrace`,
  `panic_abort`), so the wrap planned in step 2 fits the existing build.
- Branch `feat/picco-ab-updates` from `develop`.

### Step 2: firmware changes (one commit each)

1. **Boot-state module** (Picco builds only): `src/network/PiccoBootRecord.{h,cpp}` holds the
   record rules with no SDK calls, so host tests (`test/picco_boot_record`) run them against
   records made by the loader repository's `mkstate.py`: layout and CRC with `static_assert`s
   matching the loader's `boot_state.h`, picking the newest valid record, the next record and
   its sector. `src/network/PiccoLoader.{h,cpp}` reads both sectors, finds the running copy
   (which also detects the loader), and writes to the other sector with a read-back check.
2. **Write permission:** the `-Wl,--wrap=esp_partition_main_flash_region_safe` link flag in the
   `picco*` environments, and the wrapper. It allows only the inactive copy and the two
   boot-state sectors; everything else still aborts.
3. **SD update path:** a Picco branch in `firmware_flash::flashFromSdPath()`: write the
   inactive copy (size limit 7.125 MiB); read it back and check its SHA-256; write the TRIAL
   record and restart instead of switching otadata.
4. **Confirm:** at the end of `setup()` once the first screen is shown, but not after a panic;
   plus a guard in `enterDeepSleep()`.
5. **Show the update actions** when the loader is present (`SettingsActivity.cpp:211`).
6. **Refuse images that can't confirm:** an "A/B-capable" marker in Picco builds, embedded and
   scanned like the board tag (`src/network/FirmwareBoardTag.*`). The updater refuses a file
   without it. Otherwise an upstream `.bin` installed from the SD card would boot on trial three
   times and roll back without a clear message.
7. **Wi-Fi path:** on Picco builds, point `latestReleaseUrl` at this fork's releases; download
   the image to the SD card and use the SD update path (if chosen in step 0); fix the stale
   comment in `FirmwareFlasher.h`.
8. Optional: show the running copy (A or B) on the *About* screen.

### Step 3: releases on this fork

- GitHub Actions is enabled on this fork. `.github/workflows/release.yml` already builds
  `picco-gh_release` when a release is published and uploads `crosspoint-<version>-picco.bin`
  (`release_candidate.yml` does the same for `picco-gh_release_rc`). The fork has no releases
  yet.
- Check that the release workflow runs on this fork (secrets, permissions), then publish a
  first release in the version scheme from step 0.

### Step 4: tests

- **Unit tests** (`test/`): record CRC and picking, and the version comparison; check the
  records against ones made by the loader repository's `tools/mkstate.py`.
- **Phase 6, dev board:** this fork's build in copy A behind the loader; check that it starts.
- **Phase 7, Picco** (maintainer): full backup; install the loader with this build in copy A;
  read and sleep/wake 50 times; an SD update; a Wi-Fi update from this fork's release; then a
  deliberately broken build that must roll back by itself.

### Step 5: documentation

Update the README status and this page as each step lands.

Steps 1 and 2 can start once step 0 is answered. Step 3 does not block the firmware work, but a
Wi-Fi update can only be tested once a release exists.

## Installing and removing the loader (plan §8.2, §8.3)

Short version; the plan has the full steps.

1. Take two full 16 MB flash backups over USB (`esptool read-flash 0 0x1000000`) and compare
   them. Keep them somewhere safe: NVS may hold Wi-Fi credentials.
2. Write the loader at 0xE0000, a boot-state area at 0xF0000 (made by the loader repo's
   `tools/mkstate.py`), and CrossPoint into copy A at 0x100000.
3. To remove it: write a plain CrossPoint build at 0xE0000 (the normal USB upload, or the web
   installer), or restore the backup.

> [!WARNING]
> On a Picco with the loader, the web installer and `pio run -e picco -t upload` write CrossPoint
> at 0xE0000. That replaces the loader with a plain install. It is a safe way back, but A/B
> updates stop until the loader is installed again.

## How to verify each change

Every change goes through this repository's `firmware-handoff` process (see `CLAUDE.md`).
Checks that apply to these changes:

| Change | Check |
|---|---|
| Loader detection | Plain install (no loader): no update actions on the Picco, as today. With the loader: they appear. A blank or corrupted record area counts as "no loader". |
| Write permission (wrap) | A write to the inactive copy succeeds; a write to the running copy, the loader or outside `app` still aborts (as the loader test app's guard test does). |
| SD update | Update from copy A to B, then back to A. A truncated, wrong-board or corrupted file is refused before anything is written. |
| Read-back check | Corrupt the written copy before the check (debug build): no TRIAL record is written, the device keeps running the old copy. |
| Trial and confirm | After an update the new copy boots on trial and confirms; the About screen version changes. A build that crashes at start-up rolls back after three boots. |
| Deep sleep | Update, then sleep and wake more than three times: the new copy stays. |
| Wi-Fi update | Same as the SD update, from a release asset. |
| Power cuts | Covered by the loader's phase 5 for the write order; repeat a few on the Picco by holding power off during an update. |

Hardware checks on the Picco are the human's (plan phase 7): install, read and sleep/wake
50 times, an SD update, a Wi-Fi update, then a deliberately broken build that must roll back.
