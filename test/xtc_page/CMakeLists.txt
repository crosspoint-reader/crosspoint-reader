function(add_xtc_page_render_test target)
  add_executable(${target}
    XtcPageRenderTest.cpp
  )
  target_include_directories(${target} PRIVATE
    ${REPO_ROOT}/src/activities/reader
  )
  target_link_libraries(${target} PRIVATE crosspoint_test_common GTest::gtest_main)
endfunction()

add_xtc_page_render_test(XtcPageRenderTest)
gtest_discover_tests(XtcPageRenderTest)

add_xtc_page_render_test(XtcPageRenderX4ProBaselineTest)
target_compile_definitions(XtcPageRenderX4ProBaselineTest PRIVATE FREEINK_DEVICE_X4PRO=1)
gtest_discover_tests(XtcPageRenderX4ProBaselineTest TEST_PREFIX "X4ProBaseline.")

function(add_xtc_normal_clip_test target)
  add_executable(${target}
    XtcNormalClipTest.cpp
  )
  target_include_directories(${target} PRIVATE
    ${REPO_ROOT}/src/activities/reader
  )
  target_link_libraries(${target} PRIVATE crosspoint_test_common GTest::gtest_main)
endfunction()

add_xtc_normal_clip_test(XtcNormalClipTest)
gtest_discover_tests(XtcNormalClipTest)

add_xtc_normal_clip_test(XtcNormalClipX4ProBaselineTest)
target_compile_definitions(XtcNormalClipX4ProBaselineTest PRIVATE FREEINK_DEVICE_X4PRO=1)
gtest_discover_tests(XtcNormalClipX4ProBaselineTest TEST_PREFIX "X4ProBaseline.")
