add_executable(SentenceMiningTest
  SentenceMiningTest.cpp
  ${REPO_ROOT}/lib/SentenceMining/SentenceMiningCsv.cpp
  ${REPO_ROOT}/lib/SentenceMining/Furigana.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)

target_include_directories(SentenceMiningTest PRIVATE
  ${REPO_ROOT}/lib/SentenceMining
  ${REPO_ROOT}/lib/Utf8
)

target_link_libraries(SentenceMiningTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(SentenceMiningTest)
