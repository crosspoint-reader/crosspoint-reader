"""Host tests of the book-format modules (docs/book-modules.md).

Run with python3 test/book_modules/test_book_modules.py. Builds the modules with the sanitizer-free host compiler
first; that downloads the pinned libraries once.
"""

import random
import struct
import subprocess
import sys
import time
import unittest
import xml.dom.minidom
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from module_host import ROOT, Book, ModuleError


def setUpModule():
    subprocess.run([sys.executable, ROOT / "modules" / "build.py", "--host"], check=True)


def text_of(xhtml):
    def walk(node):
        if node.nodeType == node.TEXT_NODE:
            return node.data
        return "".join(map(walk, node.childNodes))

    return " ".join(walk(xml.dom.minidom.parseString(xhtml).getElementsByTagName("body")[0]).split())


class ReflowTest(unittest.TestCase):
    def whole_text(self, book):
        return " ".join(text_of(book.read(href)) for href, _ in book.describe()["spine"])

    def test_markdown(self):
        source = "# One\n\nText *with* `a < b`.\n\n| A | B |\n|---|---|\n| 1 | 2 |\n\n## Two\n\n<b>raw</b> & more\n"
        book = Book("markdown", source.encode())
        info = book.describe()
        self.assertEqual([(title, level) for title, _, _, level in info["toc"]], [("One", 1), ("Two", 2)])
        page = book.read(info["spine"][0][0])
        self.assertIn(b"<table", page)
        self.assertIn(b"<em>with</em>", page)
        self.assertIn("a < b", text_of(page))

    def test_markdown_links_to_headings(self):
        filler = "x" * 20000
        source = f"# Fixed\n\n[a](#fixed-1) [b](#über-uns) [c](#none) [d](#%00%00%00)\n\n{filler}\n\n# Fixed\n\n## Über uns\n\n# Fixed-1\n"
        book = Book("markdown", source.encode())
        info = book.describe()
        self.assertEqual([anchor for _, _, anchor, _ in info["toc"]], ["fixed", "fixed-1", "über-uns", "fixed-1-1"])
        page = book.read(info["spine"][0][0]).decode()
        for link in ("chapter1.xhtml#fixed-1", "chapter1.xhtml#über-uns", "#none"):
            self.assertIn(f'href="{link}"', page)

    def test_stopped_reader_leaves_no_memory_behind(self):
        books = [(Book("mobi", MobiTest.book([MobiTest.HTML, b"\xff\xd8\xff\xe0" + bytes(200000)], 1,
                                             len(MobiTest.HTML), image=2)), "image0.jpg"),
                 (Book("fb2", b"<FictionBook><body><section>" + b"<p>text</p>" * 5000 +
                       b"</section></body></FictionBook>"), "section0.xhtml")]
        for book, href in books:
            with self.subTest(href):
                self.assertGreater(len(book.read(href)), 20000)
                before = sum(book.live.values())
                self.assertGreater(before, 0)
                for _ in range(50):
                    self.assertLess(len(book.read(href, limit=1)), 5000)
                self.assertEqual(sum(book.live.values()), before)

    def test_markdown_reopens_from_its_store(self):
        source = b"# A\n\ntext\n\n# B\n\nmore\n"
        first = Book("markdown", source)
        again = Book("markdown", source, stored=first.stored)
        self.assertEqual(first.describe(), again.describe())

    def test_fb2(self):
        source = """<?xml version="1.0" encoding="{0}"?><FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0"
            xmlns:l="http://www.w3.org/1999/xlink"><description><title-info><author><first-name>Анна</first-name>
            <last-name>К</last-name></author><book-title>Книга</book-title><lang>ru</lang></title-info></description>
            <body><section><title><p>Глава</p></title><p>Текст <emphasis>курсив</emphasis></p>
            <image l:href="#pic.png"/></section></body>
            <binary id="pic.png" content-type="image/png">iVBORw0KGgo=</binary></FictionBook>"""
        for encoding in ("utf-8", "windows-1251", "utf-16"):
            with self.subTest(encoding):
                book = Book("fb2", source.format(encoding).encode(encoding))
                info = book.describe()
                self.assertEqual((info["title"], info["author"], info["language"]), ("Книга", "Анна К", "ru"))
                self.assertEqual([entry[0] for entry in info["toc"]], ["Глава"])
                self.assertIn("Текст курсив", self.whole_text(book))

    def test_fb2_expands_no_entities(self):
        source = b"""<!DOCTYPE FictionBook [<!ENTITY a "aaaaaaaaaa"><!ENTITY b "&a;&a;&a;&a;&a;&a;&a;&a;">
            <!ENTITY c "&b;&b;&b;&b;&b;&b;&b;&b;"><!ENTITY d "&c;&c;&c;&c;&c;&c;&c;&c;">]>
            <FictionBook><body><section><p>&d;&d;&d;&d;</p></section></body></FictionBook>"""
        try:
            self.assertLess(len(self.whole_text(Book("fb2", source))), 1000)
        except ModuleError as error:
            self.assertEqual(error.status, "damaged")


class MobiTest(unittest.TestCase):
    HTML = (b"<html><head><guide></guide></head><body><h1>First</h1><p>Hello the caf\xc3\xa9</p><mbp:pagebreak/>"
            b"<h1>Second</h1><p>And <b>the</b> end</p></body></html>")

    @staticmethod
    def book(records, compression, text_length, encrypted=0, huff=(0xFFFFFFFF, 0), text_records=1,
             image=0xFFFFFFFF):
        header = bytearray(b"\xff" * (16 + 232))
        struct.pack_into(">HHIHHHH", header, 0, compression, 0, text_length, text_records, 4096, encrypted, 0)
        header[16:20] = b"MOBI"
        for offset, value in ((20, 232), (24, 2), (28, 65001), (36, 6), (92, 9), (108, image), (112, huff[0]),
                              (116, huff[1]), (128, 0x40), (240, 0), (84, 0), (88, 0)):
            struct.pack_into(">I", header, offset, value)
        exth = b"".join(struct.pack(">II", kind, len(value) + 8) + value
                        for kind, value in ((100, b"Writer"), (503, b"A Title")))
        records = [bytes(header) + b"EXTH" + struct.pack(">II", len(exth) + 12, 2) + exth] + records
        out = b"name".ljust(32, b"\0") + bytes(28) + b"BOOKMOBI" + bytes(8) + struct.pack(">H", len(records))
        position = len(out) + len(records) * 8 + 2
        for index, record in enumerate(records):
            out += struct.pack(">II", position, index)
            position += len(record)
        return out + b"\0\0" + b"".join(records)

    def check(self, data):
        book = Book("mobi", data)
        info = book.describe()
        self.assertEqual((info["title"], info["author"]), ("A Title", "Writer"))
        text = " ".join(text_of(book.read(href)) for href, _ in info["spine"])
        self.assertEqual(text, "First Hello the café Second And the end")

    def test_plain(self):
        self.check(self.book([self.HTML], 1, len(self.HTML)))

    def test_palmdoc(self):
        # Spaces join the next letter, other bytes go through a literal run.
        packed = bytearray()
        rest = self.HTML
        while rest:
            if rest[:1] == b" " and 0x40 <= rest[1] < 0x80:
                packed.append(rest[1] ^ 0x80)
                rest = rest[2:]
            elif rest[0] < 0x80:
                packed.append(rest[0])
                rest = rest[1:]
            else:
                packed += bytes([1]) + rest[:1]
                rest = rest[1:]
        self.check(self.book([bytes(packed)], 2, len(self.HTML)))

    def test_huffman(self):
        # Every code has 8 bits, and phrase i stands for byte i. Phrase 1 is itself compressed.
        code = lambda text: bytes(255 - byte for byte in text)
        phrases = [(bytes([byte]), 0x8000) for byte in range(256)]
        phrases[1] = (code(b"the "), 0)
        table, body = b"", b""
        for phrase, final in phrases:
            table += struct.pack(">H", 512 + len(body))
            body += struct.pack(">H", len(phrase) | final) + phrase
        cdic = b"CDIC" + struct.pack(">III", 16, 256, 8) + table + body
        huff = b"HUFF" + struct.pack(">III", 24, 24, 24 + 1024) + bytes(8)
        huff += struct.pack(">I", 0xFF << 8 | 0x80 | 8) * 256 + bytes(256)
        packed = code(self.HTML.replace(b"the ", b"\x01"))
        self.check(self.book([packed, huff, cdic], 17480, len(self.HTML), huff=(2, 2)))

    def test_encrypted(self):
        with self.assertRaises(ModuleError) as raised:
            Book("mobi", self.book([self.HTML], 1, len(self.HTML), encrypted=2))
        self.assertEqual(raised.exception.status, "protected")


def stream(entries, data):
    return b"<<" + entries + b"/Length %d>>stream\n" % len(data) + data + b"\nendstream"


def pdf(objects):
    out, offsets = b"%PDF-1.7\n", []
    for number, body in enumerate(objects, 1):
        offsets.append(len(out))
        out += b"%d 0 obj\n" % number + body + b"\nendobj\n"
    table = b"".join(b"%010d 00000 n \n" % offset for offset in offsets)
    return (out + b"xref\n0 %d\n0000000000 65535 f \n" % (len(objects) + 1) + table
            + b"trailer\n<</Size %d/Root 1 0 R>>\nstartxref\n%d\n%%%%EOF\n" % (len(objects) + 1, len(out)))


def page(content, resources=b"", *objects):
    return pdf([b"<</Type/Catalog/Pages 2 0 R/Outlines<</First<</Title(Start)/Dest[3 0 R/Fit]>>>>>>",
                b"<</Type/Pages/Kids[3 0 R]/Count 1>>",
                b"<</Type/Page/Parent 2 0 R/MediaBox[0 0 100 100]/Resources<<" + resources + b">>/Contents 4 0 R>>",
                stream(b"", content), *objects])


class PdfTest(unittest.TestCase):
    def render(self, data):
        self.gray = Book("pdf", data).render(0, 1, 0, 0, 100, 100)

    def at(self, x, y):
        """Gray level at a place in points, y up as in the file."""
        return self.gray[(99 - y) * 100 + x]

    def test_fill_and_page_info(self):
        book = Book("pdf", page(b"20 30 40 50 re f .5 g 0 0 10 10 re f"))
        self.assertEqual(book.page_count(), 1)
        self.assertEqual(book.describe()["toc"], [("Start", "0", "", 1)])
        self.gray = book.render(0, 1, 0, 0, 100, 100)
        self.assertEqual((self.at(21, 31), self.at(59, 79), self.at(15, 50)), (0, 0, 255))
        self.assertAlmostEqual(self.at(5, 5), 128, delta=2)
        with self.assertRaises(ModuleError):
            book.page_info(1)

    def test_text(self):
        self.render(page(b"BT /F 40 Tf 10 30 Td (H) Tj ET",
                         b"/Font<</F<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>>>"))
        self.assertEqual((self.at(15, 40), self.at(24, 34)), (0, 255))  # the left stem, and between the stems

    def test_shading(self):
        self.render(page(b"/S sh", b"/Shading<</S<</ShadingType 2/ColorSpace/DeviceGray/Coords[0 0 100 0]"
                                   b"/Function<</FunctionType 2/Domain[0 1]/C0[0]/C1[1]/N 1>>>>>>"))
        self.assertLess(self.at(2, 50), 20)
        self.assertAlmostEqual(self.at(50, 50), 128, delta=5)
        self.assertGreater(self.at(97, 50), 235)

    def image(self, entries, data):
        self.render(page(b"100 0 0 100 0 0 cm /I Do", b"/XObject<</I 5 0 R>>",
                         stream(b"/Type/XObject/Subtype/Image" + entries, data)))

    def test_flate_image_with_predictor(self):
        rows = b"\x02\x00\xff" + b"\x02\xff\x01"  # "up" filter: the second row is ff 00
        self.image(b"/Width 2/Height 2/BitsPerComponent 8/ColorSpace/DeviceGray/Filter/FlateDecode"
                   b"/DecodeParms<</Predictor 15/Columns 2>>", zlib.compress(rows))
        self.assertEqual((self.at(20, 80), self.at(80, 80), self.at(20, 20), self.at(80, 20)), (0, 255, 255, 0))

    def test_fax(self):
        # 8 pixels a row: 4 white (1011), 4 black (011). Group 3 with end-of-line codes, and Group 4.
        end = "000000000001"
        rows = {b"0": end + "1011011" + end + "1011011" + end * 6,
                b"-1": "001" + "1011" + "011" + "11" + end * 2}
        for k, bits in rows.items():
            with self.subTest(K=k):
                bits += "0" * (-len(bits) % 8)
                data = int(bits, 2).to_bytes(len(bits) // 8, "big")
                self.image(b"/Width 8/Height 2/BitsPerComponent 1/ColorSpace/DeviceGray/Filter/CCITTFaxDecode"
                           b"/DecodeParms<</K " + k + b"/Columns 8/Rows 2>>", data)
                self.assertEqual([self.at(x, y) for x, y in ((20, 80), (80, 80), (20, 20), (80, 20))],
                                 [255, 0, 255, 0])

    @staticmethod
    def compressed(update):
        """A file whose objects are in an object stream; the update replaces the page's content."""
        out = b"%PDF-1.7\n"
        entries = {}

        def add(number, body):
            nonlocal out
            entries[number] = (1, len(out), 0)
            out += b"%d 0 obj\n" % number + body + b"\nendobj\n"

        def finish(number, extra=b""):
            nonlocal out
            entries[number] = (1, len(out), 0)
            start = len(out)
            index = b"".join(b"%d 1 " % key for key in entries)
            table = b"".join(struct.pack(">BIH", *entry) for entry in entries.values())
            add(number, stream(b"/Type/XRef/W[1 4 2]/Size 20/Root 1 0 R/Index[" + index + b"]" + extra, table))
            out += b"startxref\n%d\n%%%%EOF\n" % start
            entries.clear()
            return start

        members = [(1, b"<</Type/Catalog/Pages 2 0 R/Outlines<</First<</Dest[3 0 R/Fit]"
                       b"/Title(\xfe\xff\x00C\x05\xd0)>>>>>>"), (2, b"<</Type/Pages/Kids[3 0 R]/Count 1>>"),
                   (3, b"<</Type/Page/Parent 2 0 R/MediaBox[0 0 100 100]/Contents 4 0 R>>")]
        header, body = b"", b""
        for number, value in members:
            header += b"%d %d " % (number, len(body))
            body += value + b" "
        add(10, stream(b"/Type/ObjStm/N 3/First %d/Filter/FlateDecode" % len(header), zlib.compress(header + body)))
        entries.update({number: (2, 10, index) for index, (number, _) in enumerate(members)})
        add(4, stream(b"", b"0 0 100 100 re f"))
        previous = finish(11)
        if update:
            add(5, stream(b"", b"0 0 50 100 re f"))
            add(3, b"<</Type/Page/Parent 2 0 R/MediaBox[0 0 100 100]/Contents 5 0 R>>")
            finish(12, b"/Prev %d" % previous)
        return out

    def test_object_stream(self):
        self.render(self.compressed(False))
        self.assertEqual((self.at(20, 50), self.at(80, 50)), (0, 0))

    def test_utf16_text_in_object_stream(self):
        self.assertEqual(Book("pdf", self.compressed(False)).describe()["toc"], [("C\u05d0", "0", "", 1)])

    def test_newer_object_wins_over_object_stream(self):
        self.render(self.compressed(True))
        self.assertEqual((self.at(20, 50), self.at(80, 50)), (0, 255))

    def test_missing_cross_reference_is_rebuilt(self):
        for data in (self.compressed(False), page(b"0 0 100 100 re f")):
            self.render(data[:data.rindex(b"startxref")])
            self.assertEqual(self.at(50, 50), 0)

    def test_forms_that_contain_themselves(self):
        self.render(page(b"/X Do", b"/XObject<</X 5 0 R>>",
                         stream(b"/Type/XObject/Subtype/Form/BBox[0 0 100 100]/Resources<</XObject<</X 5 0 R>>>>",
                                b"0 0 50 50 re f /X Do")))
        self.assertEqual((self.at(20, 20), self.at(80, 80)), (0, 255))

    def test_jbig2_with_wrong_counts_ends(self):
        def segment(number, kind, references, data):
            return (struct.pack(">IBB", number, kind, len(references) << 5) + bytes(references) + b"\x01"
                    + struct.pack(">I", len(data)) + data)

        def render(added, symbol, text, limit):
            adaptive = b"\x03\xff\xfd\xff\x02\xfe\xfe\xfe"
            data = (segment(0, 0, [], b"\0\0" + adaptive + struct.pack(">II", 1, added) + symbol)
                    + segment(1, 6, [0], struct.pack(">IIIIBHI", 64, 64, 0, 0, 0, 0, 0xFFFFFFFF) + text))
            book = Book("pdf", page(b"100 0 0 100 0 0 cm /I Do", b"/XObject<</I 5 0 R>>",
                                    stream(b"/Type/XObject/Subtype/Image/Width 64/Height 64/BitsPerComponent 1"
                                           b"/ColorSpace/DeviceGray/Filter/JBIG2Decode", data)))
            book.stop_at = time.monotonic() + limit
            status = None
            try:
                book.render(0, 1, 0, 0, 100, 100)
            except ModuleError as error:
                status = error.status
            self.assertLess(time.monotonic(), book.stop_at + 1)
            return status

        # One valid symbol, which the text wants to draw four billion times.
        for symbol, text in (("157adb", "3352b1"), ("39bf85", "b25b04")):
            self.assertNotEqual(render(1, bytes.fromhex(symbol), bytes.fromhex(text), 5), "stopped")
        randomness = random.Random(1)
        for size in range(20):
            render(1 << 16, randomness.randbytes(size), b"", 0.3)

    def test_long_text_can_be_stopped(self):
        text = b"BT /F 40 Tf 10 30 Td (" + b"H" * 3000000 + b") Tj ET"
        book = Book("pdf", page(text, b"/Font<</F<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>>>"))
        started = book.stop_at = time.monotonic() + 0.05
        with self.assertRaises(ModuleError) as raised:
            book.render(0, 1, 0, 0, 100, 100)
        self.assertEqual(raised.exception.status, "stopped")
        self.assertLess(time.monotonic() - started, 1)

    def test_endless_page_can_be_stopped(self):
        book = Book("pdf", page(b"/X Do", b"/XObject<</X 5 0 R>>",
                                stream(b"/Type/XObject/Subtype/Form/BBox[0 0 100 100]/Resources<</XObject<</X 5 0 R>>>>",
                                       b"/X Do " * 20)))
        started = book.stop_at = time.monotonic() + 0.5
        with self.assertRaises(ModuleError) as raised:
            book.render(0, 1, 0, 0, 100, 100)
        self.assertEqual(raised.exception.status, "stopped")
        self.assertLess(time.monotonic() - started, 2)


class DamagedFileTest(unittest.TestCase):
    """A damaged file must end in an error or a book, never in a crash."""

    def test_mutations(self):
        samples = {"markdown": b"# A\n\n* b\n\n|x|\n|-|\n|y|\n", "pdf": PdfTest.compressed(True),
                   "mobi": MobiTest.book([MobiTest.HTML], 1, len(MobiTest.HTML)),
                   "fb2": b"<FictionBook><body><section><title><p>A</p></title><p>b</p></section></body></FictionBook>"}
        randomness = random.Random(1)
        for name, sample in samples.items():
            for _ in range(150):
                data = bytearray(sample)
                for _ in range(randomness.randrange(1, 8)):
                    data[randomness.randrange(len(data))] = randomness.randrange(256)
                if randomness.random() < 0.2:
                    del data[randomness.randrange(1, len(data)):]
                try:
                    book = Book(name, bytes(data))
                    for href, _ in book.describe()["spine"]:
                        book.read(href)
                    if name == "pdf":
                        book.render(0, 1, 0, 0, 50, 50)
                except ModuleError:
                    pass


if __name__ == "__main__":
    unittest.main()
