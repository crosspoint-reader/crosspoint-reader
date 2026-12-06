add_executable(PiccoTailnetStorageTest
  PiccoTailnetStorageTest.cpp
  ${REPO_ROOT}/lib/PiccoTailnet/PiccoTailnetStorage.cpp
)

target_include_directories(PiccoTailnetStorageTest PRIVATE
  stubs
  ${REPO_ROOT}/lib/PiccoTailnet
)
target_compile_definitions(PiccoTailnetStorageTest PRIVATE CROSSPOINT_PICCO_TAILNET)
target_link_libraries(PiccoTailnetStorageTest PRIVATE crosspoint_test_common GTest::gtest_main)

gtest_discover_tests(PiccoTailnetStorageTest)
