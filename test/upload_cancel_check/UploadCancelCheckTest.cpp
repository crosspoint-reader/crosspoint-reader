#include <gtest/gtest.h>

#include <vector>

#include "util/UploadCancelCheck.h"

namespace {

// One input sample: whether it reports Back/Home, and whether a key is still down.
struct Sample {
  bool requested = false;
  bool inputActive = false;
};

struct CheckResult {
  bool cancelled = false;
  int samples = 0;
  int waits = 0;
};

CheckResult check(const std::vector<Sample>& script) {
  CheckResult run;
  const Sample* current = nullptr;
  run.cancelled =
      uploadCancelRequested([&] { current = &script.at(run.samples++); }, [&] { return current->requested; },
                            [&] { return current->inputActive; }, [&] { run.waits++; });
  return run;
}

}  // namespace

TEST(UploadCancelCheck, KeepsFirstSampleEventThatTheResampleWouldClear) {
  // Power-button Back or Home with another key held: the next sample no longer reports it.
  const CheckResult run = check({{true, true}, {false, true}});
  EXPECT_TRUE(run.cancelled);
  EXPECT_EQ(run.samples, 1);
  EXPECT_EQ(run.waits, 0);
}

TEST(UploadCancelCheck, ResampleCatchesBackStillBouncing) {
  const CheckResult run = check({{false, true}, {true, true}});
  EXPECT_TRUE(run.cancelled);
  EXPECT_EQ(run.samples, 2);
  EXPECT_EQ(run.waits, 1);
}

TEST(UploadCancelCheck, KeyDownWithoutBackDoesNotCancel) {
  const CheckResult run = check({{false, true}, {false, false}});
  EXPECT_FALSE(run.cancelled);
  EXPECT_EQ(run.samples, 2);
  EXPECT_EQ(run.waits, 1);
}

TEST(UploadCancelCheck, IdleInputTakesOneSample) {
  const CheckResult run = check({{false, false}});
  EXPECT_FALSE(run.cancelled);
  EXPECT_EQ(run.samples, 1);
  EXPECT_EQ(run.waits, 0);
}
