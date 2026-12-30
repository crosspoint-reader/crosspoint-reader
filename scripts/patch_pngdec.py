"""
PlatformIO pre-build script: two source patches on the PNGdec 1.1.6 libdep.

1. `s3_simd_rgb565.S` -- guard PNGdec's ESP32-S3 SIMD assembly so it compiles on
   targets whose Arduino framework build lacks the esp-dsp component.

   PNGdec ships the file with an unconditional `#include
   "dsps_fft2r_platform.h"` under `#ifdef ARDUINO_ARCH_ESP32`. That header comes
   from the espressif/esp-dsp component. The ESP32-C61 Arduino framework is built
   from source via custom_sdkconfig and does NOT include esp-dsp, so the raw
   include is a fatal "No such file or directory" -- it only ever built on C3/S3
   because their prebuilt arduino-libs happen to carry the header. JPEGDEC's
   equivalent `.S` files already guard the include with
   `#if __has_include("dsps_fft2r_platform.h")`; this retrofits the same guard,
   so the block is skipped cleanly when the header is absent (the SIMD path is an
   ESP32-S3-only optimization).

2. `crc32.c` -- route zlib's `crc32_z()` to `esp_rom_crc32_le()` on ESP targets.

   PNGdec bundles zlib, whose `crc32()` carries an 8 KB slice-by-eight table
   (`crc_table`) plus a 906-byte `crc32_little()`. The ESP ROM holds the same
   algorithm, so neither has to be linked. PNGdec calls `crc32()` once, to check
   the IHDR chunk CRC.

Both patches are idempotent: an already-patched file is left untouched, and an
upstream file that no longer matches what the patch expects is left untouched
rather than half-edited.
"""

Import("env")  # noqa: F821 (SCons-injected global)
from pathlib import Path
from shutil import copymode
from tempfile import NamedTemporaryFile

RAW_INCLUDE = '#include "dsps_fft2r_platform.h"'
GUARDED_INCLUDE = (
    '#if __has_include("dsps_fft2r_platform.h")\n'
    '#include "dsps_fft2r_platform.h"'
)
# Matching #endif is appended after the existing include-guarded block. The
# upstream file already closes its `#ifdef ARDUINO_ARCH_ESP32` with an #endif;
# we only need to balance the __has_include we introduce, so we append one
# #endif right before that final one via a sentinel comment match.

# crc32.c anchors. ESP_PLATFORM is defined for every ESP32 target; a host build
# of the same source keeps zlib's own implementation.
CRC_ZUTIL_INCLUDE = '#include "zutil.h"'
CRC_ROM_PROTOTYPE = """
#ifdef ESP_PLATFORM
#include <stdint.h>
/* Declared in esp_rom_crc.h. Prototyped here so this file does not depend on
   the IDF include path reaching library builds. */
uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t *buf, uint32_t len);
#endif
"""
CRC_NULL_GUARD = "    if (buf == Z_NULL) return 0UL;"
CRC_ROM_CALL = """
#ifdef ESP_PLATFORM
    /* The ESP ROM CRC-32 uses zlib's reflected polynomial, initial inversion
       and final inversion, so it returns the same value for the same
       (crc, buf, len) and chains the same way. Taking it from ROM keeps the
       slice-by-eight table and crc32_little() out of flash. */
    return esp_rom_crc32_le((uint32_t)crc, (const uint8_t *)buf, (uint32_t)len);
#endif
"""
CRC_PATCH_MARKER = "esp_rom_crc32_le"


def patch_pngdec(env):
    libdeps = Path(env.subst("$PROJECT_LIBDEPS_DIR")).resolve() / env["PIOENV"]
    sources = libdeps / "PNGdec" / "src"
    _patch_s3_simd(libdeps, sources / "s3_simd_rgb565.S")
    _patch_crc32(libdeps, sources / "crc32.c")


def _patch_s3_simd(libdeps, path):
    text = _read_patchable(libdeps, path)
    if text is None or "__has_include" in text:
        return
    if RAW_INCLUDE not in text:
        return  # upstream layout changed -- leave it alone rather than corrupt it

    # Wrap the include in a __has_include guard and close it right before the
    # final trailing #endif that closes the ARDUINO_ARCH_ESP32 block.
    text = text.replace(RAW_INCLUDE, GUARDED_INCLUDE, 1)

    # Close the __has_include we opened. The file ends with the
    # `#endif // dsps_fft2r_sc16_aes3_enabled` line followed by the outer
    # `#endif` for ARDUINO_ARCH_ESP32. Insert our closing #endif after the
    # inner sc16 #endif.
    marker = "#endif // dsps_fft2r_sc16_aes3_enabled"
    if marker in text:
        text = text.replace(marker, marker + "\n#endif // __has_include dsps_fft2r_platform.h", 1)
    else:
        # Fallback: append at EOF (still balances the guard).
        text = text.rstrip() + "\n#endif // __has_include dsps_fft2r_platform.h\n"

    _write_atomic(path, text)
    print("Guarded PNGdec S3 SIMD include: %s" % path)


def _patch_crc32(libdeps, path):
    text = _read_patchable(libdeps, path)
    if text is None or CRC_PATCH_MARKER in text:
        return
    # Both anchors appear exactly once in zlib's crc32.c; anything else means the
    # bundled copy changed and the insertion points are no longer known.
    if text.count(CRC_ZUTIL_INCLUDE) != 1 or text.count(CRC_NULL_GUARD) != 1:
        return

    line_end = text.index("\n", text.index(CRC_ZUTIL_INCLUDE))
    text = text[:line_end + 1] + CRC_ROM_PROTOTYPE + text[line_end + 1:]
    text = text.replace(CRC_NULL_GUARD, CRC_NULL_GUARD + CRC_ROM_CALL, 1)

    _write_atomic(path, text)
    print("Routed PNGdec zlib crc32 to ESP ROM: %s" % path)


def _read_patchable(libdeps, path):
    if not path.is_file():
        return None
    if libdeps not in path.resolve().parents:
        raise RuntimeError(f"PNGdec source is outside the active dependency folder: {path}")
    with open(path, "r", encoding="utf-8") as f:
        return f.read()


def _write_atomic(path, text):
    # Replace the file so interrupted writes and hard links cannot damage another copy.
    temporary = NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent, suffix=".tmp", delete=False)
    temporary_path = Path(temporary.name)
    try:
        with temporary:
            temporary.write(text)
        copymode(path, temporary_path)
        temporary_path.replace(path)
    finally:
        temporary_path.unlink(missing_ok=True)


patch_pngdec(env)  # noqa: F821
