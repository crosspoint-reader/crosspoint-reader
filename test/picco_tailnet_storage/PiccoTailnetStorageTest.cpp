#include <gtest/gtest.h>

#include <map>
#include <string>

#include "PiccoTailnetStorage.h"
#include "tailtiny.h"

std::map<std::string, std::map<std::string, size_t>> storage;
std::string failClear;

bool tailtiny_has_saved_identity() {
  const auto& identity = storage["microlink"];
  return identity.count("machine_pri") && identity.at("machine_pri") == 32 &&
         identity.count("wg_private") && identity.at("wg_private") == 32 &&
         identity.count("disco_pri") && identity.at("disco_pri") == 32;
}

esp_err_t tailtiny_forget_identity() {
  if (failClear == "ml_peers") return 1;
  storage["ml_peers"].clear();
  if (failClear == "microlink") return 1;
  storage["microlink"].clear();
  return ESP_OK;
}

class PiccoTailnetStorageTest : public testing::Test {
 protected:
  void SetUp() override {
    storage = {
        {"picco_tailnet", {{"enrolled", 1}}},
        {"microlink", {{"machine_pri", 32}, {"wg_private", 32}, {"disco_pri", 32}}},
        {"ml_peers", {{"tbl", 100}}},
        {"ml_config", {{"setting", 1}}},
    };
    failClear.clear();
  }
};

TEST_F(PiccoTailnetStorageTest, ForgetClearsIdentityAndPeersWithoutClearingOtherSettings) {
  ASSERT_TRUE(piccoTailnet::isEnrolled());
  ASSERT_TRUE(piccoTailnet::forgetStoredIdentity());

  EXPECT_FALSE(piccoTailnet::isEnrolled());
  EXPECT_TRUE(storage.at("microlink").empty());
  EXPECT_TRUE(storage.at("ml_peers").empty());
  EXPECT_EQ(storage.at("ml_config").at("setting"), 1u);
}

TEST_F(PiccoTailnetStorageTest, InterruptedForgetBlocksEnrollmentUntilCleanupCompletes) {
  failClear = "ml_peers";
  EXPECT_FALSE(piccoTailnet::forgetStoredIdentity());
  EXPECT_FALSE(piccoTailnet::isEnrolled());
  EXPECT_FALSE(piccoTailnet::completeForget());
  EXPECT_FALSE(piccoTailnet::saveEnrollment());

  failClear.clear();
  ASSERT_TRUE(piccoTailnet::completeForget());
  EXPECT_FALSE(piccoTailnet::isEnrolled());
  EXPECT_TRUE(storage.at("ml_peers").empty());
}
