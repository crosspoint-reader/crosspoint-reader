add_executable(LibraryTabMaskTest
  LibraryTabMaskTest.cpp
)

target_include_directories(LibraryTabMaskTest PRIVATE
  ${REPO_ROOT}/src
)

target_link_libraries(LibraryTabMaskTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(LibraryTabMaskTest)
