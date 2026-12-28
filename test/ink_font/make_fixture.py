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

# Give the same letters private codepoints so the companion lookup reaches them.
index = bytearray(family[pos + offset : pos + offset + length])
ranges = struct.unpack_from("<I", index, 8)[0]
struct.pack_into("<H", index, 60, 1)
struct.pack_into("<III", index, ranges, 0xE020, 0xE07E, 0)
faces = [(0, (bytes(index), records, b""))]
collection = han_file.assemble(bank, family, companions=faces)
(output / "collection.inkfont").write_bytes(collection)
