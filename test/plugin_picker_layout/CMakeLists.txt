add_executable(PluginPickerLayoutTest
  PluginPickerLayoutTest.cpp
  ${REPO_ROOT}/freeink-sdk/libs/ui/FreeInkUI/src/FreeInkUI.cpp
)
target_include_directories(PluginPickerLayoutTest PRIVATE
  ${REPO_ROOT}/src
  ${REPO_ROOT}/freeink-sdk/libs/ui/FreeInkUI/include
)
target_link_libraries(PluginPickerLayoutTest PRIVATE crosspoint_builtin_fonts crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(PluginPickerLayoutTest)
