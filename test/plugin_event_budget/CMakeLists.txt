# Same declaration as lib/BlePageTurner/test, so the first one wins either way:
# ArduinoJson 7.4.2 as pinned in platformio.ini, headers only.
FetchContent_Declare(arduinojson GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git GIT_TAG v7.4.2
                     SOURCE_SUBDIR no-build)
FetchContent_MakeAvailable(arduinojson)
add_library(plugin_event_budget_arduinojson INTERFACE)
target_include_directories(plugin_event_budget_arduinojson SYSTEM INTERFACE ${arduinojson_SOURCE_DIR}/src)

add_executable(PluginEventBudgetTest
  DrainTest.cpp
  ${REPO_ROOT}/src/util/PluginEventAsset.cpp
  ${REPO_ROOT}/src/util/PluginEvents.cpp
  ${REPO_ROOT}/src/util/PluginHttp.cpp
  ${REPO_ROOT}/lib/GfxRenderer/Bitmap.cpp
  ${REPO_ROOT}/lib/GfxRenderer/BitmapHelpers.cpp
)
target_include_directories(PluginEventBudgetTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/GfxRenderer
  ${REPO_ROOT}/lib/Memory
)
target_link_libraries(PluginEventBudgetTest PRIVATE crosspoint_test_common plugin_event_budget_arduinojson GTest::gtest_main)
gtest_discover_tests(PluginEventBudgetTest)
