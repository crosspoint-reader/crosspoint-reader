add_executable(SoutheastAsianBreaksTest
  SoutheastAsianBreaksTest.cpp
  ${REPO_ROOT}/lib/Epub/Epub/SoutheastAsianBreaks.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)

target_include_directories(SoutheastAsianBreaksTest PRIVATE
  ${REPO_ROOT}/lib/Epub
  ${REPO_ROOT}/lib/Utf8
)

target_link_libraries(SoutheastAsianBreaksTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(SoutheastAsianBreaksTest)
