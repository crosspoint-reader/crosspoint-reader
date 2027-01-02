add_executable(JpegToBmpTest
  JpegToBmpTest.cpp
  ${REPO_ROOT}/lib/JpegToBmpConverter/JpegToBmpConverter.cpp
  ${REPO_ROOT}/lib/GfxRenderer/BitmapHelpers.cpp
  ${REPO_ROOT}/lib/GfxRenderer/BmpStreamWriter.cpp
)

# Local stubs precede shared stubs for fake-clock millis()/vTaskDelay() and configurable HalDisplay.
target_include_directories(JpegToBmpTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/test/image_cache_replay/stubs
  ${REPO_ROOT}/test/png_to_bmp/stubs
  ${REPO_ROOT}/test/bmp_stream_writer/stubs
  ${REPO_ROOT}/test/image_cache_replay
  ${REPO_ROOT}/lib/JpegToBmpConverter
  ${REPO_ROOT}/lib/GfxRenderer
)

target_link_libraries(JpegToBmpTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
  image_decoders_host
)

gtest_discover_tests(JpegToBmpTest)
