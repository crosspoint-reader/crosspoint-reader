# Same declaration as test/plugin_event_budget: ArduinoJson 7.4.2 as pinned in platformio.ini, headers only.
FetchContent_Declare(arduinojson GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git GIT_TAG v7.4.2
                     SOURCE_SUBDIR no-build)
FetchContent_MakeAvailable(arduinojson)

add_executable(ChunkedReplyTest ChunkedReplyTest.cpp)
target_include_directories(ChunkedReplyTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/Memory
)
target_include_directories(ChunkedReplyTest SYSTEM PRIVATE ${arduinojson_SOURCE_DIR}/src)
target_link_libraries(ChunkedReplyTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(ChunkedReplyTest)
