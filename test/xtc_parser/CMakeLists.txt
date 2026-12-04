# Build the normal XTC parser suite under both the supported default config and
# the unsupported X4 Pro config. The parser is shared code; this guards that a
# future device gate does not break mixed-size or malformed-page handling on
# unsupported builds.
function(add_xtc_parser_test target)
  add_executable(${target}
    XtcParserTest.cpp
    ${REPO_ROOT}/lib/Xtc/Xtc/XtcParser.cpp
  )
  target_include_directories(${target} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${REPO_ROOT}/lib/Xtc/Xtc
  )
  target_link_libraries(${target} PRIVATE crosspoint_test_common GTest::gtest_main)
endfunction()

add_xtc_parser_test(XtcParserTest)
gtest_discover_tests(XtcParserTest)

add_xtc_parser_test(XtcParserX4ProBaselineTest)
target_compile_definitions(XtcParserX4ProBaselineTest PRIVATE FREEINK_DEVICE_X4PRO=1)
gtest_discover_tests(XtcParserX4ProBaselineTest TEST_PREFIX "X4ProBaseline.")
