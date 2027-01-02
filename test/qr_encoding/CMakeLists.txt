add_executable(QrEncodingTest
  QrEncodingTest.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)

target_include_directories(QrEncodingTest PRIVATE
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/Utf8
)

target_link_libraries(QrEncodingTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(QrEncodingTest)
