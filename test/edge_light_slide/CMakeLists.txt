add_executable(EdgeLightSlideTest EdgeLightSlideTest.cpp ../../src/util/EdgeLightSlide.cpp)

target_include_directories(EdgeLightSlideTest PRIVATE stubs ../../src)

target_link_libraries(EdgeLightSlideTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(EdgeLightSlideTest)
