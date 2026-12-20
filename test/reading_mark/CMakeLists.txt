add_executable(ReadingMarkTest ReadingMarkTest.cpp)

target_include_directories(ReadingMarkTest PRIVATE ../../src)

target_link_libraries(ReadingMarkTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(ReadingMarkTest)
