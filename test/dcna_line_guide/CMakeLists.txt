add_executable(LineGuideTest
  LineGuideTest.cpp
  ${REPO_ROOT}/lib/Epub/Epub/LineGuide.cpp
)

target_compile_definitions(LineGuideTest PRIVATE DCNA_HOST_TEST=1)

target_include_directories(LineGuideTest PRIVATE
  ${REPO_ROOT}/lib/Epub
)

target_link_libraries(LineGuideTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(LineGuideTest)
