# src/network/TlsFrameBufferArena.cpp as built for boards without PSRAM, with
# ESP-IDF's multi_heap, FreeRTOS and wolfSSL replaced by stubs. The real
# buildscratch registry is used, so the loan path is the firmware's.
add_executable(TlsFrameBufferArenaTest
  TlsFrameBufferArenaTest.cpp
  ${REPO_ROOT}/src/network/TlsFrameBufferArena.cpp
  ${REPO_ROOT}/lib/Memory/BuildScratch.cpp
)
target_include_directories(TlsFrameBufferArenaTest BEFORE PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/src/network
)
target_link_libraries(TlsFrameBufferArenaTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(TlsFrameBufferArenaTest)
