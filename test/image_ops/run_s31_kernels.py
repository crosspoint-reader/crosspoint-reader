#!/usr/bin/env python3
"""Run the ESP32-S31 kernels' assembly in a small interpreter and check their output.

Instructions follow the operation tables of the ESP32-P4 Technical Reference Manual, chapter 4.
Where the manual leaves room, the stricter reading is used: right shifts fill with the sign bit in
one run and with zeros in another, and a left shift that loses bits is an error.
"""
from pathlib import Path
import random
import re

ARCH = Path(__file__).resolve().parents[2] / "lib/ImageOps/src/arch/esp32s31"
ADDRESS_REGISTERS = {f"a{i}" for i in range(6)} | {"s0", "s1", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"}
random.seed(31)


def load_functions():
    functions, macros = {}, {}
    for path in sorted(ARCH.glob("*.S")):
        body = macro = None
        for line in path.read_text().splitlines():
            line = line.split("//")[0].strip()
            if not line or line[0] == "#":
                continue
            words = line.replace(",", " ").split()
            if words[0] == ".macro":
                macro = (words[2:], [])
                macros[words[1]] = macro
            elif words[0] == ".endm":
                macro = None
            elif macro:
                macro[1].append(words)
            elif re.fullmatch(r"\w+:", line) and not line[0].isdigit():
                body = functions[line[:-1]] = []
            elif words[0][0] == ".":
                continue
            elif words[0] in macros:
                names, lines = macros[words[0]]
                values = {"\\" + name: value for name, value in zip(names, words[1:])}
                body.extend([values.get(word, word) for word in expanded] for expanded in lines)
            else:
                body.append(words)
    return functions


class Machine:
    def __init__(self, signed_fill):
        self.memory, self.signed_fill = {}, signed_fill

    def write(self, address, data):
        self.memory.update((address + i, value) for i, value in enumerate(data))

    def read(self, address, count):
        return [self.memory[address + i] for i in range(count)]

    def line(self, address, count=16):
        """An aligned load. Bytes nobody wrote are allowed next to valid ones, never a whole line of them."""
        address -= address % count
        found = [self.memory.get(address + i) for i in range(count)]
        assert any(value is not None for value in found), "read outside the input"
        return [random.randrange(256) if value is None else value for value in found]

    def run(self, code, *arguments):
        # Registers the caller does not set hold garbage.
        q = [[random.randrange(256) for _ in range(16)] for _ in range(8)]
        x = {f"a{i}": value for i, value in enumerate(arguments)}
        shift = byte_shift = accumulators = None
        stored, position, steps = set(), 0, 0

        def words_of(register):
            return [int.from_bytes(bytes(register[i:i + 4]), "little") for i in range(0, 16, 4)]

        def from_words(words):
            return [byte for word in words for byte in word.to_bytes(4, "little")]

        while code[position][0] != "ret":
            op, *args = code[position]
            position += 1
            steps += 1
            if op == "0:":
                continue
            if op == "li":
                x[args[0]] = int(args[1])
                continue
            if op == "addi":
                x[args[0]] = x[args[1]] + int(args[2])
                continue
            if op == "srli":
                x[args[0]] = x[args[1]] >> int(args[2])
                continue
            if op == "bnez":
                if x[args[0]]:
                    position = max(i for i in range(position) if code[i][0] == "0:")
                continue
            assert op.startswith("esp."), op
            op = op[4:]
            assert all(arg in ADDRESS_REGISTERS for arg in args if arg[0] in "ats"), args
            r = [int(arg[1]) if re.fullmatch("q[0-7]", arg) else None for arg in args]
            if op in ("vld.128.ip", "ld.128.usar.ip"):
                q[r[0]] = self.line(x[args[1]])
                if "usar" in op:
                    byte_shift = x[args[1]] % 16
                x[args[1]] += int(args[2])
            elif op in ("vld.h.64.ip", "vld.l.64.ip"):
                half = 8 if ".h." in op else 0
                q[r[0]] = q[r[0]][:]
                q[r[0]][half:half + 8] = self.line(x[args[1]], 8)
                x[args[1]] += int(args[2])
            elif op == "vldbc.8.ip":
                q[r[0]] = self.read(x[args[1]], 1) * 16
                x[args[1]] += int(args[2])
            elif op == "vst.128.ip":
                assert x[args[1]] % 16 == 0, "misaligned store"
                self.write(x[args[1]], q[r[0]])
                stored.update(range(x[args[1]], x[args[1]] + 16))
                x[args[1]] += int(args[2])
            elif op == "movx.w.sar":
                shift = x[args[0]]
            elif op == "src.q":
                q[r[0]] = (q[r[1]] + q[r[2]])[byte_shift:byte_shift + 16]
            elif op in ("andq", "orq", "xorq"):
                combine = {"andq": int.__and__, "orq": int.__or__, "xorq": int.__xor__}[op]
                q[r[0]] = [combine(a, b) for a, b in zip(q[r[1]], q[r[2]])]
            elif op == "vadd.s8":
                signed = [[v - 256 if v > 127 else v for v in q[i]] for i in r[1:]]
                q[r[0]] = [max(-128, min(127, a + b)) & 255 for a, b in zip(*signed)]
            elif op == "vsr.u32":
                fill = [(0xFFFFFFFF << (32 - shift)) & 0xFFFFFFFF if self.signed_fill and w >> 31 else 0
                        for w in words_of(q[r[1]])]
                q[r[0]] = from_words([w >> shift | f for w, f in zip(words_of(q[r[1]]), fill)])
            elif op == "vsl.u32":
                shifted = [w << shift for w in words_of(q[r[1]])]
                assert max(shifted) < 2**32, "a left shift lost bits"
                q[r[0]] = from_words(shifted)
            elif op.startswith(("vzip.", "vunzip.")):
                size = int(op.split(".")[1]) // 8
                both = q[r[0]] + q[r[1]]
                items = [both[i:i + size] for i in range(0, 32, size)]
                half = len(items) // 2
                if op.startswith("vzip"):
                    items = [item for pair in zip(items[:half], items[half:]) for item in pair]
                else:
                    items = items[::2] + items[1::2]
                both = [byte for item in items for byte in item]
                q[r[0]], q[r[1]] = both[:16], both[16:]
            elif op == "vunzipt.8":
                every = q[r[0]] + q[r[1]] + q[r[2]]
                for start in range(3):
                    q[r[start]] = every[start::3]
            elif op == "zero.qacc":
                accumulators = [0] * 16
            elif op == "vmulas.u8.qacc":
                accumulators = [t + a * b for t, a, b in zip(accumulators, q[r[0]], q[r[1]])]
            elif op == "srcmb.u8.qacc":
                accumulators = [min(255, t >> x[args[1]]) for t in accumulators]
                q[r[0]] = accumulators[:]
            else:
                raise NotImplementedError(op)
        return stored, steps


def random_bytes(count):
    kind = random.randrange(4)
    if kind == 0:
        return [random.choice((0, 255)) for _ in range(count)]
    return [random.randrange(256) for _ in range(count)]


FUNCTIONS = load_functions()
IN, OUT, EXTRA = 0x1000, 0x8000, 0xC000


def check(name, source, expected, extra, blocks=None, offset=0):
    for signed_fill in (False, True):
        machine = Machine(signed_fill)
        machine.write(IN + offset, source)
        machine.write(EXTRA, extra[0])
        if len(extra) > 1:
            machine.write(EXTRA + 0x100, extra[1])
        arguments = [IN + offset, OUT] + ([blocks] if blocks else []) + [EXTRA + 0x100 * i for i in range(len(extra))]
        stored, steps = machine.run(FUNCTIONS[name], *arguments)
        assert machine.read(OUT, len(expected)) == expected, name
        assert stored == set(range(OUT, OUT + len(expected))), f"{name}: stored outside the output"
    return steps


def words(*values):
    return [byte for value in values for _ in range(4) for byte in value.to_bytes(4, "little")]


def planes(levels):
    return [sum((levels[row * 8 + column] >> bit & 1) << (7 - row) for row in range(8))
            for bit in (0, 1) for column in range(8)]


BAYER = ((0, 8, 2, 10), (12, 4, 14, 6), (3, 11, 1, 9), (15, 7, 13, 5))
steps = {}
for _ in range(400):
    blocks = random.randrange(1, 4)

    row, phase = random.choice(BAYER), random.randrange(4)
    offsets = [(row[(phase + i) % 4] - 8) * 5 for i in range(16)]
    source = random_bytes(16 * blocks)
    steps["Bayer, 16 pixels"] = check(
        "imageOpsBayerSpanBlocks", source,
        [max(0, min(255, value + offsets[i % 16])) >> 6 for i, value in enumerate(source)],
        ([value & 255 for value in offsets], [128] * 16 + [3] * 16), blocks)

    weights = random.choice(((77, 150, 29), (29, 150, 77)))
    table = [byte for weight in (weights[0], weights[1] - 256, weights[2], 1)
             for byte in (weight & 0xFFFF).to_bytes(2, "little") * 8]
    source = random_bytes(48 * blocks)
    steps["RGB24, 16 pixels"] = check(
        "imageOpsRgb24GrayBlocks", source,
        [sum(w * v for w, v in zip(weights, source[i:i + 3])) >> 8 for i in range(0, len(source), 3)],
        (table,), blocks, offset=random.randrange(16))

    for bits in (1, 2, 4):
        source, mask = random_bytes(16 * blocks), (1 << bits) - 1
        steps[f"{8 // bits * 16} indices of {bits} bit"] = check(
            f"imageOpsUnpackIndex{bits}", source,
            [value >> shift & mask for value in source for shift in range(8 - bits, -1, -bits)],
            ([mask] * 16,), blocks)

    levels = [value & 3 for value in random_bytes(64)]
    steps["8x8 levels"] = check(
        "imageOpsLevelTilePlanes", levels, planes(levels),
        (words(0x000F000F, 0x000000FF, 0x55555555, 0x33333333, 0x0F0F0F0F, 0x00FF00FF),))
    # Two packed bytes for each row; the kernel takes all first bytes, then all second ones.
    packed = [sum(levels[row * 8 + half * 4 + i] << (6 - 2 * i) for i in range(4))
              for half in (0, 1) for row in range(8)]
    steps["8x8 packed"] = check(
        "imageOpsPackedTilePlanes", packed, planes(levels),
        (words(0x00330033, 0x00000F0F, 0x55555555, 0x33333333, 0x0F0F0F0F),))

assert len(FUNCTIONS) == 7, "a kernel has no test"
print("PASS: ESP32-S31 kernels, interpreted from their assembly")
