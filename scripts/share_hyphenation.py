#!/usr/bin/env python3
"""Merge the hyphenation tries of all languages into one table that stores equal parts once.

Reads lib/Epub/Epub/hyphenation/generated/hyph-*.trie.h, which the firmware does not compile, and
writes shared-patterns.h beside them. update_hyphenation.sh runs this after refreshing the tries.

A node is stored as
  header   0-191: number of levels * 32 + number of children
           192-255: no levels and one child, which follows directly. Its byte is
           singleChildBytes[header - 192].
  levels   one byte each: distance * 10 + level, as in the tries
  children sorted by byte. With four or more, all bytes come first and then all targets.
           Otherwise each byte is followed by its target.
A target is
  0-127    commonNodes[value]
  128-191  a node value - 128 bytes after the target
  192-251  the same, (value - 192) * 256 + next byte
  252-255  the same, (value - 252) * 65536 + next two bytes, high byte first

The first two bytes of a match are looked up directly. For language row r and bytes a and b
  first = firstNodes[r + byteIndex[a]]                      node in the low 18 bits, base above them
  second = secondNodes[base + secondIndex[r + byteIndex[b]]]
"""

from __future__ import annotations

import pathlib
import re
import sys
from collections import Counter

FOLDER = pathlib.Path(__file__).resolve().parents[1] / "lib/Epub/Epub/hyphenation/generated"
COMMON = 128
NEAR = 64
SINGLE = 192
NONE = 0xFFFFFFFF
NODE_BITS = 18

Node = tuple[bytes, tuple[tuple[int, int], ...]]  # Levels, then (byte, child id)


def read_tries(folder: pathlib.Path) -> tuple[list[Node], dict[str, int], int]:
    """Return the distinct nodes, children before parents, the root of each language and the size read."""
    nodes: list[Node] = []
    ids: dict[Node, int] = {}
    roots = {}
    total = 0
    for path in sorted(folder.glob("hyph-*.trie.h")):
        text = path.read_text()
        data = bytes.fromhex("".join(re.findall(r"0x([0-9A-F]{2}),", text)))
        total += len(data)
        done: dict[int, int] = {}

        def visit(at: int) -> int:
            if at in done:
                return done[at]
            header, pos = data[at], at + 1
            count = header & 31
            if count == 31:
                count, pos = data[pos], pos + 1
            stride = max(1, (header >> 5) & 3)
            levels = b""
            if header & 128:
                place = int.from_bytes(data[pos : pos + 2], "big")
                start = (place >> 4) - 4
                levels, pos = data[start : start + (place & 15)], pos + 2
            targets = pos + count
            edges = []
            for i in range(count):
                raw = data[targets + i * stride : targets + (i + 1) * stride]
                delta = int.from_bytes(raw, "big", signed=stride < 3) - (1 << 23 if stride == 3 else 0)
                edges.append((data[pos + i], visit(at + delta)))
            node = (levels, tuple(sorted(edges)))
            if node not in ids:
                ids[node] = len(nodes)
                nodes.append(node)
            done[at] = ids[node]
            return ids[node]

        roots[path.name[5:7]] = visit(int(re.search(r"_patterns = \{\s*0x([0-9A-F]+)u", text)[1], 16))
    return nodes, roots, total


def encode(nodes: list[Node]) -> tuple[bytes, list[int], bytes, list[int]]:
    """Return the table, the address of each node, singleChildBytes and commonNodes."""
    uses = Counter(child for _, edges in nodes for _, child in edges)
    common = {child: i for i, (child, _) in enumerate(uses.most_common(COMMON))}
    single = bytes(b for b, _ in Counter(b for _, edges in nodes for b, _ in edges).most_common(256 - SINGLE))

    # Built from the last node to the first, so every child already has a place.
    chunks: list[bytes] = []
    from_end: list[int] = []
    size = 0
    for i, (levels, edges) in enumerate(nodes):
        if not levels and len(edges) == 1 and edges[0][1] == i - 1 and edges[0][0] in single:
            chunk = bytes([SINGLE + single.index(edges[0][0])])
        else:
            assert len(levels) < 6 and len(edges) < 32
            split = len(edges) >= 4
            tail = b""
            for byte, child in reversed(edges):
                delta = size + len(tail) - from_end[child]
                if delta < NEAR:
                    target = bytes([COMMON + delta])
                elif child in common:
                    target = bytes([common[child]])
                elif delta < (252 - SINGLE) * 256:
                    target = bytes([SINGLE + (delta >> 8), delta & 255])
                else:
                    target = bytes([252 + (delta >> 16), (delta >> 8) & 255, delta & 255])
                tail = (b"" if split else bytes([byte])) + target + tail
            head = bytes(b for b, _ in edges) if split else b""
            chunk = bytes([len(levels) * 32 + len(edges)]) + levels + head + tail
        size += len(chunk)
        chunks.append(chunk)
        from_end.append(size)
    return b"".join(reversed(chunks)), [size - v for v in from_end], single, [size - from_end[c] for c in common]


def verify(nodes: list[Node], table: bytes, address: list[int], single: bytes, common: list[int]) -> None:
    """Read every node back the way the firmware does."""
    for i, (levels, edges) in enumerate(nodes):
        pos = address[i]
        header, pos = table[pos], pos + 1
        if header >= SINGLE:
            assert (levels, edges) == (b"", ((single[header - SINGLE], i - 1),)) and address[i - 1] == pos
            continue
        count = header & 31
        assert table[pos : pos + (header >> 5)] == levels and count == len(edges)
        pos += header >> 5
        if count >= 4:
            assert table[pos : pos + count] == bytes(b for b, _ in edges)
            pos += count
        for byte, child in edges:
            if count < 4:
                assert table[pos] == byte
                pos += 1
            value, pos = table[pos], pos + 1
            if value < COMMON:
                at = common[value]
            elif value < SINGLE:
                at = pos + value - COMMON
            elif value < 252:
                at, pos = pos + 1 + (value - SINGLE) * 256 + table[pos], pos + 1
            else:
                at = pos + 2 + (value - 252) * 65536 + table[pos] * 256 + table[pos + 1]
                pos += 2
            assert at == address[child]


def array(kind: str, name: str, values) -> str:
    lines, line = [], ""
    for value in values:
        item = f"{value}," if value != NONE else "NONE,"
        if len(line) + len(item) > 120:
            lines.append(line)
            line = ""
        line += item
    return f"inline constexpr {kind} {name}[] = {{\n" + "\n".join([*lines, line]) + "\n};\n"


def main() -> None:
    sys.setrecursionlimit(10000)
    nodes, roots, before = read_tries(FOLDER)
    table, address, single, common = encode(nodes)
    verify(nodes, table, address, single, common)
    assert len(table) < 1 << NODE_BITS

    used = sorted({byte for _, edges in nodes for byte, _ in edges})
    row = len(used) + 1  # The last column is for bytes no pattern has
    byte_index = [used.index(b) if b in used else len(used) for b in range(256)]
    first, second, second_index = [], [], []
    for root in roots.values():
        assert not nodes[root][0]
        edges = dict(nodes[root][1])
        columns = sorted({byte for child in edges.values() for byte, _ in nodes[child][1]})
        second_index += [columns.index(b) if b in columns else len(columns) for b in [*used, -1]]
        for byte in [*used, -1]:
            if byte not in edges:
                first.append(NONE)
                continue
            children = dict(nodes[edges[byte]][1])
            first.append(len(second) << NODE_BITS | address[edges[byte]])
            second += [address[children[b]] if b in children else NONE for b in [*columns, -1]]
    assert len(second) < 1 << (32 - NODE_BITS)

    text = """#pragma once

#include "Epub/hyphenation/SerializedHyphenationTrie.h"

// Auto-generated by share_hyphenation.py, which describes the format. Do not edit manually.
// Pattern licenses and copyright notices: licenses/hyphenation.txt.
namespace hyphenation {
inline constexpr uint32_t NONE = 0xFFFFFFFF;
"""
    text += f"inline constexpr unsigned NODE_BITS = {NODE_BITS};\n"
    text += array("uint8_t", "byteIndex", byte_index)
    text += array("uint32_t", "firstNodes", first)
    text += array("uint8_t", "secondIndex", second_index)
    text += array("uint32_t", "secondNodes", second)
    text += array("uint8_t", "singleChildBytes", single)
    text += array("uint32_t", "commonNodes", common)
    text += array("uint8_t", "nodes", table)
    for i, name in enumerate(roots):
        text += f"inline constexpr SharedHyphenationPatterns {name}_patterns = {{{i * row}}};\n"
    text += "}  // namespace hyphenation\n"
    (FOLDER / "shared-patterns.h").write_text(text)
    after = 256 + len(second_index) + 4 * (len(first) + len(second) + len(common)) + len(single) + len(table)
    print(f"{len(roots)} languages: {before} bytes of tries, {after} shared")


if __name__ == "__main__":
    main()
