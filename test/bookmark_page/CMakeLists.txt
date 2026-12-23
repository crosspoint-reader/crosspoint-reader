add_executable(BookmarkPageTest BookmarkPageTest.cpp)

target_include_directories(BookmarkPageTest PRIVATE
  ${REPO_ROOT}/src
)

target_link_libraries(BookmarkPageTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(BookmarkPageTest)
