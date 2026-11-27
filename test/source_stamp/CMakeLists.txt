add_executable(SourceStampTest
  SourceStampTest.cpp
  ${REPO_ROOT}/lib/Epub/Epub/SourceStamp.cpp
)

# The in-memory card from the library builder tests.
target_include_directories(SourceStampTest PRIVATE
  ${REPO_ROOT}/test/library_builder/stubs
  ${REPO_ROOT}/lib/Epub/Epub
)

target_link_libraries(SourceStampTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(SourceStampTest)
