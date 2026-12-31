add_executable(TapZonesTest TapZonesTest.cpp)

target_link_libraries(TapZonesTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(TapZonesTest)
