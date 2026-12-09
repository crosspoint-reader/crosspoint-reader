add_executable(ReaderLayoutSettingsTest
  ReaderLayoutSettingsTest.cpp
)

target_include_directories(ReaderLayoutSettingsTest PRIVATE
  ${REPO_ROOT}/src
)

target_link_libraries(ReaderLayoutSettingsTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(ReaderLayoutSettingsTest)
