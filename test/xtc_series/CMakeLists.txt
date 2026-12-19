add_executable(XtcSeriesFormatTest
  XtcSeriesFormatTest.cpp
  ${REPO_ROOT}/lib/Xtc/Xtc/XtcSeriesFormat.cpp
  ${REPO_ROOT}/lib/FsHelpers/FsHelpers.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)

target_include_directories(XtcSeriesFormatTest PRIVATE
  ${REPO_ROOT}/test/fs_helpers/stubs
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/lib/Xtc/Xtc
)

target_link_libraries(XtcSeriesFormatTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(XtcSeriesFormatTest)

# XtcSeriesLoadTest counts live index tables through wrapped malloc/free;
# probe the linker flag instead of assuming the platform supports it.
# check_linker_flag needs CMake 3.18; on older versions the probe is
# unavailable, so the test is skipped rather than risking a link failure on
# a linker without --wrap support.
if(CMAKE_VERSION VERSION_GREATER_EQUAL "3.18")
  include(CheckLinkerFlag)
  check_linker_flag(CXX "-Wl,--wrap,malloc" XTCSERIES_WRAP_MALLOC)
  set(XTCSERIES_LOAD_TEST ${XTCSERIES_WRAP_MALLOC})
else()
  set(XTCSERIES_LOAD_TEST OFF)
endif()
if(XTCSERIES_LOAD_TEST)
  add_executable(XtcSeriesLoadTest
    XtcSeriesLoadTest.cpp
    ${REPO_ROOT}/lib/Xtc/Xtc/XtcSeriesFormat.cpp
    ${REPO_ROOT}/lib/Xtc/XtcSeries.cpp
    ${REPO_ROOT}/lib/FsHelpers/FsHelpers.cpp
    ${REPO_ROOT}/lib/Utf8/Utf8.cpp
  )

  target_include_directories(XtcSeriesLoadTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${REPO_ROOT}/test/fs_helpers/stubs
    ${REPO_ROOT}/lib/FsHelpers
    ${REPO_ROOT}/lib/Utf8
    ${REPO_ROOT}/lib/Xtc
    ${REPO_ROOT}/lib/Xtc/Xtc
  )

  target_link_libraries(XtcSeriesLoadTest PRIVATE
    crosspoint_test_common
    GTest::gtest_main
  )

  target_link_options(XtcSeriesLoadTest PRIVATE -Wl,--wrap,malloc -Wl,--wrap,free)

  gtest_discover_tests(XtcSeriesLoadTest)
else()
  message(STATUS "XtcSeriesLoadTest skipped: malloc/free wrapping (--wrap, GNU ld) is unavailable on this platform, so the header-only load allocation test does not run here; XtcSeriesFormatTest still runs")
endif()
