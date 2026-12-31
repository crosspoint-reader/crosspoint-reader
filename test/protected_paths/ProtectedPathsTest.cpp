#include <gtest/gtest.h>

#include "network/ProtectedPaths.h"

using protectedpaths::isPluginPath;
using protectedpaths::isProtectedName;
using protectedpaths::isProtectedPath;
using protectedpaths::isSensitivePath;
using protectedpaths::openedName;

TEST(ProtectedPaths, CredentialStoresAreSensitive) {
  EXPECT_TRUE(isSensitivePath("/.crosspoint/wifi.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/profiles.json.bak"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/PROFILES/1/koreader.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/profiles/2/profile.name"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/opds_tokens.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/lcp_passphrases.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/opds.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/koreader.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/wifi.json.tmp"));
  EXPECT_TRUE(isSensitivePath("/.CrossPoint/WIFI.json"));
}

TEST(ProtectedPaths, SpellingVariantsCannotDodgeTheMatch) {
  EXPECT_TRUE(isSensitivePath("/.crosspoint/./wifi.json"));
  EXPECT_TRUE(isSensitivePath("//.crosspoint//wifi.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/plugins/../wifi.json"));
  EXPECT_TRUE(isSensitivePath(".crosspoint/opds.json"));
}

TEST(ProtectedPaths, NamesSdFatWouldTrimOrAliasStillMatch) {
  EXPECT_TRUE(isSensitivePath("/.crosspoint/wifi.json."));
  EXPECT_TRUE(isSensitivePath("/.crosspoint./wifi.json"));
  EXPECT_TRUE(isSensitivePath("/ .crosspoint/ wifi.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint ./opds.json"));
  EXPECT_TRUE(isSensitivePath("/CROSSP~1/wifi.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/WIFI~1.JSO"));
  EXPECT_TRUE(isSensitivePath("/CROSSP~1/WIFI~1.JSO"));
  EXPECT_TRUE(isSensitivePath("/CROSSP~1"));                 // WebDAV PROPFIND would list the stores
  EXPECT_FALSE(isSensitivePath("/Books/Photos/IMG~1.JPG"));  // too deep to reach a store
  EXPECT_FALSE(isSensitivePath("/Books/a~b.epub"));
}

TEST(ProtectedPaths, EverythingElseStaysReachable) {
  EXPECT_FALSE(isSensitivePath("/.crosspoint/settings.json"));
  EXPECT_FALSE(isSensitivePath("/.crosspoint/library.idx"));
  EXPECT_FALSE(isSensitivePath("/.crosspoint/month-wallpaper.json"));
  EXPECT_FALSE(isSensitivePath("/.fonts/Noto/Noto_14.cpfont"));
  EXPECT_FALSE(isSensitivePath("/Books/wifi.json"));
}

TEST(ProtectedPaths, PluginPathRules) {
  EXPECT_FALSE(isPluginPath("/.crosspoint/plugins/../wifi.json"));
  EXPECT_FALSE(isPluginPath("/.crosspoint/./koreader.json"));
  EXPECT_FALSE(isPluginPath("/.crosspoint/profiles/2/profile.name.bak"));
  EXPECT_FALSE(isPluginPath("relative/path"));
  EXPECT_FALSE(isPluginPath("/"));
  EXPECT_TRUE(isPluginPath("/.crosspoint/month-wallpaper.json"));
  EXPECT_TRUE(isPluginPath("/Books/new.epub"));
}

TEST(ProtectedPaths, OpenedNameIsWhatSdFatOpens) {
  EXPECT_EQ(openedName("Books"), "Books");
  EXPECT_EQ(openedName("  a b.epub. ."), "a b.epub");
  EXPECT_EQ(openedName(".fonts"), ".fonts");
  for (const char* nothing : {"", "  ", ".", "..", " . "}) EXPECT_EQ(openedName(nothing), "") << nothing;
}

TEST(ProtectedPaths, DotfilesAndSystemFoldersAreProtectedNames) {
  for (const char* name : {".crosspoint", ".DS_Store", ".", "System Volume Information", "XTCache"}) {
    EXPECT_TRUE(isProtectedName(name)) << name;
  }
  // Spellings that open the same item.
  for (const char* name : {" .crosspoint", "  .", "XTCache.", " XTCache ", "System Volume Information. .", "xtcache",
                           "SYSTEM VOLUME INFORMATION"}) {
    EXPECT_TRUE(isProtectedName(name)) << name;
  }
  for (const char* name : {"", " ", "Books", "a.epub", "XTCacheArchive", "My XTCache", "System Volume"}) {
    EXPECT_FALSE(isProtectedName(name)) << name;
  }
}

TEST(ProtectedPaths, ProtectedPathChecksEverySegment) {
  EXPECT_TRUE(isProtectedPath("/.hidden/book.epub"));
  EXPECT_TRUE(isProtectedPath("/Books/.hidden"));
  EXPECT_TRUE(isProtectedPath("/Books/ .hidden/book.epub"));
  EXPECT_TRUE(isProtectedPath("/System Volume Information/IndexerVolumeGuid"));
  EXPECT_TRUE(isProtectedPath("/XTCache./fontPos.txt"));
  EXPECT_TRUE(isProtectedPath("/xtcache/fontPos.txt"));
  EXPECT_TRUE(isProtectedPath("/CROSSP~1/settings.json"));
  EXPECT_FALSE(isProtectedPath(""));
  EXPECT_FALSE(isProtectedPath("/"));
  EXPECT_FALSE(isProtectedPath("/Books/a.epub"));
  EXPECT_FALSE(isProtectedPath("/Books/XTCacheArchive/v1..2.epub"));
}
