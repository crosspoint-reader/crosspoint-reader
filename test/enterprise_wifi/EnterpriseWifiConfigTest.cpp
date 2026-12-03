#include <gtest/gtest.h>

#include "network/EnterpriseWifiConfig.h"

TEST(EnterpriseWifiConfig, LoginValidationRejectsEmptyOversizedAndNewlines) {
  EXPECT_TRUE(enterprise::isValidLogin({"alice@uni.edu", "s3cr3t!"}));
  EXPECT_FALSE(enterprise::isValidLogin({"", "s3cr3t!"}));
  EXPECT_FALSE(enterprise::isValidLogin({"alice", ""}));
  EXPECT_FALSE(enterprise::isValidLogin({"alice\nbob", "pass"}));
  EXPECT_FALSE(enterprise::isValidLogin({"alice\rbob", "pass"}));
  EXPECT_FALSE(enterprise::isValidLogin({std::string(128, 'a'), "pass"}));
  EXPECT_FALSE(enterprise::isValidLogin({"alice", std::string(128, 'p')}));
  EXPECT_TRUE(enterprise::isValidLogin({std::string(127, 'a'), std::string(127, 'p')}));
}

TEST(EnterpriseWifiConfig, NvsKeysFitEspLimitAndDifferAcrossSsids) {
  const std::string k1 = enterprise::nvsKeyForSsid("eduroam");
  const std::string k2 = enterprise::nvsKeyForSsid("Campus-8021X");
  const std::string kLong = enterprise::nvsKeyForSsid("12345678901234567890123456789012");
  EXPECT_LE(k1.size(), 15U);
  EXPECT_LE(k2.size(), 15U);
  EXPECT_LE(kLong.size(), 15U);
  EXPECT_EQ(k1, enterprise::nvsKeyForSsid("eduroam"));
  EXPECT_NE(k1, k2);
  EXPECT_NE(k1, kLong);
}

TEST(EnterpriseWifiConfig, MethodAndPhase2ParsingIsCaseInsensitive) {
  EXPECT_EQ(enterprise::parseMethod("peap"), enterprise::EapMethod::Peap);
  EXPECT_EQ(enterprise::parseMethod("PEAP"), enterprise::EapMethod::Peap);
  EXPECT_EQ(enterprise::parseMethod("ttls"), enterprise::EapMethod::Ttls);
  EXPECT_EQ(enterprise::parseMethod("TTLS"), enterprise::EapMethod::Ttls);
  EXPECT_EQ(enterprise::parseMethod(nullptr), enterprise::EapMethod::Peap);
  EXPECT_EQ(enterprise::parseMethod("unknown"), enterprise::EapMethod::Peap);

  EXPECT_EQ(enterprise::parsePhase2("pap"), enterprise::TtlsPhase2::Pap);
  EXPECT_EQ(enterprise::parsePhase2("PAP"), enterprise::TtlsPhase2::Pap);
  EXPECT_EQ(enterprise::parsePhase2("mschap"), enterprise::TtlsPhase2::Mschap);
  EXPECT_EQ(enterprise::parsePhase2("chap"), enterprise::TtlsPhase2::Chap);
  EXPECT_EQ(enterprise::parsePhase2("mschapv2"), enterprise::TtlsPhase2::Mschapv2);
  EXPECT_EQ(enterprise::parsePhase2(nullptr), enterprise::TtlsPhase2::Mschapv2);
}

TEST(EnterpriseWifiConfig, CertPathValidationRequiresProtectedCertsTree) {
  EXPECT_TRUE(enterprise::isSafeCertPath("/.crosspoint/certs/eduroam-ca.pem"));
  EXPECT_TRUE(enterprise::isSafeCertPath("/.CrossPoint/Certs/RADIUS.CRT"));
  EXPECT_TRUE(enterprise::isSafeCertPath("/.crosspoint/certs/sub/chain.pem"));
  EXPECT_FALSE(enterprise::isSafeCertPath("/Books/radius-ca.pem"));
  EXPECT_FALSE(enterprise::isSafeCertPath("/.crosspoint/certs2/ca.pem"));
  EXPECT_FALSE(enterprise::isSafeCertPath("/.crosspoint/certs/../secret.pem"));
  EXPECT_FALSE(enterprise::isSafeCertPath("/.crosspoint/certs/CA~1.PEM"));
  EXPECT_FALSE(enterprise::isSafeCertPath("relative/ca.pem"));
  EXPECT_FALSE(enterprise::isSafeCertPath("/.crosspoint/certs/ca.txt"));
  EXPECT_FALSE(enterprise::isSafeCertPath("/.crosspoint/certs/.pem"));
  EXPECT_FALSE(enterprise::isSafeCertPath(""));
}

TEST(EnterpriseWifiConfig, MarkerPasswordCannotCollideWithAsciiPsk) {
  EXPECT_TRUE(enterprise::isMarkerPassword(enterprise::kMarkerPassword));
  EXPECT_FALSE(enterprise::isMarkerPassword(""));
  EXPECT_FALSE(enterprise::isMarkerPassword("__enterprise__"));
  EXPECT_FALSE(enterprise::isMarkerPassword("regular-wifi-password"));
}
