add_executable(EdgeLightLevelTest EdgeLightLevelTest.cpp)

target_include_directories(EdgeLightLevelTest PRIVATE ../../src)

target_link_libraries(EdgeLightLevelTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(EdgeLightLevelTest)
