# Hypher Binary Tries

The per-language tries produced by [Typst’s `hypher`](https://github.com/typst/hypher)
are inputs to the hyphenation generator. The firmware reads
one shared table for all enabled languages.

## File layout

Each `.bin` blob is a single self-contained automaton:

```
uint32_t root_addr_be;  // big-endian offset of the root node
uint8_t  levels[];      // shared "levels" tape (dist/score pairs)
uint8_t  nodes[];       // node records packed back-to-back
```

The size of the `levels` tape is implicit. Individual nodes reference slices
inside that tape via 12-bit offsets, so no additional pointers are required.

### Node encoding

Every node starts with a single control byte:

- Bit 7 – set when the node stores scores (`levels`).
- Bits 5-6 – stride of the target deltas (1, 2, or 3 bytes, big-endian).
- Bits 0-4 – transition count (values ≥ 31 spill into an extra byte).

If the `levels` flag is set, two more bytes follow. Together they encode a
12-bit offset into the global `levels` tape and a 4-bit length. Each byte in the
levels tape packs a distance/score pair as `dist * 10 + score`, where `dist`
counts how many UTF-8 bytes we advanced since the previous digit.

After the optional levels header come the transition labels (one byte per edge)
followed by the signed target deltas. Targets are stored as relative offsets
from the current node address. Deltas up to ±128 fit in a single byte, larger
distances grow to 2 or 3 bytes.

## Building the shared table

`scripts/generate_hyphenation_trie.py` turns the per-language binary files
into `hyph-*.trie.h` under `lib/Epub/Epub/hyphenation/generated/`.
`scripts/share_hyphenation.py` converts the UTF-8 byte paths to character
symbols, merges equal subtrees and writes `shared-patterns.h`. Only this
shared header is compiled into the firmware. Its scores use distances in
characters. See the generator for the exact encoding.

Run the following command to refresh the inputs and rebuild the table.

```sh
./scripts/update_hyphenation.sh
```
