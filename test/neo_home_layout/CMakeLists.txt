add_executable(NeoHomeLayoutTest NeoHomeLayoutTest.cpp)
target_include_directories(NeoHomeLayoutTest PRIVATE
  ${REPO_ROOT}/src
  ${REPO_ROOT}/freeink-sdk/libs/ui/FreeInkUI/include
)
target_link_libraries(NeoHomeLayoutTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(NeoHomeLayoutTest)
