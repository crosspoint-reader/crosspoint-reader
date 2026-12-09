#include <gtest/gtest.h>

#include "dcna/ReaderLayoutSettings.h"

namespace {

TEST(ReaderLayoutSettingsTest, ClampMarginBoundsAndStep) {
  EXPECT_EQ(dcna::clampMargin(-3), 0);
  EXPECT_EQ(dcna::clampMargin(0), 0);
  EXPECT_EQ(dcna::clampMargin(5), 4);
  EXPECT_EQ(dcna::clampMargin(40), 40);
  EXPECT_EQ(dcna::clampMargin(79), 78);
  EXPECT_EQ(dcna::clampMargin(80), 80);
  EXPECT_EQ(dcna::clampMargin(81), 80);
}

TEST(ReaderLayoutSettingsTest, ClampLinePercentBoundsAndNearestStep) {
  EXPECT_EQ(dcna::clampLinePercent(99), 100);
  EXPECT_EQ(dcna::clampLinePercent(100), 100);
  EXPECT_EQ(dcna::clampLinePercent(137), 135);
  EXPECT_EQ(dcna::clampLinePercent(138), 140);
  EXPECT_EQ(dcna::clampLinePercent(145), 145);
  EXPECT_EQ(dcna::clampLinePercent(200), 200);
  EXPECT_EQ(dcna::clampLinePercent(250), 200);
}

TEST(ReaderLayoutSettingsTest, LegacyLineSpacingIndexMapping) {
  EXPECT_EQ(dcna::linePercentFromLegacyIndex(0), 100);
  EXPECT_EQ(dcna::linePercentFromLegacyIndex(1), 110);
  EXPECT_EQ(dcna::linePercentFromLegacyIndex(2), 120);
  EXPECT_EQ(dcna::linePercentFromLegacyIndex(3), 130);
  EXPECT_EQ(dcna::linePercentFromLegacyIndex(4), 145);
  EXPECT_EQ(dcna::linePercentFromLegacyIndex(5), 160);
  EXPECT_EQ(dcna::linePercentFromLegacyIndex(6), 175);
  EXPECT_EQ(dcna::linePercentFromLegacyIndex(7), 120);
  EXPECT_EQ(dcna::linePercentFromLegacyIndex(9), 120);
  EXPECT_EQ(dcna::linePercentFromLegacyIndex(255), 120);
}

TEST(ReaderLayoutSettingsTest, LineCompressionFromPercent) {
  EXPECT_FLOAT_EQ(dcna::lineCompressionFromPercent(100), 1.0f);
  EXPECT_FLOAT_EQ(dcna::lineCompressionFromPercent(120), 1.2f);
  EXPECT_FLOAT_EQ(dcna::lineCompressionFromPercent(145), 1.45f);
  EXPECT_FLOAT_EQ(dcna::lineCompressionFromPercent(200), 2.0f);
}

TEST(ReaderLayoutSettingsTest, MigrateLegacySettingsWhenDcnaKeysAbsent) {
  const auto migrated = dcna::migrateLegacyReaderLayout(
      /*hasMarginH=*/false, /*savedMarginH=*/0,
      /*hasMarginV=*/false, /*savedMarginV=*/0,
      /*hasLinePercent=*/false, /*savedLinePercent=*/0,
      /*legacyMargin=*/20, /*legacyLineSpacing=*/4);
  EXPECT_EQ(migrated.marginH, 20);
  EXPECT_EQ(migrated.marginV, 20);
  EXPECT_EQ(migrated.linePercent, 145);
  EXPECT_TRUE(migrated.migrated);
}

TEST(ReaderLayoutSettingsTest, PreserveExistingDcnaSettingsAndClamp) {
  const auto preserved = dcna::migrateLegacyReaderLayout(
      /*hasMarginH=*/true, /*savedMarginH=*/13,
      /*hasMarginV=*/true, /*savedMarginV=*/44,
      /*hasLinePercent=*/true, /*savedLinePercent=*/153,
      /*legacyMargin=*/10, /*legacyLineSpacing=*/2);
  EXPECT_EQ(preserved.marginH, 12);
  EXPECT_EQ(preserved.marginV, 44);
  EXPECT_EQ(preserved.linePercent, 155);
  EXPECT_FALSE(preserved.migrated);
}

TEST(ReaderLayoutSettingsTest, DowngradeLegacyMapping) {
  EXPECT_EQ(dcna::legacyIndexFromLinePercent(100), 0);
  EXPECT_EQ(dcna::legacyIndexFromLinePercent(145), 4);
  EXPECT_EQ(dcna::legacyIndexFromLinePercent(160), 5);
  EXPECT_EQ(dcna::legacyIndexFromLinePercent(200), 6);
  EXPECT_EQ(dcna::legacyMarginFromPx(0), 5);
  EXPECT_EQ(dcna::legacyMarginFromPx(24), 25);
  EXPECT_EQ(dcna::legacyMarginFromPx(80), 40);
}

}  // namespace
