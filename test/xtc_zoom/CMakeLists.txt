find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_package(Threads REQUIRED)
FetchContent_GetProperties(arduinojson)
add_test(NAME xtc_zoom_build_gate COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_xtc_zoom_build_gate.py)
add_test(NAME xtc_reader_menu_flow COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_xtc_reader_menu.py)
add_test(NAME xtc_reader_menu_fresh_first_pass
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_xtc_reader_menu.py fresh_first_pass)
add_test(NAME xtc_reader_menu_toggle_render_lock
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_xtc_reader_menu.py toggle_render_lock)
add_test(NAME xtc_long_confirm_persistence
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_xtc_long_confirm_persistence.py
          ${arduinojson_SOURCE_DIR}/src)

add_executable(XtcZoomTest
  XtcZoomTest.cpp
)
target_include_directories(XtcZoomTest PRIVATE
  ${REPO_ROOT}/src/activities/reader
)
target_link_libraries(XtcZoomTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(XtcZoomTest)

add_executable(XtcZoomInputTest
  XtcZoomInputTest.cpp
)
target_include_directories(XtcZoomInputTest PRIVATE
  ${REPO_ROOT}/src/activities/reader
)
target_link_libraries(XtcZoomInputTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(XtcZoomInputTest)

add_executable(XtcZoomRenderTest
  XtcZoomRenderTest.cpp
)
target_include_directories(XtcZoomRenderTest PRIVATE
  ${REPO_ROOT}/src/activities/reader
)
target_link_libraries(XtcZoomRenderTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(XtcZoomRenderTest)

set(XTC_ZOOM_REGRESSIONS_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/test_xtc_zoom_regressions.py)
set(XTC_ZOOM_REGRESSIONS_GENERATED ${CMAKE_CURRENT_BINARY_DIR}/XtcZoomRegressions.generated.cpp)

add_custom_command(
  OUTPUT ${XTC_ZOOM_REGRESSIONS_GENERATED}
  COMMAND ${Python3_EXECUTABLE} ${XTC_ZOOM_REGRESSIONS_SCRIPT} --emit-source ${XTC_ZOOM_REGRESSIONS_GENERATED}
  DEPENDS
    ${XTC_ZOOM_REGRESSIONS_SCRIPT}
    ${REPO_ROOT}/src/activities/reader/XtcReaderActivity.cpp
    ${REPO_ROOT}/src/activities/reader/XtcReaderActivity.h
    ${REPO_ROOT}/src/activities/reader/XtcPageRender.h
    ${REPO_ROOT}/src/activities/reader/ReaderActivity.cpp
    ${REPO_ROOT}/src/activities/reader/ReaderActivity.h
    ${REPO_ROOT}/src/activities/reader/ReaderUtils.h
  COMMENT "Generating XTC zoom regression harness"
  VERBATIM
)

add_executable(XtcZoomRegressions
  ${XTC_ZOOM_REGRESSIONS_GENERATED}
  ${REPO_ROOT}/src/activities/reader/ReaderSession.cpp
)
target_compile_definitions(XtcZoomRegressions PRIVATE
  FREEINK_DEVICE_X3=1
  FREEINK_DEVICE_X4=1
)
target_include_directories(XtcZoomRegressions PRIVATE
  ${REPO_ROOT}/src
  ${REPO_ROOT}/src/activities/reader
)
target_link_libraries(XtcZoomRegressions PRIVATE crosspoint_test_common Threads::Threads)

# Same generated harness, compiled as the unsupported X4 Pro baseline. This
# keeps the plain-end-screen and reader-baseline checks in the non-X3/X4
# preprocessor configuration.
add_executable(XtcZoomRegressionsUnsupported
  ${XTC_ZOOM_REGRESSIONS_GENERATED}
  ${REPO_ROOT}/src/activities/reader/ReaderSession.cpp
)
target_compile_definitions(XtcZoomRegressionsUnsupported PRIVATE
  FREEINK_DEVICE_X4PRO=1
)
target_include_directories(XtcZoomRegressionsUnsupported PRIVATE
  ${REPO_ROOT}/src
  ${REPO_ROOT}/src/activities/reader
)
target_link_libraries(XtcZoomRegressionsUnsupported PRIVATE crosspoint_test_common Threads::Threads)

add_test(NAME xtc_zoom_rotation_mode_orientation_viewport
  COMMAND XtcZoomRegressions rotation_mode_orientation_viewport)
add_test(NAME xtc_zoom_rotation_page_boundaries_end_return
  COMMAND XtcZoomRegressions rotation_page_boundaries_end_return)
add_test(NAME xtc_zoom_rotation_long_exit_portrait
  COMMAND XtcZoomRegressions rotation_long_exit_portrait)
add_test(NAME xtc_zoom_rotation_short_direction_toggle
  COMMAND XtcZoomRegressions rotation_short_direction_toggle)
add_test(NAME xtc_zoom_rotation_repeated_mode_direction_transitions
  COMMAND XtcZoomRegressions rotation_repeated_mode_direction_transitions)
add_test(NAME xtc_zoom_rotation_local_remote_lock_identity
  COMMAND XtcZoomRegressions rotation_local_remote_lock_identity)
add_test(NAME xtc_zoom_rotation_render_viewport_origin
  COMMAND XtcZoomRegressions rotation_render_viewport_origin)
add_test(NAME xtc_normal_oversized_fit_width
  COMMAND XtcZoomRegressions normal_oversized_fit_width)
add_test(NAME xtc_normal_oversized_navigation
  COMMAND XtcZoomRegressions normal_oversized_navigation)
add_test(NAME xtc_normal_fit_width_sampling
  COMMAND XtcZoomRegressions normal_fit_width_sampling)
add_test(NAME xtc_normal_small_overflow
  COMMAND XtcZoomRegressions normal_small_overflow)
add_test(NAME xtc_normal_half_paging
  COMMAND XtcZoomRegressions normal_half_paging)
add_test(NAME xtc_normal_half_status
  COMMAND XtcZoomRegressions normal_half_status)
add_test(NAME xtc_rotation_half_paging
  COMMAND XtcZoomRegressions rotation_half_paging)
add_test(NAME xtc_zoom_fitted_coverage
  COMMAND XtcZoomRegressions zoom_fitted_coverage)
add_test(NAME xtc_zoom_tall_coverage
  COMMAND XtcZoomRegressions zoom_tall_coverage)
add_test(NAME xtc_zoom_fit_thresholds
  COMMAND XtcZoomRegressions zoom_fit_thresholds)
add_test(NAME xtc_normal_fit_width_status_bar
  COMMAND XtcZoomRegressions normal_fit_width_status_bar)
add_test(NAME xtc_normal_return_end_bottom
  COMMAND XtcZoomRegressions normal_return_end_bottom)
add_test(NAME xtc_normal_mixed_backward
  COMMAND XtcZoomRegressions normal_mixed_backward)
add_test(NAME xtc_unsupported_oversized_navigation
  COMMAND XtcZoomRegressionsUnsupported unsupported_oversized_navigation)
add_test(NAME xtc_unsupported_oversized_remote
  COMMAND XtcZoomRegressionsUnsupported unsupported_oversized_remote)
add_test(NAME xtc_unsupported_fit_width_sampling
  COMMAND XtcZoomRegressionsUnsupported unsupported_fit_width_sampling)
add_test(NAME xtc_unsupported_small_overflow
  COMMAND XtcZoomRegressionsUnsupported unsupported_small_overflow)
add_test(NAME xtc_unsupported_half_paging
  COMMAND XtcZoomRegressionsUnsupported unsupported_half_paging)
add_test(NAME xtc_unsupported_half_status
  COMMAND XtcZoomRegressionsUnsupported unsupported_half_status)
add_test(NAME xtc_unsupported_fit_width_status_bar
  COMMAND XtcZoomRegressionsUnsupported unsupported_fit_width_status_bar)
add_test(NAME xtc_unsupported_pan_keeps_dwell
  COMMAND XtcZoomRegressionsUnsupported unsupported_pan_keeps_dwell)
add_test(NAME xtc_unsupported_pan_progress
  COMMAND XtcZoomRegressionsUnsupported unsupported_pan_progress)
add_test(NAME xtc_unsupported_outgoing_bottom_entry
  COMMAND XtcZoomRegressionsUnsupported unsupported_outgoing_bottom_entry)
add_test(NAME xtc_unsupported_return_end_bottom
  COMMAND XtcZoomRegressionsUnsupported unsupported_return_end_bottom)
add_test(NAME xtc_unsupported_mixed_backward
  COMMAND XtcZoomRegressionsUnsupported unsupported_mixed_backward)
add_test(NAME xtc_zoom_rotation_end_transition_release_ownership
  COMMAND XtcZoomRegressions rotation_end_transition_release_ownership)
add_test(NAME xtc_zoom_reader_menu_entry_results
  COMMAND XtcZoomRegressions reader_menu_entry_results)
add_test(NAME xtc_zoom_reader_menu_chapter_dwell
  COMMAND XtcZoomRegressions reader_menu_chapter_dwell)
add_test(NAME xtc_zoom_long_confirm_preference_entry
  COMMAND XtcZoomRegressions long_confirm_preference_entry)
