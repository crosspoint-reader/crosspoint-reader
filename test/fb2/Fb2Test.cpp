#include <Fb2.h>
#include <gtest/gtest.h>

#include <fstream>
#include <string>

#include "ScopedTempDir.h"

namespace {

class StringPrint : public Print {
 public:
  std::string text;
  size_t write(uint8_t c) override {
    text.push_back(static_cast<char>(c));
    return 1;
  }
  size_t write(const uint8_t* data, size_t length) override {
    text.append(reinterpret_cast<const char*>(data), length);
    return length;
  }
};

constexpr const char* kTag = "<!-- FB2_TEST -->";

// 1x1 PNG, base64 encoded in the middle of a line break to exercise the decoder.
constexpr const char* kPngBase64 =
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGNgAAAAAgAB\n4iG8MwAAAABJRU5ErkJggg==";

std::string fb2Document(const std::string& declaration, const std::string& words, const std::string& extraBody = "") {
  return declaration +
         "<FictionBook xmlns=\"http://www.gribuser.ru/xml/fictionbook/2.0\" "
         "xmlns:l=\"http://www.w3.org/1999/xlink\"><description><title-info>"
         "<author><first-name>Ann</first-name><last-name>Writer</last-name></author>"
         "<book-title>Test Book</book-title><annotation><p>About <emphasis>this</emphasis> book.</p></annotation>"
         "<lang>ru</lang><coverpage><image l:href=\"#cover.png\"/></coverpage>"
         "<sequence name=\"Saga\" number=\"3\"/></title-info>"
         "<document-info><author><nickname>scanner</nickname></author></document-info></description>"
         "<body><title><p>Top</p></title><section id=\"c1\"><title><p>Chapter One</p></title><p>" +
         words + " <a l:href=\"#n1\">[1]</a></p><section><title><p>Nested</p></title><p>Deep.</p></section></section>" +
         extraBody +
         "</body><body name=\"notes\"><section id=\"n1\"><title><p>1</p></title><p>A note.</p></section>"
         "</body><binary id=\"cover.png\" content-type=\"image/png\">" +
         kPngBase64 + "</binary></FictionBook>";
}

class Fb2Test : public ::testing::Test {
 protected:
  ScopedTempDir dir;

  std::string write(const std::string& name, const std::string& bytes) {
    const std::string path = (dir.path() / name).string();
    std::ofstream(path, std::ios::binary) << bytes;
    return path;
  }

  std::string cache() const { return dir.path().string(); }

  std::string html(const std::string& path, const int chunk = -1) {
    StringPrint out;
    EXPECT_TRUE(Fb2::streamHtml(path, cache(), kTag, chunk, out));
    return out.text;
  }
};

const std::string kUtf8Decl = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n";

}  // namespace

TEST_F(Fb2Test, ReadsMetadataAndToc) {
  const auto path = write("book.fb2", fb2Document(kUtf8Decl, "Hello"));
  Fb2::Info info;
  ASSERT_TRUE(Fb2::scan(path, cache(), info));
  EXPECT_EQ(info.title, "Test Book");
  EXPECT_EQ(info.author, "Ann Writer");
  EXPECT_EQ(info.language, "ru");
  EXPECT_EQ(info.series, "Saga");
  ASSERT_EQ(info.toc.size(), 2u);
  EXPECT_EQ(info.toc[0].title, "Chapter One");
  EXPECT_EQ(info.toc[0].anchor, "c1");
  EXPECT_EQ(info.toc[0].level, 0);
  EXPECT_EQ(info.toc[1].title, "Nested");
  EXPECT_EQ(info.toc[1].level, 1);
  EXPECT_EQ(info.chunkStarts.size(), 1u);
}

TEST_F(Fb2Test, TitlePageShowsSeriesAndAnnotation) {
  const auto path = write("book.fb2", fb2Document(kUtf8Decl, "Hello"));
  const std::string out = html(path);
  EXPECT_NE(out.find(kTag), std::string::npos);
  EXPECT_NE(out.find("Saga, #3"), std::string::npos);
  EXPECT_NE(out.find("About <em>this</em> book."), std::string::npos);
  EXPECT_LT(out.find("Test Book"), out.find("About"));
}

TEST_F(Fb2Test, EscapesTextAndKeepsStructure) {
  const auto path = write("book.fb2", fb2Document(kUtf8Decl, "a &lt; b &amp; c"));
  const std::string out = html(path);
  EXPECT_NE(out.find("a &lt; b &amp; c"), std::string::npos);
  EXPECT_NE(out.find("<div id=\"c1\"></div>"), std::string::npos);
  EXPECT_NE(out.find("<h3 style=\"text-align:center\">Nested</h3>"), std::string::npos);
}

TEST_F(Fb2Test, DecodesLegacyEncodings) {
  // "Привет" in each encoding.
  const struct {
    const char* name;
    const char* bytes;
  } cases[] = {
      {"windows-1251", "\xCF\xF0\xE8\xE2\xE5\xF2"},
      {"koi8-r", "\xF0\xD2\xC9\xD7\xC5\xD4"},
      {"cp866", "\x8F\xE0\xA8\xA2\xA5\xE2"},
  };
  for (const auto& c : cases) {
    const auto path =
        write("enc.fb2", fb2Document(std::string("<?xml version=\"1.0\" encoding=\"") + c.name + "\"?>\n", c.bytes));
    EXPECT_NE(html(path).find("Привет"), std::string::npos) << c.name;
  }
}

TEST_F(Fb2Test, SniffsUndeclaredAndMislabelledEncodings) {
  const std::string cp1251Words = "\xEF\xF0\xE8\xE2\xE5\xF2 \xEC\xE8\xF0 \xEF\xF0\xE8\xE2\xE5\xF2";
  const std::string koiWords = "\xD0\xD2\xC9\xD7\xC5\xD4 \xCD\xC9\xD2 \xD0\xD2\xC9\xD7\xC5\xD4";
  const std::string noDecl = "<?xml version=\"1.0\"?>\n";

  const auto a = fb2Document(noDecl, cp1251Words);
  EXPECT_STREQ(Fb2::sniffEncoding(reinterpret_cast<const uint8_t*>(a.data()), a.size()), "windows-1251");
  const auto b = fb2Document(kUtf8Decl, koiWords);  // says UTF-8, is KOI8-R
  EXPECT_STREQ(Fb2::sniffEncoding(reinterpret_cast<const uint8_t*>(b.data()), b.size()), "koi8-r");
  const auto c = fb2Document(kUtf8Decl, "привет мир");
  EXPECT_EQ(Fb2::sniffEncoding(reinterpret_cast<const uint8_t*>(c.data()), c.size()), nullptr);
  const auto d = fb2Document("<?xml version=\"1.0\" encoding=\"windows-1251\"?>\n", cp1251Words);
  EXPECT_EQ(Fb2::sniffEncoding(reinterpret_cast<const uint8_t*>(d.data()), d.size()), nullptr);

  EXPECT_NE(html(write("a.fb2", a)).find("привет мир"), std::string::npos);
  EXPECT_NE(html(write("b.fb2", b)).find("привет мир"), std::string::npos);
}

TEST_F(Fb2Test, ExtractsEmbeddedCover) {
  const auto path = write("book.fb2", fb2Document(kUtf8Decl, "Hello"));
  Fb2::Info info;
  ASSERT_TRUE(Fb2::scan(path, cache(), info));
  ASSERT_EQ(info.coverPath, cache() + "/cover.png");
  EXPECT_EQ(Fb2::findCachedCover(cache()), info.coverPath);
  std::ifstream in(info.coverPath, std::ios::binary);
  char magic[8] = {};
  in.read(magic, sizeof(magic));
  EXPECT_EQ(std::string(magic + 1, 3), "PNG");
}

TEST_F(Fb2Test, SplitsIntoChunksAndLinksAcrossThem) {
  std::string sections;
  for (int i = 0; i < 40; ++i) {
    sections += "<section id=\"s" + std::to_string(i) + "\"><title><p>Part " + std::to_string(i) + "</p></title>";
    for (int j = 0; j < 8; ++j) {
      sections += "<p>Marker" + std::to_string(i) + "x" + std::to_string(j) + " ";
      for (int w = 0; w < 60; ++w) sections += "word ";
      sections += "<a l:href=\"#n1\">[1]</a></p>";
    }
    sections += "</section>";
  }
  const auto path = write("big.fb2", fb2Document(kUtf8Decl, "Hello", sections));
  Fb2::Info info;
  ASSERT_TRUE(Fb2::scan(path, cache(), info));
  ASSERT_GT(info.chunkStarts.size(), 2u);
  EXPECT_EQ(info.chunkStarts[0], 0u);
  for (size_t i = 1; i < info.chunkStarts.size(); ++i) EXPECT_GT(info.chunkStarts[i], info.chunkStarts[i - 1]);

  // Every paragraph lands in exactly one chunk, and each chunk is a full HTML document.
  std::string all;
  for (size_t i = 0; i < info.chunkStarts.size(); ++i) {
    const std::string chunk = html(path, static_cast<int>(i));
    EXPECT_NE(chunk.find(kTag), std::string::npos);
    EXPECT_NE(chunk.rfind("</html>"), std::string::npos);
    all += chunk;
  }
  for (int i = 0; i < 40; ++i) {
    for (int j = 0; j < 8; ++j) {
      const std::string marker = "Marker" + std::to_string(i) + "x" + std::to_string(j) + " ";
      const size_t first = all.find(marker);
      ASSERT_NE(first, std::string::npos) << marker;
      EXPECT_EQ(all.find(marker, first + 1), std::string::npos) << marker;
    }
  }

  // The note lives in the last chunk; earlier chunks point their links at it, the last one keeps a plain anchor.
  const std::string lastHref = Fb2::chunkHref(static_cast<int>(info.chunkStarts.size()) - 1);
  EXPECT_NE(html(path, 0).find("href=\"" + lastHref + "#n1\""), std::string::npos);
  EXPECT_NE(html(path, static_cast<int>(info.chunkStarts.size()) - 1).find("href=\"#n1\""), std::string::npos);

  // TOC entries name the chunk that holds their section.
  for (const auto& item : info.toc) {
    EXPECT_NE(html(path, item.chunk).find("id=\"" + item.anchor + "\""), std::string::npos) << item.title;
  }
}

TEST_F(Fb2Test, TruncatedFileStillProducesWellFormedHtml) {
  const std::string full = fb2Document(kUtf8Decl, "Hello");
  const auto path = write("cut.fb2", full.substr(0, full.find("<section id=\"c1\"") + 60));
  const std::string out = html(path);
  EXPECT_NE(out.find("Test Book"), std::string::npos);
  EXPECT_NE(out.rfind("</html>"), std::string::npos);
}

namespace {
// Stops taking bytes after a few, like the image size probe.
class ShortSink : public Print {
 public:
  std::string text;
  size_t write(uint8_t c) override {
    if (text.size() >= 8) return 0;
    text.push_back(static_cast<char>(c));
    return 1;
  }
  size_t write(const uint8_t* data, size_t length) override {
    size_t taken = 0;
    while (taken < length && write(data[taken]) == 1) ++taken;
    return taken;
  }
};
}  // namespace

TEST_F(Fb2Test, PicturesAreIndexedLinkedAndDecodedOnDemand) {
  const std::string section =
      "<section><title><p>Pics</p></title><p>Before</p><image l:href=\"#pic.png\"/>"
      "<p>After</p><image l:href=\"#missing\"/></section>";
  std::string doc = fb2Document(kUtf8Decl, "Hello", section);
  // A second picture, with its own id, so the lookup has to choose.
  doc.insert(doc.find("</FictionBook>"),
             std::string("<binary id=\"pic.png\" content-type=\"image/png\">") + kPngBase64 + "</binary>");
  const auto path = write("pics.fb2", doc);
  Fb2::Info info;
  ASSERT_TRUE(Fb2::scan(path, cache(), info));
  EXPECT_TRUE(Fb2::hasImageIndex(cache()));

  const std::string out = html(path);
  EXPECT_NE(out.find("<img src=\"fb2img/pic.png.png\" alt=\"\" />"), std::string::npos);
  EXPECT_EQ(out.find("missing"), std::string::npos);  // a link to a picture that does not exist draws nothing

  StringPrint picture;
  ASSERT_TRUE(Fb2::streamImage(path, cache(), "fb2img/pic.png.png", picture, false));
  ASSERT_GT(picture.text.size(), 8u);
  EXPECT_EQ(picture.text.substr(1, 3), "PNG");
  EXPECT_EQ(picture.text.substr(picture.text.size() - 8, 4), "IEND");

  EXPECT_FALSE(Fb2::streamImage(path, cache(), "fb2img/nope.png", picture, false));
}

TEST_F(Fb2Test, ASinkThatStopsEarlyIsOnlyAnErrorWithoutAllowEarlyStop) {
  const auto path = write("book.fb2", fb2Document(kUtf8Decl, "Hello"));
  Fb2::Info info;
  ASSERT_TRUE(Fb2::scan(path, cache(), info));
  ShortSink probe;
  EXPECT_TRUE(Fb2::streamImage(path, cache(), "fb2img/cover.png.png", probe, true));
  EXPECT_EQ(probe.text.substr(1, 3), "PNG");
  ShortSink strict;
  EXPECT_FALSE(Fb2::streamImage(path, cache(), "fb2img/cover.png.png", strict, false));
}

TEST_F(Fb2Test, ChunkHrefRoundTrip) {
  EXPECT_EQ(Fb2::chunkHref(7), "c7.html");
  EXPECT_EQ(Fb2::parseChunkHref("c12.html"), 12);
  EXPECT_EQ(Fb2::parseChunkHref("content.html"), 0);
  EXPECT_EQ(Fb2::parseChunkHref("c3.htmx"), 0);
}
