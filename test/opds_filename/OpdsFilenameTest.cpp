#include <gtest/gtest.h>

#include <string>

#include "OpdsFilename.h"
#include "StringUtils.h"

namespace {

TEST(OpdsFilename, AuthorTitleIsDefaultOrder) {
  EXPECT_EQ(opdsBookFilename("J. Doe", "My Book", OpdsFilenameFormat::AuthorTitle), "J. Doe - My Book.epub");
}

TEST(OpdsFilename, TitleAuthorSwapsOrder) {
  EXPECT_EQ(opdsBookFilename("J. Doe", "My Book", OpdsFilenameFormat::TitleAuthor), "My Book - J. Doe.epub");
}

TEST(OpdsFilename, TitleOnlyIgnoresAuthor) {
  EXPECT_EQ(opdsBookFilename("J. Doe", "My Book", OpdsFilenameFormat::TitleOnly), "My Book.epub");
}

TEST(OpdsFilename, EmptyAuthorCollapsesToTitleForEveryFormat) {
  EXPECT_EQ(opdsBookFilename("", "My Book", OpdsFilenameFormat::AuthorTitle), "My Book.epub");
  EXPECT_EQ(opdsBookFilename("", "My Book", OpdsFilenameFormat::TitleAuthor), "My Book.epub");
  EXPECT_EQ(opdsBookFilename("", "My Book", OpdsFilenameFormat::TitleOnly), "My Book.epub");
}

TEST(OpdsFilename, IllegalCharactersAreSanitized) {
  // '/' ':' '*' '?' etc. are replaced with '_' by sanitizeFilename.
  EXPECT_EQ(opdsBookFilename("A/B", "C:D*E?", OpdsFilenameFormat::AuthorTitle), "A_B - C_D_E_.epub");
}

TEST(OpdsFilename, EmptyAuthorAndTitleFallsBackToBook) {
  // sanitizeFilename returns "book" when nothing usable remains.
  EXPECT_EQ(opdsBookFilename("", "", OpdsFilenameFormat::AuthorTitle), "book.epub");
  EXPECT_EQ(opdsBookFilename("", "", OpdsFilenameFormat::TitleOnly), "book.epub");
}

TEST(OpdsFilename, LongNameIsTruncatedToByteBudgetBeforeExtension) {
  // sanitizeFilename caps the base at 100 bytes; ".epub" is appended after.
  const std::string longTitle(200, 'a');
  const std::string result = opdsBookFilename("", longTitle, OpdsFilenameFormat::TitleOnly);
  EXPECT_EQ(result, std::string(100, 'a') + ".epub");
  EXPECT_EQ(result.size(), 105u);
}

TEST(OpdsFilename, UnknownFormatValueFallsBackToAuthorTitle) {
  // Defensive: a persisted value outside the enum still yields a valid name.
  const auto bogus = static_cast<OpdsFilenameFormat>(99);
  EXPECT_EQ(opdsBookFilename("J. Doe", "My Book", bogus), "J. Doe - My Book.epub");
}

TEST(OpdsFilename, ServerFilenameFormatFallsBackToAuthorTitle) {
  // Used when the response does not name the file.
  EXPECT_EQ(opdsBookFilename("J. Doe", "My Book", OpdsFilenameFormat::ServerFilename), "J. Doe - My Book.epub");
}

TEST(OpdsServerFilename, QuotedFilename) {
  EXPECT_EQ(opdsServerFilename("attachment; filename=\"My Book.epub\"", ""), "My Book.epub");
}

TEST(OpdsServerFilename, TokenFilenameAndCaseInsensitiveName) {
  EXPECT_EQ(opdsServerFilename("attachment; FileName=book_42.epub; size=1234", ""), "book_42.epub");
}

TEST(OpdsServerFilename, ExtendedFilenameWinsAndIsDecoded) {
  EXPECT_EQ(opdsServerFilename("attachment; filename=\"fallback.epub\"; filename*=UTF-8''%E2%82%AC%20rates.epub", ""),
            "\xE2\x82\xAC rates.epub");
  EXPECT_EQ(opdsServerFilename("attachment; filename*=UTF-8'en'Caf%C3%A9.epub", ""), "Caf\xC3\xA9.epub");
}

// Regression: a plain filename longer than the old 191-byte sidecar cap must
// not hide the filename* the resumable path persists. The persisted value is
// this function's result, so it has to prefer filename* here.
TEST(OpdsServerFilename, LongPlainFilenameDoesNotHideExtendedFilename) {
  const std::string cd = "attachment; filename=\"" + std::string(250, 'a') + ".epub\"; filename*=UTF-8''Real.epub";
  EXPECT_EQ(opdsServerFilename(cd, "https://example.com/other.epub"), "Real.epub");
}

TEST(OpdsServerFilename, LongPlainFilenameDoesNotHidePercentEncodedExtended) {
  const std::string cd =
      "attachment; filename=\"" + std::string(250, 'b') + ".epub\"; filename*=UTF-8''%E2%82%AC%20rates.epub";
  EXPECT_EQ(opdsServerFilename(cd, ""), "\xE2\x82\xAC rates.epub");
}

TEST(OpdsServerFilename, PlainFilenameIsNotPercentDecoded) {
  EXPECT_EQ(opdsServerFilename("attachment; filename=\"100%25 done.epub\"", ""), "100%25 done.epub");
}

TEST(OpdsServerFilename, EscapedQuoteAndSemicolonInsideQuotes) {
  EXPECT_EQ(opdsServerFilename("attachment; filename=\"A \\\"B\\\"; C.epub\"", ""), "A _B_; C.epub");
}

TEST(OpdsServerFilename, AddsEpubExtension) {
  EXPECT_EQ(opdsServerFilename("attachment; filename=\"Some Book\"", ""), "Some Book.epub");
  EXPECT_EQ(opdsServerFilename("attachment; filename=\"Some Book.EPUB\"", ""), "Some Book.epub");
  EXPECT_EQ(opdsServerFilename("attachment; filename=\"Some Book.kepub.epub\"", ""), "Some Book.kepub.epub");
}

TEST(OpdsServerFilename, DirectoryPartsAreDropped) {
  EXPECT_EQ(opdsServerFilename("attachment; filename=\"../../etc/My Book.epub\"", ""), "My Book.epub");
  EXPECT_EQ(opdsServerFilename("attachment; filename=\"C:\\\\books\\\\My Book.epub\"", ""), "My Book.epub");
}

TEST(OpdsServerFilename, IllegalCharactersAreSanitized) {
  EXPECT_EQ(opdsServerFilename("attachment; filename=\"A:B*C?.epub\"", ""), "A_B_C_.epub");
}

TEST(OpdsServerFilename, UnusableNameFallsThrough) {
  EXPECT_EQ(opdsServerFilename("attachment; filename=\"...\"", ""), "");
  EXPECT_EQ(opdsServerFilename("attachment; filename=\".epub\"", ""), "");
  EXPECT_EQ(opdsServerFilename("attachment", ""), "");
  EXPECT_EQ(opdsServerFilename("", ""), "");
}

TEST(OpdsServerFilename, UrlSegmentUsedOnlyWhenItIsAnEpub) {
  EXPECT_EQ(opdsServerFilename("", "https://example.com/books/My%20Book.epub?token=abc#x"), "My Book.epub");
  EXPECT_EQ(opdsServerFilename("", "https://example.com/download/42/epub/42"), "");
  EXPECT_EQ(opdsServerFilename("", "https://example.com"), "");
  EXPECT_EQ(opdsServerFilename("", "https://example.com/"), "");
  EXPECT_EQ(opdsServerFilename("", "https://example.com/books/Novel%2Eepub"), "Novel.epub");
}

TEST(OpdsServerFilename, HeaderWinsOverUrl) {
  EXPECT_EQ(opdsServerFilename("inline; filename=\"Header.epub\"", "https://example.com/Url.epub"), "Header.epub");
  EXPECT_EQ(opdsServerFilename("attachment; filename=\"...\"", "https://example.com/Url.epub"), "Url.epub");
}

TEST(OpdsServerFilename, DecodedNulEndsName) {
  EXPECT_EQ(opdsServerFilename("attachment; filename*=UTF-8''Bad%00Name.epub", ""), "Bad.epub");
  EXPECT_EQ(opdsServerFilename("", "https://example.com/Bad%00Name.epub"), "Bad.epub");
}

TEST(OpdsServerFilename, LongNameKeepsExtension) {
  const std::string name = opdsServerFilename("attachment; filename=\"" + std::string(200, 'a') + ".epub\"", "");
  EXPECT_EQ(name, std::string(100, 'a') + ".epub");
}

TEST(PluginFilename, PreservesWebDavExtension) {
  const std::string name = "Shadow Divers (Robert Kurson) (z-library.sk, 1lib.sk, z-lib.sk).epub";
  EXPECT_EQ(StringUtils::sanitizeFilenamePreservingExtension(name), name);
}

TEST(PluginFilename, TruncatesStemBeforeExtension) {
  const std::string name = std::string(200, 'a') + ".epub";
  const std::string result = StringUtils::sanitizeFilenamePreservingExtension(name);
  EXPECT_EQ(result, std::string(95, 'a') + ".epub");
  EXPECT_EQ(result.size(), 100u);
}

TEST(PluginFilename, TruncatesUtf8StemOnCodepointBoundary) {
  std::string title;
  for (int i = 0; i < 20; i++) title += "\xC3\xA9";
  title += ".epub";
  const std::string result = StringUtils::sanitizeFilenamePreservingExtension(title, 20);
  EXPECT_EQ(result, title.substr(0, 14) + ".epub");
  EXPECT_EQ(result.size(), 19u);
  EXPECT_EQ(result.substr(result.size() - 5), ".epub");
}

}  // namespace
