#include <KOReaderCredentialStore.h>
#include <ObfuscationUtils.h>
#include <gtest/gtest.h>

bool PersistableStoreBase::writeDocToFile(const char* path, const JsonDocument& doc) {
  std::string json;
  serializeJson(doc, json);
  return !doc.overflowed() && Storage.writeFile(path, json);
}

std::string PersistableStoreBase::extractPassword(JsonVariantConst doc, bool&) {
  return obfuscation::deobfuscateFromBase64(doc["password_obf"] | "");
}

TEST(SyncSettings, NewProfileCopiesPreferencesAndHeaderNamesWithoutCredentials) {
  fake::reset();
  constexpr auto source = "/.crosspoint/profiles/1/koreader.json";
  constexpr auto target = "/.crosspoint/profiles/2/koreader.json";
  auto& store = KOREADER_STORE;
  store.setFilePath(source);
  store.setCredentials("original-user", "original-password");
  store.setServerUrl("https://sync.example.org");
  store.setServerType(KOReaderServerType::OTHER);
  store.setMatchMethod(DocumentMatchMethod::BINARY);
  store.setSendMetadata(false);
  store.setSyncBehavior(KOReaderSyncBehavior::ASK_EVERY_TIME);
  store.setSyncClippings(true);
  store.setSyncOnSleep(true);
  store.setCustomHeader(0, "X-First", "first-token");
  store.setCustomHeader(1, "X-Second", "second-token");
  ASSERT_TRUE(store.saveToFile());
  const auto original = fake::files.at(source)->bytes;
  ASSERT_TRUE(store.saveForNewProfile(target));
  EXPECT_STREQ(store.getFilePath(), source);
  EXPECT_EQ(store.getUsername(), "original-user");
  EXPECT_EQ(store.getPassword(), "original-password");
  EXPECT_EQ(store.getCustomHeaders()[0].value, "first-token");
  EXPECT_EQ(store.getCustomHeaders()[1].value, "second-token");
  EXPECT_EQ(fake::files.at(source)->bytes, original);

  const auto& bytes = fake::files.at(target)->bytes;
  JsonDocument copy, expected;
  ASSERT_FALSE(deserializeJson(copy, bytes.data(), bytes.size()));
  ASSERT_FALSE(deserializeJson(expected, original.data(), original.size()));
  ASSERT_EQ(expected["username"], "original-user");
  ASSERT_EQ(expected["password_obf"], "encoded-original-password");
  ASSERT_EQ(expected["headers"][0]["value_obf"], "encoded-first-token");
  ASSERT_EQ(expected["headers"][1]["value_obf"], "encoded-second-token");
  expected["headers"][0].remove("value_obf");
  expected["headers"][1].remove("value_obf");
  expected.remove("username");
  expected.remove("password_obf");
  EXPECT_TRUE(copy.as<JsonVariantConst>() == expected.as<JsonVariantConst>());
  EXPECT_TRUE(copy["password"].isNull());

  store.setServerUrl("");
  store.setSyncOnSleep(false);
  ASSERT_TRUE(store.fromJson(copy.as<JsonVariantConst>()));
  EXPECT_FALSE(store.hasCredentials());
  EXPECT_TRUE(store.getUsername().empty());
  EXPECT_TRUE(store.getPassword().empty());
  EXPECT_EQ(store.getServerUrl(), "https://sync.example.org");
  EXPECT_EQ(store.getServerType(), KOReaderServerType::OTHER);
  EXPECT_EQ(store.getMatchMethod(), DocumentMatchMethod::BINARY);
  EXPECT_FALSE(store.getSendMetadata());
  EXPECT_EQ(store.getSyncBehavior(), KOReaderSyncBehavior::ASK_EVERY_TIME);
  EXPECT_TRUE(store.getSyncClippings());
  EXPECT_TRUE(store.getSyncOnSleep());
  EXPECT_EQ(store.getCustomHeaders()[0].name, "X-First");
  EXPECT_TRUE(store.getCustomHeaders()[0].value.empty());
  EXPECT_EQ(store.getCustomHeaders()[1].name, "X-Second");
  EXPECT_TRUE(store.getCustomHeaders()[1].value.empty());
  store.setFilePath(target);
  store.setCredentials("new-user", "new-password");
  store.setSyncOnSleep(false);
  ASSERT_TRUE(store.saveToFile());
  EXPECT_EQ(fake::files.at(source)->bytes, original);
}

TEST(SyncSettings, SecondHeaderKeepsItsSlotAndCanReceiveANewValue) {
  fake::reset();
  constexpr auto target = "/.crosspoint/profiles/1/koreader.json";
  auto& store = KOREADER_STORE;
  store.setCustomHeader(0, "", "");
  store.setCustomHeader(1, "Authorization", "Bearer original");
  ASSERT_TRUE(store.saveForNewProfile(target));
  JsonDocument copy;
  const auto& bytes = fake::files.at(target)->bytes;
  ASSERT_FALSE(deserializeJson(copy, bytes.data(), bytes.size()));
  ASSERT_TRUE(store.fromJson(copy.as<JsonVariantConst>()));
  EXPECT_TRUE(store.getCustomHeaders()[0].name.empty());
  EXPECT_EQ(store.getCustomHeaders()[1].name, "Authorization");
  EXPECT_TRUE(store.getCustomHeaders()[1].value.empty());

  store.setCustomHeader(1, "Authorization", "Bearer personal");
  JsonDocument saved;
  store.toJson(saved);
  store.setCustomHeader(1, "", "");
  ASSERT_TRUE(store.fromJson(saved.as<JsonVariantConst>()));
  EXPECT_EQ(store.getCustomHeaders()[1].value, "Bearer personal");
}
