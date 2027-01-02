#include <CoverImageRef.h>
#include <CoverToBmpConverter.h>
#include <GifToBmpConverter.h>
#include <HalStorage.h>
#include <JpegToBmpConverter.h>
#include <PngToBmpConverter.h>
#include <gtest/gtest.h>

#include <string>

// The fake converters record the request and write a fixed output, so these tests cover only the file handling.
namespace {
const std::string BMP = "/cache/cover.bmp";
const std::string TEMP = BMP + ".tmp";

std::string request;
bool converterResult;
bool finalNameDuringConversion;

bool fakeConvert(const std::string& description, Print& out) {
  request = description;
  constexpr uint8_t bytes[] = {'d', 'o', 'n', 'e'};
  const bool written = out.write(bytes, sizeof(bytes)) == sizeof(bytes);
  finalNameDuringConversion = Storage.exists(BMP.c_str());
  return written && converterResult;
}

std::string coverRequest(const char* format, bool crop, bool originalThresholds) {
  return std::string(format) + (crop ? " crop" : " fit") + (originalThresholds ? " original" : "");
}

std::string thumbRequest(const char* format, int width, int height) {
  return std::string(format) + " " + std::to_string(width) + "x" + std::to_string(height);
}

class CoverImageTest : public ::testing::TestWithParam<const char*> {
 protected:
  void SetUp() override {
    fake::files.clear();
    fake::failClose = fake::failRename = false;
    fake::writeLimit = SIZE_MAX;
    request.clear();
    converterResult = true;
    finalNameDuringConversion = false;
    fake::files[source] = "image";
  }
  std::string source = std::string("/books/cover.") + GetParam();
};
}  // namespace

bool JpegToBmpConverter::jpegFileToBmpStream(HalFile&, Print& out, bool crop, bool originalThresholds) {
  return fakeConvert(coverRequest("jpg", crop, originalThresholds), out);
}
bool JpegToBmpConverter::jpegFileTo1BitBmpStreamWithSize(HalFile&, Print& out, int width, int height) {
  return fakeConvert(thumbRequest("jpg", width, height), out);
}
bool PngToBmpConverter::pngFileToBmpStream(HalFile&, Print& out, bool crop, bool originalThresholds) {
  return fakeConvert(coverRequest("png", crop, originalThresholds), out);
}
bool PngToBmpConverter::pngFileTo1BitBmpStreamWithSize(HalFile&, Print& out, int width, int height) {
  return fakeConvert(thumbRequest("png", width, height), out);
}
bool GifToBmpConverter::gifFileToBmpStream(HalFile&, Print& out, bool crop, bool originalThresholds) {
  return fakeConvert(coverRequest("gif", crop, originalThresholds), out);
}
bool GifToBmpConverter::gifFileTo1BitBmpStreamWithSize(HalFile&, Print& out, int width, int height) {
  return fakeConvert(thumbRequest("gif", width, height), out);
}

TEST_P(CoverImageTest, PublishesOnlyTheFinishedFile) {
  fake::files[TEMP] = "left by an interrupted run";
  ASSERT_TRUE(CoverToBmpConverter::coverFileToBmpFile(source, BMP, 0, true, true));
  EXPECT_EQ(request, coverRequest(GetParam(), true, true));
  EXPECT_FALSE(finalNameDuringConversion);
  EXPECT_EQ(fake::files[BMP], "done");
  EXPECT_FALSE(Storage.exists(TEMP.c_str()));
  EXPECT_EQ(fake::files[source], "image");
}

TEST_P(CoverImageTest, ThumbnailUsesThreeFifthsWidth) {
  ASSERT_TRUE(CoverToBmpConverter::coverFileToBmpFile(source, BMP, 226));
  EXPECT_EQ(request, thumbRequest(GetParam(), 135, 226));
}

TEST_P(CoverImageTest, FailureLeavesNoOutput) {
  const auto expectNoOutput = [&](const char* reason) {
    EXPECT_FALSE(CoverToBmpConverter::coverFileToBmpFile(source, BMP)) << reason;
    EXPECT_EQ(fake::files.size(), 1u) << reason;
    EXPECT_TRUE(Storage.exists(source.c_str())) << reason;
  };
  converterResult = false;
  expectNoOutput("conversion");
  converterResult = true;
  fake::writeLimit = 2;
  expectNoOutput("short write");
  fake::writeLimit = SIZE_MAX;
  fake::failClose = true;
  expectNoOutput("close");
  fake::failClose = false;
  fake::failRename = true;
  expectNoOutput("rename");
}

INSTANTIATE_TEST_SUITE_P(Formats, CoverImageTest, ::testing::Values("jpg", "png", "gif"));

TEST(CoverImage, CopiesBmpThroughTheTemporaryFile) {
  fake::files.clear();
  fake::failClose = fake::failRename = false;
  fake::files["/books/cover.bmp"] = std::string(300, 'x');

  fake::writeLimit = 200;
  EXPECT_FALSE(CoverToBmpConverter::coverFileToBmpFile("/books/cover.bmp", BMP));
  EXPECT_EQ(fake::files.size(), 1u);

  fake::writeLimit = SIZE_MAX;
  EXPECT_TRUE(CoverToBmpConverter::coverFileToBmpFile("/books/cover.bmp", BMP));
  EXPECT_EQ(fake::files[BMP], std::string(300, 'x'));
  EXPECT_FALSE(Storage.exists(TEMP.c_str()));
}

TEST(CoverImageRef, FindsTheBitmapInsideAnSvg) {
  EXPECT_EQ(CoverImageRef::find("<svg xmlns:xlink=\"http://www.w3.org/1999/xlink\"><image width=\"600\" "
                                "xlink:href=\"cover.jpg\"/></svg>"),
            "cover.jpg");
  EXPECT_EQ(CoverImageRef::find("<image xlink:href=\"#clip\"/><image xlink:href=\"a.png\"/>"), "a.png");
  EXPECT_EQ(CoverImageRef::find("<img src=\"x.svg\"/><img src=\"y.gif\"/>"), "y.gif");
  EXPECT_EQ(CoverImageRef::find("<img src=\"page.jpg\"/><image xlink:href=\"cover.jpg\"/>"), "cover.jpg");
  EXPECT_EQ(CoverImageRef::find("<svg><image href=\"cover.JPEG\"/></svg>"), "cover.JPEG");
  EXPECT_EQ(CoverImageRef::find("<a href=\"large.jpg\"><img src=\"cover.jpg\"/></a>"), "cover.jpg");
  EXPECT_EQ(CoverImageRef::find("<image\n  xlink:href='cover.jpg'/>"), "cover.jpg");
  EXPECT_EQ(CoverImageRef::find("<image xlink:href=\"cover.jpg?v=1#a\"/>"), "cover.jpg");
  EXPECT_EQ(CoverImageRef::find("<img data-src=\"lazy.jpg\" src=\"cover.jpg\"/>"), "cover.jpg");
}

TEST(CoverImageRef, IsEmptyWithoutABitmap) {
  EXPECT_TRUE(CoverImageRef::find("").empty());
  EXPECT_TRUE(CoverImageRef::find("<svg><path d=\"M0 0\"/></svg>").empty());
  EXPECT_TRUE(CoverImageRef::find("<image xlink:href=\"data:image/png;base64,AAAA\"/>").empty());
  EXPECT_TRUE(CoverImageRef::find("<image xlink:href=\"cover.jpg").empty());
}

TEST(CoverImageRef, ResolvesAgainstTheDocument) {
  EXPECT_EQ(CoverImageRef::resolve("item/image/cover.svg", "cover.jpg"), "item/image/cover.jpg");
  EXPECT_EQ(CoverImageRef::resolve("OEBPS/text/cover.xhtml", "../images/my%20cover.jpg"), "OEBPS/images/my cover.jpg");
  EXPECT_EQ(CoverImageRef::resolve("cover.svg", "cover.jpg"), "cover.jpg");
  EXPECT_EQ(CoverImageRef::resolve("OEBPS/cover.svg", "./cover.jpg"), "OEBPS/cover.jpg");
  EXPECT_EQ(CoverImageRef::resolve("a%20b/cover.svg", "c%20d.jpg"), "a%20b/c d.jpg");
}
