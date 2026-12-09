# DCNA fork of CrossPoint for Metalio E-Ink4-Plus

This fork (`tuongsupra/crosspoint-reader`, branch `m4p-custom`) adds personal features
to CrossPoint for one Metalio E-Ink4-Plus (M4P, ESP32-S31). Design:
`docs/superpowers/specs/2026-12-09-crosspoint-m4p-custom-design.md`.

## Build

```sh
DCNA_VERSION=0.1.0 pio run -e metalio_eink4_plus_custom
```

- The env extends `metalio_eink4_plus` and defines `CUSTOM_DCNA_FEATURES=1`.
- The firmware version is `<crosspoint.version>-dcna.<DCNA_VERSION>`, for example
  `2.1.0-dcna.0.1.0`. Without `DCNA_VERSION` it is `...-dcna.0.0.0-dev`.
- Build output: `.pio/build/metalio_eink4_plus_custom/{bootloader,partitions,firmware}.bin`.
- `boot_app0.bin` comes from the Arduino framework package:
  `~/.platformio/packages/framework-arduinoespressif32*/tools/partitions/boot_app0.bin`
  (the release workflow finds it with `find`).
- The pioarduino RC platform is downloaded from GitHub releases. Builds run on
  GitHub Actions (`.github/workflows/dcna-release.yml`).

## Release

Add a `## X.Y.Z` section at the top of `docs/dcna/CHANGELOG.md` and push it to
`m4p-custom`. The workflow builds, creates tag `dcna-vX.Y.Z` and a GitHub Release,
and updates the web flasher on the `gh-pages` branch.

Flash offsets (ESP32-S31): bootloader `0x2000`, partitions `0x8000`,
boot_app0 `0xe000`, app `0x10000` (max `0x640000` bytes).

User guide (Vietnamese): `docs/dcna/HUONG_DAN.md`.
