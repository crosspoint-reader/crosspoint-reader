"""Pin the hi-res icon lookup keys to the SDK's inline rasters.

GfxRenderer::hiResIcon matches by content (memcmp), so the keyboard icon
entries in src/components/icons/hiResIcons.h only take effect while their
key arrays stay byte-identical to the SDK's inline lucide rasters. If the
SDK refreshes an icon's artwork, the memcmp silently stops matching and
the keyboard falls back to blurry per-pixel scaling. This test makes that
drift loud.

Run from the repository root:
    python3 src/components/icons/test/host/run_iconkeys.py
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[5]
SDK_CORE = ROOT / "freeink-sdk/libs/ui/FreeInkUI/include/FreeInkUICore.h"
KEYS = ROOT / "src/components/icons/keyboardIcons.h"
TABLE = ROOT / "src/components/icons/hiResIcons.h"


def array_bytes(text, name):
    """The byte values of `<name>[] = { ... };` in a header, as a list of ints."""
    match = re.search(name + r"\[\]\s*=\s*\{([^}]*)\}", text)
    if not match:
        sys.exit(f"iconkeys: array {name} not found")
    return [int(byte, 16) for byte in re.findall(r"0x[0-9A-Fa-f]+", match.group(1))]


def sdk_bits(text, fn_name):
    """The bits[] array of the SDK's `inline BitmapRef <fn_name>()` accessor."""
    # Match the definition itself, not a call site: from the accessor's
    # opening brace to its bits[] without crossing any other brace.
    match = re.search(r"inline BitmapRef " + fn_name + r"\(\)\s*\{[^{}]*?bits\[\]\s*=\s*\{([^}]*)\}", text)
    if not match:
        sys.exit(f"iconkeys: SDK accessor {fn_name} not found")
    return [int(byte, 16) for byte in re.findall(r"0x[0-9A-Fa-f]+", match.group(1))]


def main():
    sdk = SDK_CORE.read_text()
    keys = KEYS.read_text()
    table = TABLE.read_text()

    cases = [
        ("lucideDeleteIcon28", sdk_bits(sdk, "lucideDeleteIcon28"),
         array_bytes(keys, "icon_keyboard_delete_28_bits"), 112),
        ("lucideArrowBigUpIcon24", sdk_bits(sdk, "lucideArrowBigUpIcon24"),
         array_bytes(keys, "icon_keyboard_shift_24_bits"), 72),
        ("lucideGlobeIcon24", sdk_bits(sdk, "lucideGlobeIcon24"),
         array_bytes(table, "kSdkGlobe24Bits"), 72),
    ]

    failures = 0
    for label, sdk_array, key_array, expected_len in cases:
        print(f"checking {label} key ... ", end="")
        if len(sdk_array) != expected_len or len(key_array) != expected_len:
            print(f"FAIL (lengths {len(sdk_array)}/{len(key_array)}, expected {expected_len})")
            failures += 1
            continue
        mismatch = next((i for i, (a, b) in enumerate(zip(sdk_array, key_array)) if a != b), None)
        if mismatch is not None:
            print(f"FAIL (byte {mismatch}: SDK 0x{sdk_array[mismatch]:02X} vs key 0x{key_array[mismatch]:02X})")
            failures += 1
        else:
            print(f"ok ({expected_len} bytes)")

    if failures:
        sys.exit(f"iconkeys: {failures} key(s) drifted from the SDK rasters; "
                 "the content-match lookup will not find them")
    print("iconkeys: keyboard icon keys byte-identical to the SDK rasters")


main()
