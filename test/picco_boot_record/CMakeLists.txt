add_executable(PiccoBootRecordTest
  PiccoBootRecordTest.cpp
  ${REPO_ROOT}/src/network/PiccoBootRecord.cpp
)

target_include_directories(PiccoBootRecordTest PRIVATE
  ${REPO_ROOT}/src/network
)

target_compile_definitions(PiccoBootRecordTest PRIVATE FREEINK_DEVICE_PICCO=1)

target_link_libraries(PiccoBootRecordTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(PiccoBootRecordTest)
