add_executable(BookPageCountsTest
  BookPageCountsTest.cpp
  ${REPO_ROOT}/lib/Epub/Epub/BookPageCounts.cpp
)

target_include_directories(BookPageCountsTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/chapter_html_slim_parser/stubs
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/lib/Serialization
)

target_link_libraries(BookPageCountsTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(BookPageCountsTest)
