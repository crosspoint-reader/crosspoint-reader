#include <gtest/gtest.h>

#include <fstream>

#include "FontManifestReader.h"
#include "test/ScopedTempDir.h"

TEST(FontManifestReader, RevisitsOnlyRootFamiliesAcrossBufferBoundaries) {
  ScopedTempDir dir;
  const auto path = dir.path() / "manifest.json";
  std::ofstream(path) << R"({"unknown":{"families":[{}]},"padding":")" << std::string(520, 'x')
                      << R"(","famili\u0065s":[{"name":"A,]"},{"name":"B"}],"version":1})";
  HalFile file;
  ASSERT_TRUE(file.open(path.c_str(), "rb"));
  FontManifestReader reader(file);
  ASSERT_FALSE(reader.locateFamilies());
  JsonDocument family, filter;
  filter["name"] = true;
  for (int pass = 0; pass < 2; ++pass) {
    ASSERT_TRUE(reader.rewindFamilies());
    for (const char* name : {"A,]", "B"}) {
      ASSERT_FALSE(reader.nextFamily(family, filter));
      EXPECT_STREQ(name, family["name"].as<const char*>());
    }
    ASSERT_FALSE(reader.nextFamily(family, filter));
    EXPECT_TRUE(family.isNull());
  }
}

TEST(FontManifestReader, RejectsTruncatedArrayAfterValidFamily) {
  ScopedTempDir dir;
  const auto path = dir.path() / "short.json";
  std::ofstream(path) << R"({"families":[{"name":"A"},)";
  HalFile file;
  ASSERT_TRUE(file.open(path.c_str(), "rb"));
  FontManifestReader reader(file);
  ASSERT_FALSE(reader.locateFamilies());
  JsonDocument family, filter;
  filter["name"] = true;
  ASSERT_FALSE(reader.nextFamily(family, filter));
  EXPECT_TRUE(reader.nextFamily(family, filter));
}
