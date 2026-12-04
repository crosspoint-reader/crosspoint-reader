find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_package(Threads REQUIRED)
add_test(NAME xtc_zoom_build_gate COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_xtc_zoom_build_gate.py)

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
