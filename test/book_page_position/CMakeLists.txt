add_executable(BookPagePositionTest
  BookPagePositionTest.cpp
)

target_link_libraries(BookPagePositionTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(BookPagePositionTest)
