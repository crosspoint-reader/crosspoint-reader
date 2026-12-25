#!/usr/bin/env python3
"""Build the book-format modules (docs/book-modules.md).

  modules/build.py                 every module, for the ESP32-S3
  modules/build.py pdf fb2         only these
  modules/build.py --host          native shared libraries, for the host tests

Output: build/modules/<target>/. Third-party sources are downloaded once to
build/modules/deps and checked against modules/deps.json.
"""

import argparse
import concurrent.futures
import hashlib
import json
import os
import re
import shutil
import ssl
import struct
import subprocess
import sys
import tarfile
import urllib.request
import zlib
from pathlib import Path

MODULES = Path(__file__).resolve().parent
ROOT = MODULES.parent
OUT = ROOT / "build" / "modules"
ABI_DIR = ROOT / "lib" / "BookModule"

MAGIC, ABI_VERSION, ARCH_ESP32S3, MAX_MEMORY = (
    int(re.search(rf"#define CPM_{name} (\w+?)u\b", (ABI_DIR / "BookModuleAbi.h").read_text())[1], 0)
    for name in ("FILE_MAGIC", "ABI_VERSION", "ARCH_ESP32S3", "MAX_MEMORY_BYTES"))
HEADER = struct.Struct("<IHHIIIIII16s16s")
LINK_BASE = 0x3D000000
OTHER_BASE = 0x3D151510  # any 16-byte aligned address; every digit moves
CHECK_BASE = 0x3C2A3B40
OFFSET_MASK = 0x01FFFFFF  # the code and data buses share these address bits

WARNINGS = ["-Wall", "-Wextra", "-Werror"]
DEVICE_FLAGS = ["-O2", "-mlongcalls", "-mdisable-hardware-atomics", "-ffunction-sections", "-fdata-sections",
                "-fno-jump-tables", "-fno-common", "-DCPM_DEVICE=1", "-DCPM_OWN_HEAP=1", "-D_GNU_SOURCE",
                "-fstack-usage"]
HOST_FLAGS = ["-O1", "-g", "-fPIC", "-fno-omit-frame-pointer", "-fvisibility=hidden"]
MAX_STACK_FRAME = 20 * 1024
CXX_FLAGS = ["-std=gnu++2a", "-fno-exceptions", "-fno-rtti", "-fno-threadsafe-statics", "-fno-use-cxa-atexit"]


def fetch(name):
    """Return the unpacked source folder of a pinned dependency."""
    dep = json.loads((MODULES / "deps.json").read_text())[name]
    patch = (MODULES / dep["patch"]).read_bytes() if "patch" in dep else b""
    folder = OUT / "deps" / f"{name}-{hashlib.sha256(dep['sha256'].encode() + patch).hexdigest()[:12]}"
    if folder.is_dir():
        return folder
    print(f"  GET {dep['url']}")
    # Some proxy certificates fail the strict form check that Python 3.13 added; the chain is still verified.
    context = ssl.create_default_context()
    context.verify_flags &= ~ssl.VERIFY_X509_STRICT
    with urllib.request.urlopen(dep["url"], timeout=120, context=context) as response:
        data = response.read()
    if hashlib.sha256(data).hexdigest() != dep["sha256"]:
        sys.exit(f"{name}: checksum mismatch, not using {dep['url']}")
    partial = folder.with_suffix(f".{os.getpid()}")
    partial.mkdir(parents=True)
    if dep["url"].endswith(".tar.gz"):
        archive = partial / "archive.tar.gz"
        archive.write_bytes(data)
        with tarfile.open(archive) as tar:
            tar.extractall(partial / "x", filter="data")
        archive.unlink()
        (top,) = (partial / "x").iterdir()
        if patch:
            subprocess.run(["patch", "-p1", "--fuzz=0", "--quiet", "-d", top], input=patch, check=True)
        source = top
    else:
        (partial / dep["url"].rsplit("/", 1)[1]).write_bytes(data)
        source = partial
    try:
        source.rename(folder)
    except OSError:  # another build was faster
        if not folder.is_dir():
            raise
    shutil.rmtree(partial, ignore_errors=True)
    return folder


def find_toolchain():
    override = os.environ.get("CPM_TOOLCHAIN")
    candidates = [Path(override)] if override else sorted(
        Path.home().glob(".platformio*/packages/toolchain-xtensa-esp-elf/bin"))
    for folder in candidates:
        if (folder / "xtensa-esp32s3-elf-gcc").exists():
            print(f"  {folder}")
            return str(folder / "xtensa-esp32s3-elf-")
    sys.exit("ESP32-S3 toolchain not found. Build an S3 firmware target once with pio, or set CPM_TOOLCHAIN.")


def run(command):
    result = subprocess.run([str(part) for part in command], capture_output=True, text=True)
    if result.returncode:
        sys.exit(f"{' '.join(map(str, command))}\n{result.stdout}{result.stderr}")
    if result.stderr.strip():
        print(result.stderr, file=sys.stderr)


def compile_jobs(module, config, prefix, flags, objects):
    """List (command, object) pairs for one module."""
    folder = MODULES / module
    includes = [ABI_DIR, MODULES / "sdk", folder]
    sources = [(MODULES / "sdk" / name, WARNINGS) for name in ("Runtime.cpp", "Libc.c")]
    sources += [(folder / name, WARNINGS) for name in config["sources"]]
    for name, path in config.get("embed", {}).items():
        # Read as `extern const uint8_t embedded_<name>[], embedded_<name>_end[];`
        listing = objects / f"embed-{name}.S"
        listing.write_text(f'.section .rodata.embedded_{name}, "a"\n.balign 4\n'
                           f'.global embedded_{name}, embedded_{name}_end\n'
                           f'embedded_{name}: .incbin "{folder / path}"\nembedded_{name}_end:\n.balign 4\n')
        sources.append((listing, []))
    for name, dep in config.get("deps", {}).items():
        base = ROOT / dep["path"] if "path" in dep else fetch(name)
        includes += [base / item for item in dep.get("include", ["."])]
        sources += [(base / item, ["-w"]) for item in dep.get("sources", [])]
    defines = [f"-D{item}" for item in config.get("defines", [])]
    jobs = []
    for index, (source, extra) in enumerate(sources):
        cxx = source.suffix == ".cpp"
        target = objects / f"{index:02}-{source.stem}.o"
        jobs.append(([prefix + ("g++" if cxx else "gcc"), *flags, *(CXX_FLAGS if cxx else ["-std=gnu11"]), *extra,
                      *defines, *(f"-I{item}" for item in includes), "-c", source, "-o", target], target))
    return jobs


def read_image(elf):
    """Return (image, memory size, entry offset) of a linked module."""
    data = elf.read_bytes()
    entry, _, section_table = struct.unpack_from("<III", data, 24)
    entry_size, count, _ = struct.unpack_from("<HHH", data, 46)
    parts, memory = [], 0
    for index in range(count):
        _, kind, flags, address, offset, size = struct.unpack_from("<IIIIII", data, section_table + index * entry_size)
        if not flags & 2 or not size:  # SHF_ALLOC
            continue
        start = address & OFFSET_MASK
        memory = max(memory, start + size)
        if kind != 8:  # SHT_NOBITS
            parts.append((start, data[offset:offset + size]))
    first = min(start for start, _ in parts)
    image = bytearray(max(start + len(part) for start, part in parts) - first)
    for start, part in parts:
        image[start - first:start - first + len(part)] = part
    image += bytes(-len(image) % 4)
    return bytes(image), (memory - first + 15) & ~15, (entry & OFFSET_MASK) - first


def find_rom_library(prefix):
    """ESP-IDF's library with a longjmp() that is safe when a task switch interrupts it; newlib's is not."""
    override = os.environ.get("CPM_ROM_LIBRARY")
    path = Path(override) if override else (
        Path(prefix).parents[2] / "framework-arduinoespressif32-libs/esp32s3/lib/libesp_rom.a")
    if not path.exists():
        sys.exit(f"{path} not found. Build an S3 firmware target once with pio, or set CPM_ROM_LIBRARY.")
    return path


def link(prefix, objects, elf, base):
    run([prefix + "g++", "-nostartfiles", "-static", "-Wl,--gc-sections", "-Wl,--no-warn-rwx-segments",
         f"-Wl,--defsym=CPM_BASE={base:#x}", "-Wl,-z,max-page-size=16", f"-T{MODULES / 'sdk' / 'module.ld'}", *objects,
         "-Wl,--wrap=longjmp", find_rom_library(prefix), "-Wl,--start-group", "-lc", "-lm", "-lgcc", "-Wl,--end-group", f"-Wl,-Map={elf.with_suffix('.map')}", "-o",
         elf])
    return read_image(elf)


def check_code(name, prefix, objects, elf):
    """Stop without ESP-IDF's longjmp(), or at a function that needs more stack than the firmware's worker can spare."""
    linked = subprocess.run([prefix + "nm", elf], capture_output=True, text=True, check=True).stdout
    # newlib's stays in the image as a neighbor of setjmp(), but --wrap leaves no call to it.
    if not re.search(r" T __wrap_longjmp$", linked, re.M):
        sys.exit(f"{name}: not linked with ESP-IDF's longjmp()")
    for path in objects:
        usage = path.with_suffix(".su")
        for line in usage.read_text().splitlines() if usage.exists() else ():
            place, size, _ = line.split("\t")
            if int(size) > MAX_STACK_FRAME and re.findall(r"\w+", place.split("(")[0])[-1] in linked:
                sys.exit(f"{name}: {place} needs {size} bytes of stack")


def pack(name, version, prefix, objects, work, out):
    """Link at three addresses. Two give the relocation list, the third proves it."""
    bases = (LINK_BASE, OTHER_BASE, CHECK_BASE)
    with concurrent.futures.ThreadPoolExecutor() as pool:
        links = list(pool.map(lambda base: link(prefix, objects, work / f"{name}-{base:x}.elf", base), bases))
    check_code(name, prefix, objects, work / f"{name}-{LINK_BASE:x}.elf")
    (image, memory, entry), (other, *_), (check, *_) = links
    if not len(image) == len(other) == len(check):
        sys.exit(f"{name}: the layout depends on the load address")
    if memory > MAX_MEMORY:
        sys.exit(f"{name}: {memory:,} bytes, the firmware loads up to {MAX_MEMORY:,}")
    words = memoryview(image).cast("I")
    moved = memoryview(other).cast("I")
    relocations = [index for index, word in enumerate(words) if word != moved[index]]

    def relocated(base):
        result = bytearray(image)
        view = memoryview(result).cast("I")
        for index in relocations:
            view[index] = (view[index] + base - LINK_BASE) & 0xFFFFFFFF
        return bytes(result)

    if relocated(OTHER_BASE) != other or relocated(CHECK_BASE) != check:
        sys.exit(f"{name}: an address is not a plain 32-bit word; the loader cannot relocate it")
    body = image + struct.pack(f"<{len(relocations)}I", *(index * 4 for index in relocations))
    header = HEADER.pack(MAGIC, ABI_VERSION, ARCH_ESP32S3, LINK_BASE, len(image), memory, entry, len(relocations),
                         zlib.crc32(body), name.encode(), version.encode())
    path = out / f"{name}.cpm"
    path.write_bytes(header + body)
    print(f"  {path.relative_to(ROOT)}: {path.stat().st_size:,} bytes, {memory:,} in PSRAM, "
          f"{len(relocations):,} relocations")


def main():
    names = sorted(path.parent.name for path in MODULES.glob("*/module.json"))
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("modules", nargs="*", metavar="module", help=", ".join(names))
    parser.add_argument("--host", action="store_true", help="build native shared libraries")
    parser.add_argument("--sanitize", action="store_true", help="with --host: address and undefined-behavior checks")
    args = parser.parse_args()
    unknown = set(args.modules) - set(names)
    if unknown:
        parser.error(f"unknown module: {', '.join(sorted(unknown))}")

    target = "host" if args.host else "esp32s3"
    out = OUT / target
    prefix = os.environ.get("CPM_HOST_PREFIX", "") if args.host else find_toolchain()
    flags = list(HOST_FLAGS if args.host else DEVICE_FLAGS)
    if args.sanitize:
        flags += ["-fsanitize=address,undefined", "-fno-sanitize=alignment"]
    elif args.host:
        # The module must use its own malloc(), not the one of the program that loads it.
        flags += ["-DCPM_OWN_HEAP=1", "-Wl,-Bsymbolic"]

    configs = {name: json.loads((MODULES / name / "module.json").read_text()) for name in args.modules or names}
    jobs = {}
    for name, config in configs.items():
        objects = out / "obj" / name
        shutil.rmtree(objects, ignore_errors=True)
        objects.mkdir(parents=True)
        jobs[name] = compile_jobs(name, config, prefix, flags, objects)
    with concurrent.futures.ThreadPoolExecutor(max(1, (os.cpu_count() or 2) - 2)) as pool:
        list(pool.map(run, [command for module in jobs.values() for command, _ in module]))
    for name, config in configs.items():
        objects = [target for _, target in jobs[name]]
        if args.host:
            path = out / f"{name}.so"
            run([prefix + "g++", "-shared", *flags, *objects, "-lm", "-o", path])
            print(f"  {path.relative_to(ROOT)}")
        else:
            pack(name, config["version"], prefix, objects, out / "obj" / name, out)


if __name__ == "__main__":
    main()
