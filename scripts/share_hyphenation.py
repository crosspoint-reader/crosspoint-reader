"""Merge the hyphenation tries of all languages into one table that stores equal parts once.

Reads lib/Epub/Epub/hyphenation/generated/hyph-*.trie.h, which the firmware does not compile, and
writes shared-patterns.h beside them. update_hyphenation.sh runs this after refreshing the tries.

The first two characters use direct tables. Subsequent transitions walk shared nodes in flash.
A regular header stores the level count in the top three bits and the child count in the
bottom five. A child count of 31 puts the count just after the levels. A level count
of three means the next byte holds the actual count. Levels are encoded as
distance in characters * 10 + level. Each child has a label token, followed by
a target unless the token also names the target. A combined token with target NONE
leads to the next node. Headers 128..191 and 192..255 denote one child with no levels
and an explicit or immediate target respectively. The low six bits choose the label.

Target tags 0..127 select a common offset. Tags 128..191 give a short forward delta.
Tags 192..223 and 224..251 use one more byte for a forward delta or distance from
the end. Tags 252..255 use two more bytes for a forward delta.
"""

from __future__ import annotations

import pathlib
import re
from collections import Counter

FOLDER = pathlib.Path(__file__).resolve().parents[1] / "lib/Epub/Epub/hyphenation/generated"
NONE = 0xFFFFFFFF


def patterns(data, at, prefix=b""):
    """Walk the original Typst byte trie. Emit complete UTF-8 patterns and their priority digits."""
    header, pos = data[at], at + 1
    count = header & 31
    if count == 31:
        count, pos = data[pos], pos + 1
    stride = max(1, (header >> 5) & 3)
    if header & 128:
        place = int.from_bytes(data[pos : pos + 2], "big")
        start = (place >> 4) - 4
        pos += 2
        levels, cursor = bytearray(), 0
        for code in data[start : start + (place & 15)]:
            end = cursor + code // 10
            assert end <= len(prefix)
            # Decoding each interval also checks both endpoints are codepoint boundaries.
            levels.append(10 * len(prefix[cursor:end].decode()) + code % 10)
            cursor = end
        if levels:
            yield prefix.decode(), bytes(levels)
    targets = pos + count
    for i in range(count):
        raw = data[targets + i * stride : targets + (i + 1) * stride]
        delta = int.from_bytes(raw, "big", signed=stride < 3) - (1 << 23 if stride == 3 else 0)
        yield from patterns(data, at + delta, prefix + data[pos + i : pos + i + 1])


def read_tries(folder: pathlib.Path):
    """Share identical subtrees and encode each distinct codepoint as one byte."""
    nodes, ids, roots = [], {}, {}
    total = 0
    languages = {}
    for path in sorted(folder.glob("hyph-*.trie.h")):
        text = path.read_text()
        data = bytes.fromhex("".join(re.findall(r"0x([0-9A-F]{2}),", text)))
        total += len(data)
        root = int(re.search(r"_patterns = \{\s*0x([0-9A-F]+)u", text)[1], 16)
        languages[path.name[5:7]] = list(patterns(data, root))
    alphabet = sorted({ch for rules in languages.values() for word, _ in rules for ch in word} | {"."})
    if not languages or len(alphabet) >= 256:
        raise ValueError("Expected a pattern alphabet of at most 255 symbols including the boundary dot")
    ids_by_char = {ch: i for i, ch in enumerate(alphabet)}
    index = bytes(ids_by_char.get(chr(i), len(alphabet)) for i in range(ord(alphabet[-1]) + 1))

    def intern(branch):
        edges = tuple((b, intern(branch[b])) for b in sorted(branch) if b >= 0)
        node = branch.get(-1, b""), edges
        if node not in ids:
            ids[node] = len(nodes)
            nodes.append(node)
        return ids[node]

    for lang, rules in languages.items():
        trie = {}
        for word, levels in rules:
            p = trie
            for ch in word:
                p = p.setdefault(ids_by_char[ch], {})
            assert -1 not in p
            p[-1] = levels
        roots[lang] = intern(trie)
    return nodes, roots, total, index


def array(kind: str, name: str, values) -> str:
    lines, line = [], ""
    for value in values:
        item = f"{value}," if value != NONE else "NONE,"
        if len(line) + len(item) > 120:
            lines.append(line)
            line = ""
        line += item
    return f"inline constexpr {kind} {name}[] = {{\n" + "\n".join([*lines, line]) + "\n};\n"


def pack_heads(nodes, roots, order):
    """Place sparse second-character rows in a shared array. Each row starts at a different index.

    Every used slot stores its column. The position minus the column identifies the row,
    so checking the column is sufficient even when the row overlaps its neighbors.
    """
    # Reserve one more column for letters absent from the entire corpus.
    width = max(code for _, edges in nodes for code, _ in edges) + 2
    first, second_index, rows = [NONE] * (len(roots) * width), [], []
    for r, root in enumerate(roots.values()):
        assert not nodes[root][0]
        letters = nodes[root][1]
        counts = Counter(b for _, child in letters for b, _ in nodes[child][1])
        columns = {b: i for i, (b, _) in enumerate(counts.most_common())}
        if len(columns) > 63:
            raise ValueError("Second character table exceeds six-bit columns")
        second_index.extend(columns.get(b, 63) for b in range(width))
        for code, child in letters:
            levels, edges = nodes[child]
            row = [(columns[b], order[t]) for b, t in edges]
            rows.append((r * width + code, levels, row))
    data, starts, occupied, slots = bytearray(), set(), 0, {}
    for key, levels, row in sorted(rows, key=lambda item: -len(item[2])):
        mask = sum(1 << col for col, child in row)
        base = 0
        while base in starts or (mask << base) & occupied:
            base += 1
        starts.add(base)
        occupied |= mask << base
        slots.update({base + col: (col, child) for col, child in row})
        if len(levels) > 2:
            raise ValueError("A single character can have at most two boundary levels")
        first[key] = len(data)
        data += bytes([len(levels) << 5]) + levels + base.to_bytes(2, "little")
    if len(data) >= 65535 or len(first) >= 65536:
        raise ValueError("First character table exceeds 16-bit offsets")
    # A miss in column 62 must still be in bounds, even for the last row.
    second = bytearray(b"\xff" * (3 * (max(starts) + 63)))
    for i, (col, target) in slots.items():
        second[3 * i : 3 * i + 3] = (target << 6 | col).to_bytes(3, "little")
    return width, first, data, second_index, second


def arrange(nodes, roots):
    """Only targets reachable after two characters need full nodes. Keep shared targets near the end."""
    uses = Counter(t for _, edges in nodes for _, t in edges)
    spans = []
    for levels, edges in nodes:
        spans.append(1 + len(levels) + 2 * len(edges) + sum(spans[t] for _, t in edges if uses[t] == 1))
    order, records = {}, []

    def visit(i):
        if i not in order:
            levels, edges = nodes[i]
            # Short subtrees come last so more children are close to their parent.
            children = [(b, visit(t)) for b, t in sorted(edges, key=lambda item: -spans[item[1]])]
            order[i] = len(records)
            children.sort(key=lambda edge: edge[1] == order[i] - 1)
            records.append((levels, children))
        return order[i]

    targets = [t for root in roots.values() for _, a in nodes[root][1] for _, t in nodes[a][1]]
    active = set(targets)
    for i in reversed(range(len(nodes))):
        if i in active:
            active.update(t for _, t in nodes[i][1])
    for i, count in uses.most_common():
        if count >= 3 and i in active:
            visit(i)
    for i in targets:
        visit(i)
    return order, records


def encode(records):
    """Store common label and destination pairs together. -1 stands for the next node."""
    single = bytes(b for b, _ in Counter(e[0][0] for l, e in records if not l and len(e) == 1).most_common(64))
    labels = sorted({b for _, edges in records for b, _ in edges})

    def short(levels, edges):
        return not levels and len(edges) == 1 and edges[0][0] in single

    def pair(i, b, t):
        return b, -1 if t == i - 1 else t

    counts = Counter(pair(i, b, t) for i, (l, e) in enumerate(records) if not short(l, e) for b, t in e)
    pairs = {p: len(labels) + k for k, (p, _) in enumerate(counts.most_common(256 - len(labels)))}
    uses = Counter()
    for i, (levels, edges) in enumerate(records):
        for b, child in edges:
            combined = child == i - 1 if short(levels, edges) else pair(i, b, child) in pairs
            if not combined:
                uses[child] += 1
    common = {child: i for i, (child, _) in enumerate(uses.most_common(128))}
    chunks, ends, size = [], [], 0

    def target(child, pos):
        delta = pos - ends[child]
        if delta < 64:
            return bytes([128 + delta])
        if child in common:
            return bytes([common[child]])
        if ends[child] < 28 * 256:
            return bytes([224 + (ends[child] >> 8), ends[child] & 255])
        if delta < 32 * 256:
            return bytes([192 + (delta >> 8), delta & 255])
        return bytes([252 + (delta >> 16), (delta >> 8) & 255, delta & 255])

    for i, (levels, edges) in enumerate(records):
        if short(levels, edges):
            b, t = edges[0]
            tag = single.index(b)
            chunk = bytes([192 + tag]) if t == i - 1 else bytes([128 + tag]) + target(t, size)
        else:
            assert len(edges) < 256
            tail = b""
            for b, t in reversed(edges):
                key = pair(i, b, t)
                if key in pairs and (key[1] != -1 or not tail):
                    tail = bytes([pairs[key]]) + tail
                else:
                    tail = bytes([labels.index(b)]) + target(t, size + len(tail)) + tail
            header = bytes([min(len(edges), 31) + min(len(levels), 3) * 32])
            if len(levels) >= 3:
                header += bytes([len(levels)])
            chunk = header + levels + (bytes([len(edges)]) if len(edges) >= 31 else b"") + tail
        size += len(chunk)
        ends.append(size)
        chunks.append(chunk)
    offsets = [size - v for v in ends]
    pair_targets = [offsets[ch] if ch >= 0 else NONE for b, ch in pairs]
    letters = bytes(labels + [b for b, ch in pairs])
    return b"".join(reversed(chunks)), offsets, single, [offsets[ch] for ch in common], letters, pair_targets


def verify(nodes, roots, order, packed, heads):
    """Read every stored transition back, including all misses in overlapping rows."""
    table, offsets, single, common, labels, pairs = packed
    width, first, head, second_index, second = heads

    def node(i):
        return offsets[order[i]]

    for r, root in enumerate(roots.values()):
        edges = dict(nodes[root][1])
        for code in range(width):
            start = first[r * width + code]
            if code not in edges:
                assert start == NONE
                continue
            levels, expected = nodes[edges[code]]
            assert head[start] == len(levels) * 32 and head[start + 1 : start + 1 + len(levels)] == levels
            p = start + 1 + len(levels)
            base = int.from_bytes(head[p : p + 2], "little")
            actual = []
            for b in range(width):
                col = second_index[r * width + b]
                if col == 63:
                    continue
                n = 3 * (base + col)
                assert n + 3 <= len(second)
                v = int.from_bytes(second[n : n + 3], "little")
                if v & 63 == col:
                    actual.append((b, v >> 6))
            assert actual == [(b, node(t)) for b, t in expected]

    def read(p):
        v = table[p]
        if v < 128:
            return common[v], p + 1
        if v < 192:
            return p + 1 + v - 128, p + 1
        if v < 224:
            return p + 2 + (v - 192) * 256 + table[p + 1], p + 2
        if v < 252:
            return len(table) - (v - 224) * 256 - table[p + 1], p + 2
        return p + 3 + (v - 252) * 65536 + table[p + 1] * 256 + table[p + 2], p + 3

    for i in order:
        levels, edges = nodes[i]
        tag = table[node(i)]
        p = node(i) + 1
        if tag >= 128:
            destination = p if tag >= 192 else read(p)[0]
            assert (
                not levels and len(edges) == 1 and (single[tag & 63], destination) == (edges[0][0], node(edges[0][1]))
            )
            continue
        count = tag >> 5
        if count == 3:
            count = table[p]
            p += 1
        assert table[p : p + count] == levels
        p += count
        actual = []
        count = tag & 31
        if count == 31:
            count, p = table[p], p + 1
        for _ in range(count):
            b = table[p]
            p += 1
            if b < len(labels) - len(pairs):
                destination, p = read(p)
            else:
                destination = pairs[b - (len(labels) - len(pairs))]
                if destination == NONE:
                    destination = p
            actual.append((labels[b], destination))
        assert sorted(actual) == [(b, node(t)) for b, t in edges]


def main():
    nodes, roots, before, symbols = read_tries(FOLDER)
    order, records = arrange(nodes, roots)
    packed = encode(records)
    table, offsets, single, common, labels, pairs = packed
    if len(table) >= 1 << 18:
        raise ValueError("Shared patterns exceed 18-bit offsets")
    heads = pack_heads(nodes, roots, {i: offsets[j] for i, j in order.items()})
    verify(nodes, roots, order, packed, heads)
    width, first, head, second_index, second = heads
    assert max(symbols) + 1 == width
    text = """#pragma once

#include "Epub/hyphenation/SerializedHyphenationTrie.h"

// Auto-generated by share_hyphenation.py. Pattern licenses and notices in licenses/hyphenation.txt.
namespace hyphenation {
inline constexpr unsigned NONE = 0xFFFFFFFF;
"""
    text += f"inline constexpr unsigned UNKNOWN = {width - 1};\n"
    text += f"inline constexpr unsigned PAIR = {len(labels) - len(pairs)};\n"
    entries = [
        ("uint8_t", "symbol", symbols),
        ("uint16_t", "firstNodes", [65535 if v == NONE else v for v in first]),
        ("uint8_t", "heads", head),
        ("uint8_t", "secondIndex", second_index),
        ("uint8_t", "secondNodes", second),
        ("uint8_t", "singleChildSymbols", single),
        ("uint32_t", "commonNodes", common),
        ("uint8_t", "labels", labels),
        ("uint32_t", "pairs", pairs),
        ("uint8_t", "nodes", table),
    ]
    size = 0
    for kind, name, values in entries:
        # Never emit zero-length C++ arrays for a small language subset.
        values = values or [0]
        text += array(kind, name, values)
        size += len(values) * {"uint8_t": 1, "uint16_t": 2, "uint32_t": 4}[kind]
    for i, name in enumerate(roots):
        text += f"inline constexpr SharedHyphenationPatterns {name}_patterns = {{{i * width}}};\n"
    text += "}  // namespace hyphenation\n"
    (FOLDER / "shared-patterns.h").write_text(text)
    print(f"{len(roots)} languages: {before} bytes of tries, {size} shared")


if __name__ == "__main__":
    main()
