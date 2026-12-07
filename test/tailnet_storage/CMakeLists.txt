add_executable(TailnetStorageTest
  TailnetStorageTest.cpp
  ${REPO_ROOT}/lib/Tailnet/TailnetStorage.cpp
)

target_include_directories(TailnetStorageTest PRIVATE
  stubs
  ${REPO_ROOT}/lib/Tailnet
)
target_compile_definitions(TailnetStorageTest PRIVATE CROSSPOINT_TAILNET)
target_link_libraries(TailnetStorageTest PRIVATE crosspoint_test_common GTest::gtest_main)

gtest_discover_tests(TailnetStorageTest)
