add_executable(EnterpriseWifiConfigTest EnterpriseWifiConfigTest.cpp)

target_include_directories(EnterpriseWifiConfigTest PRIVATE
  ${REPO_ROOT}/src
)

target_link_libraries(EnterpriseWifiConfigTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(EnterpriseWifiConfigTest)
