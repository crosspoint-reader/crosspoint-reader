add_executable(UploadCancelCheckTest UploadCancelCheckTest.cpp)

target_include_directories(UploadCancelCheckTest PRIVATE ../../src)

target_link_libraries(UploadCancelCheckTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(UploadCancelCheckTest)
