#include <PiccoBootRecord.h>
#include <gtest/gtest.h>

#include <cstring>

using namespace picco_loader;

namespace {

// Records written by the loader repository's tools/mkstate.py.
// Sector 0 of an install: VALID, copy A, seq 1.
constexpr uint8_t kInstallRecord[96] = {
    0x50, 0x4c, 0x44, 0x52, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x03,
    0x90, 0xe2, 0x03, 0x00, 0x90, 0xe2, 0x03, 0x00, 0xda, 0x84, 0x3a, 0xf7, 0x7b, 0x54, 0x38, 0x77,
    0x0d, 0x40, 0xbd, 0xe9, 0xe6, 0x65, 0x05, 0x1e, 0x56, 0x3e, 0x0e, 0x08, 0xcf, 0x7a, 0x68, 0x65,
    0x66, 0x6c, 0x1f, 0x09, 0x5e, 0x43, 0x8b, 0x7f, 0xf1, 0x07, 0x05, 0x17, 0x5e, 0xa1, 0x76, 0x42,
    0xb2, 0xba, 0x42, 0xed, 0xa5, 0xdf, 0xc5, 0x1b, 0xd0, 0x3c, 0x93, 0x3b, 0x3e, 0xc3, 0xdf, 0xe4,
    0xcb, 0x14, 0xc6, 0x43, 0x49, 0x8a, 0x27, 0x94, 0x10, 0xb3, 0x90, 0xe6, 0xff, 0xff, 0xff, 0xff,
};
// An update to copy B one trial boot in: TRIAL, active B, fallback A, seq 2, one try used.
constexpr uint8_t kTrialRecord[96] = {
    0x50, 0x4c, 0x44, 0x52, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x02, 0x00, 0x03,
    0x90, 0xe2, 0x03, 0x00, 0x90, 0xe2, 0x03, 0x00, 0xda, 0x84, 0x3a, 0xf7, 0x7b, 0x54, 0x38, 0x77,
    0x0d, 0x40, 0xbd, 0xe9, 0xe6, 0x65, 0x05, 0x1e, 0x56, 0x3e, 0x0e, 0x08, 0xcf, 0x7a, 0x68, 0x65,
    0x66, 0x6c, 0x1f, 0x09, 0x5e, 0x43, 0x8b, 0x7f, 0xda, 0x04, 0x09, 0x00, 0xa5, 0x43, 0x25, 0xa9,
    0x7a, 0x98, 0x84, 0x05, 0xd8, 0xa7, 0xba, 0x0f, 0x4b, 0x2e, 0x53, 0x36, 0xf8, 0x5f, 0xae, 0xb8,
    0xc9, 0xa1, 0xca, 0x6f, 0x0f, 0xd7, 0x3a, 0x3b, 0xf7, 0xb2, 0xa5, 0xef, 0xfe, 0xff, 0xff, 0xff,
};

BootRecord load(const uint8_t (&bytes)[96]) {
  BootRecord r;
  std::memcpy(&r, bytes, sizeof(r));
  return r;
}

BootRecord erased() {
  BootRecord r;
  std::memset(&r, 0xFF, sizeof(r));
  return r;
}

}  // namespace

TEST(PiccoBootRecord, ReadsLoaderRecords) {
  const BootRecord install = load(kInstallRecord);
  EXPECT_TRUE(isValid(install));
  EXPECT_EQ(install.seq, 1u);
  EXPECT_EQ(install.active, kSlotA);
  EXPECT_EQ(install.state, kStateValid);
  EXPECT_EQ(install.maxTries, 3);
  EXPECT_EQ(install.len[0], 254608u);
  EXPECT_EQ(recordCrc(install), 0xe690b310u);
  EXPECT_EQ(triesUsed(install), 0);

  const BootRecord trial = load(kTrialRecord);
  EXPECT_TRUE(isValid(trial));
  EXPECT_EQ(trial.seq, 2u);
  EXPECT_EQ(trial.active, kSlotB);
  EXPECT_EQ(trial.state, kStateTrial);
  EXPECT_EQ(trial.fallback, kSlotA);
  EXPECT_EQ(recordCrc(trial), 0xefa5b2f7u);
  EXPECT_EQ(triesUsed(trial), 1);
}

TEST(PiccoBootRecord, TriesAreOutsideTheCrc) {
  BootRecord r = load(kTrialRecord);
  r.tries = 0xFFFFFFF8u;
  EXPECT_TRUE(isValid(r));
  EXPECT_EQ(triesUsed(r), 3);
}

TEST(PiccoBootRecord, RejectsDamagedRecords) {
  EXPECT_FALSE(isValid(erased()));

  // A power cut halfway through the write: the second half is still erased.
  BootRecord torn = erased();
  std::memcpy(&torn, kTrialRecord, sizeof(torn) / 2);
  EXPECT_FALSE(isValid(torn));

  for (size_t i = 0; i < offsetof(BootRecord, tries); ++i) {
    uint8_t bytes[96];
    std::memcpy(bytes, kTrialRecord, sizeof(bytes));
    bytes[i] ^= 0x01;
    BootRecord r;
    std::memcpy(&r, bytes, sizeof(r));
    EXPECT_FALSE(isValid(r)) << "flipped byte " << i;
  }
}

TEST(PiccoBootRecord, RejectsOutOfRangeFieldsWithGoodCrc) {
  const BootRecord base = load(kInstallRecord);
  BootRecord r = base;
  r.active = 2;
  seal(r);
  EXPECT_FALSE(isValid(r));
  r = base;
  r.fallback = 2;
  seal(r);
  EXPECT_FALSE(isValid(r));
  r = base;
  r.state = 3;
  seal(r);
  EXPECT_FALSE(isValid(r));
  r = base;
  r.format = 2;
  seal(r);
  EXPECT_FALSE(isValid(r));
}

TEST(PiccoBootRecord, PicksNewestValid) {
  const BootRecord install = load(kInstallRecord);
  const BootRecord trial = load(kTrialRecord);
  EXPECT_EQ(pickNewest(install, trial), 1);
  EXPECT_EQ(pickNewest(trial, install), 0);
  EXPECT_EQ(pickNewest(install, erased()), 0);
  EXPECT_EQ(pickNewest(erased(), trial), 1);
  EXPECT_EQ(pickNewest(erased(), erased()), -1);
  EXPECT_EQ(pickNewest(install, install), 0);
}

TEST(PiccoBootRecord, NextRecordGoesToTheOtherSector) {
  const BootRecord records[2] = {load(kInstallRecord), erased()};
  BootRecord next = nextRecord(records, 0);
  EXPECT_EQ(next.seq, 2u);
  EXPECT_EQ(next.active, kSlotA);
  EXPECT_EQ(std::memcmp(next.sha256, records[0].sha256, sizeof(next.sha256)), 0);
  EXPECT_EQ(targetSector(0), 1);
  EXPECT_EQ(targetSector(1), 0);
  EXPECT_EQ(targetSector(-1), 0);

  // A TRIAL record for copy B, as an update writes it, matches mkstate.py byte for byte
  // apart from the tries word.
  next.active = kSlotB;
  next.state = kStateTrial;
  next.fallback = kSlotA;
  std::memcpy(next.sha256[1], kTrialRecord + offsetof(BootRecord, sha256) + 32, 32);
  seal(next);
  EXPECT_TRUE(isValid(next));
  EXPECT_EQ(next.tries, 0xFFFFFFFFu);
  EXPECT_EQ(std::memcmp(&next, kTrialRecord, offsetof(BootRecord, tries)), 0);
}

TEST(PiccoBootRecord, FreshRecordWithoutAValidOne) {
  const BootRecord records[2] = {erased(), erased()};
  BootRecord r = nextRecord(records, -1);
  seal(r);
  EXPECT_TRUE(isValid(r));
  EXPECT_EQ(r.seq, 1u);
  EXPECT_EQ(r.active, kSlotA);
  EXPECT_EQ(r.state, kStateValid);
  EXPECT_EQ(r.maxTries, kDefaultMaxTries);
  EXPECT_EQ(r.len[0], 0u);
}

TEST(PiccoBootRecord, SlotOfAddress) {
  EXPECT_EQ(slotOf(0xE0000), kNoSlot);
  EXPECT_EQ(slotOf(0xF0000), kNoSlot);
  EXPECT_EQ(slotOf(0x0FFFFF), kNoSlot);
  EXPECT_EQ(slotOf(0x100000), kSlotA);
  EXPECT_EQ(slotOf(0x81FFFF), kSlotA);
  EXPECT_EQ(slotOf(0x820000), kSlotB);
  EXPECT_EQ(slotOf(0xF3FFFF), kSlotB);
  EXPECT_EQ(slotOf(0xF40000), kNoSlot);
  EXPECT_EQ(slotOf(0xFFFFFFFF), kNoSlot);
}
