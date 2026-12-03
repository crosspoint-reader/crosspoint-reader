add_executable(SectionHeaderTest
  SectionHeaderTest.cpp
)
# Serialization.h includes HalStorage.h; the library builder's host stub stands in for it.
target_include_directories(SectionHeaderTest PRIVATE
  ${REPO_ROOT}/lib/Epub/Epub
  ${REPO_ROOT}/lib/Serialization
  ${REPO_ROOT}/test/library_builder/stubs
)
target_link_libraries(SectionHeaderTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(SectionHeaderTest)
