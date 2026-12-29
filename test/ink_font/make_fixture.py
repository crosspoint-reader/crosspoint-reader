"""Generate a shared second style and a companion from the existing OFL test face."""

import struct
import sys
from pathlib import Path

sys.path.insert(0, sys.argv[1])
import han_file  # noqa: E402

output = Path(sys.argv[2])
source = Path(__file__).with_name("latin.inkfont").read_bytes()
bank = han_file.bank(han_file.DATA)
pos, index_size = struct.unpack_from("<II", source, 8)
offset, length = struct.unpack_from("<II", source, 68)
bold, capacity = struct.unpack_from("<II", source, 76)
start, end = struct.unpack_from("<II", source, 100)
records = source[start:end]
family = bytearray(source[:end] + records)
# Each face needs its own index. Sharing changes record lengths in the second copy.
assert capacity >= length
family[pos + bold : pos + bold + length] = source[pos + offset : pos + offset + length]
struct.pack_into("<I", family, 80, length)
struct.pack_into("<I", family, 16, han_file.fnv(family[pos : pos + index_size]))
(output / "han.inkfont").write_bytes(han_file.assemble(bank))
(output / "shared.inkfont").write_bytes(han_file.assemble(bank, family))

# Shift the ASCII range so the first style contains both curly double quotes.
quotes = bytearray(family)
first_range = pos + offset + struct.unpack_from("<I", quotes, pos + offset + 8)[0]
struct.pack_into("<H", quotes, pos + offset + 60, 1)
struct.pack_into("<III", quotes, first_range, 0x201A, 0x2078, 0)
struct.pack_into("<I", quotes, 16, han_file.fnv(quotes[pos : pos + index_size]))
(output / "quotes.inkfont").write_bytes(han_file.assemble(bank, quotes))

# Give the same letters private codepoints so the companion lookup reaches them.
index = bytearray(family[pos + offset : pos + offset + length])
ranges = struct.unpack_from("<I", index, 8)[0]
struct.pack_into("<H", index, 60, 1)
struct.pack_into("<III", index, ranges, 0xE020, 0xE07E, 0)
faces = [(0, (bytes(index), records, b""))]
collection = han_file.assemble(bank, family, companions=faces)
(output / "collection.inkfont").write_bytes(collection)


def paged_bank(tables):
    """Move every contour off the index so even a common character exercises card reads."""
    source, payload = tables
    _, _, symbols, _, count, _, parts, size, _ = struct.unpack_from("<9I", source, 4)
    pages = len(source) - 7 * han_file.BLOCKS - 3
    start = pages - size
    offsets = start - parts - symbols - 2 * count
    locations = struct.unpack_from(f"<{count}H", source, offsets)
    # Compact contours can overlap. Give each one its own complete read window.
    curves = b"".join(source[start + at : min(start + at + 512, pages)].ljust(512, b"\0") for at in locations)
    table = han_file.curve_locations([i * 512 for i in range(count + 1)])
    data = payload + bytes(-len(payload) % 8) + table + curves
    root = bytearray(source[:40] + struct.pack("<I", han_file.fnv(table)) + source[40:offsets])
    root += source[offsets + 2 * count : start] + source[pages:]
    struct.pack_into("<4sI", root, 0, b"HNS2", len(root))
    struct.pack_into("<II", root, 32, len(curves), len(data))
    return bytes(root), data


(output / "paged.inkfont").write_bytes(han_file.assemble(paged_bank(bank), family, companions=faces))
