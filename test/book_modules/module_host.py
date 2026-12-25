"""Run a book-format module on the host, the way the firmware does.

Build the modules first: modules/build.py --host [--sanitize]
"""

import ctypes as c
import shutil
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HOST_MODULES = ROOT / "build" / "modules" / "host"
ABI_VERSION = 1
STATUS = ("ok", "unsupported", "damaged", "protected", "no memory", "I/O error", "not found", "stopped")
METADATA = ("title", "author", "language", "cover", "stylesheets")

Alloc = c.CFUNCTYPE(c.c_void_p, c.c_size_t)
Release = c.CFUNCTYPE(None, c.c_void_p)
Log = c.CFUNCTYPE(None, c.c_char_p)
ShouldStop = c.CFUNCTYPE(c.c_bool, c.c_void_p)
ReadAt = c.CFUNCTYPE(c.c_int32, c.c_void_p, c.c_uint32, c.c_void_p, c.c_uint32)
Write = c.CFUNCTYPE(c.c_bool, c.c_void_p, c.c_void_p, c.c_uint32)
Load = c.CFUNCTYPE(c.c_uint32, c.c_void_p, c.c_uint32, c.c_void_p, c.c_uint32)
OnMetadata = c.CFUNCTYPE(None, c.c_void_p, c.c_int, c.c_char_p)
OnSpine = c.CFUNCTYPE(None, c.c_void_p, c.c_char_p, c.c_uint32)
OnToc = c.CFUNCTYPE(None, c.c_void_p, c.c_char_p, c.c_char_p, c.c_char_p, c.c_uint8)


class Host(c.Structure):
    _fields_ = [("abi", c.c_uint32), ("alloc", Alloc), ("release", Release), ("log", Log),
                ("should_stop", ShouldStop), ("ctx", c.c_void_p)]


class Source(c.Structure):
    _fields_ = [("ctx", c.c_void_p), ("title", c.c_char_p), ("size", c.c_uint32), ("read_at", ReadAt)]


class Writer(c.Structure):
    _fields_ = [("ctx", c.c_void_p), ("write", Write)]


class Store(c.Structure):
    _fields_ = [("ctx", c.c_void_p), ("load", Load), ("save", Write)]


class Sink(c.Structure):
    _fields_ = [("ctx", c.c_void_p), ("metadata", OnMetadata), ("spine", OnSpine), ("toc", OnToc)]


class PageInfo(c.Structure):
    _fields_ = [(name, c.c_float) for name in
                ("width", "height", "content_x", "content_y", "content_width", "content_height")]


class PageRequest(c.Structure):
    _fields_ = [("page", c.c_uint32), ("scale", c.c_float), ("x", c.c_int32), ("y", c.c_int32),
                ("width", c.c_uint32), ("height", c.c_uint32), ("gray", c.c_void_p)]


class Module(c.Structure):
    _fields_ = [("abi", c.c_uint32),
                ("open", c.CFUNCTYPE(c.c_int, c.POINTER(Source), c.POINTER(Store))),
                ("describe", c.CFUNCTYPE(c.c_int, c.POINTER(Sink))),
                ("read_item", c.CFUNCTYPE(c.c_int, c.c_char_p, c.POINTER(Writer))),
                ("page_count", c.CFUNCTYPE(c.c_int, c.POINTER(c.c_uint32))),
                ("page_info", c.CFUNCTYPE(c.c_int, c.c_uint32, c.POINTER(PageInfo))),
                ("render_page", c.CFUNCTYPE(c.c_int, c.POINTER(PageRequest))),
                ("shutdown", c.CFUNCTYPE(None))]


class ModuleError(Exception):
    def __init__(self, status):
        super().__init__(STATUS[status])
        self.status = STATUS[status]


class Book:
    """One open book. A module keeps its state in globals, so every book loads its own copy, as on the device."""

    def __init__(self, name, data, title="File Name", stored=None):
        self.data = data
        self.stored = stored
        self.log = []
        self.live = {}  # sizes of the module's allocations by address
        self.stop_at = None  # a time.monotonic() value
        libc = c.CDLL(None)
        libc.malloc.restype = c.c_void_p
        libc.malloc.argtypes = [c.c_size_t]
        libc.free.argtypes = [c.c_void_p]

        def allocate(size):
            address = libc.malloc(size)
            self.live[address] = size
            return address

        def release(address):
            del self.live[address]
            libc.free(address)

        self.keep = [Alloc(allocate), Release(release),
                     Log(lambda text: self.log.append(text.decode(errors="replace"))), ReadAt(self._read_at),
                     Load(self._load), Write(self._save),
                     ShouldStop(lambda _: self.stop_at is not None and time.monotonic() > self.stop_at)]
        self.host = Host(ABI_VERSION, *self.keep[:3], self.keep[6])
        self.source = Source(None, title.encode(), len(data), self.keep[3])
        self.store = Store(None, self.keep[4], self.keep[5])
        with tempfile.NamedTemporaryFile(suffix=".so") as copy:
            shutil.copyfile(HOST_MODULES / f"{name}.so", copy.name)
            self.library = c.CDLL(copy.name)
        self.library.cpmEntry.restype = c.POINTER(Module)
        self.module = self.library.cpmEntry(c.byref(self.host)).contents
        self._check(self.module.open(c.byref(self.source), c.byref(self.store)))

    def _read_at(self, _ctx, offset, out, count):
        part = self.data[offset:offset + count]
        c.memmove(out, part, len(part))
        return len(part)

    def _load(self, _ctx, offset, out, count):
        part = (self.stored or b"")[offset:offset + count]
        c.memmove(out, part, len(part))
        return len(part)

    def _save(self, _ctx, data, count):
        self.stored = c.string_at(data, count)
        return True

    @staticmethod
    def _check(status):
        if status:
            raise ModuleError(status)

    def describe(self):
        info = {"spine": [], "toc": [], "stylesheets": []}

        def metadata(_ctx, key, value):
            if METADATA[key] == "stylesheets":
                info["stylesheets"].append(value.decode())
            else:
                info[METADATA[key]] = value.decode()

        sink = Sink(None, OnMetadata(metadata),
                    OnSpine(lambda _, href, size: info["spine"].append((href.decode(), size))),
                    OnToc(lambda _, title, href, anchor, level: info["toc"].append(
                        (title.decode(), href.decode(), anchor.decode(), level))))
        self._check(self.module.describe(c.byref(sink)))
        return info

    def read(self, href, limit=None):
        parts = []

        def write(_ctx, data, count):
            parts.append(c.string_at(data, count))
            return limit is None or sum(map(len, parts)) < limit

        writer = Writer(None, Write(write))
        self._check(self.module.read_item(href.encode(), c.byref(writer)))
        return b"".join(parts)

    def page_count(self):
        count = c.c_uint32()
        self._check(self.module.page_count(c.byref(count)))
        return count.value

    def page_info(self, page):
        info = PageInfo()
        self._check(self.module.page_info(page, c.byref(info)))
        return info

    def render(self, page, scale, x, y, width, height):
        gray = c.create_string_buffer(width * height)
        request = PageRequest(page, scale, x, y, width, height, c.cast(gray, c.c_void_p))
        self._check(self.module.render_page(c.byref(request)))
        return gray.raw
