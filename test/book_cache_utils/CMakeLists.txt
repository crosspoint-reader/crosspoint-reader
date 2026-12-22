# Same declaration as lib/BlePageTurner/test, so the first one wins either way.
FetchContent_Declare(arduinojson GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git GIT_TAG v7.4.2
                     SOURCE_SUBDIR no-build)
FetchContent_MakeAvailable(arduinojson)

add_executable(BookCacheUtilsTest
  BookCacheUtilsTest.cpp
  ${REPO_ROOT}/src/util/BookCacheUtils.cpp
  ${REPO_ROOT}/src/util/BookmarkUtil.cpp
  ${REPO_ROOT}/src/ClippingStore.cpp
  ${REPO_ROOT}/src/RecentBooksStore.cpp
  ${REPO_ROOT}/lib/FsHelpers/FsHelpers.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)
target_include_directories(BookCacheUtilsTest PRIVATE
  stubs
  ../clipping_store/stubs
  ../library_builder/stubs
  ../sync_extensions/stubs
  ../fs_helpers/stubs
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/lib/Serialization
  ${REPO_ROOT}/lib/Utf8
)
target_include_directories(BookCacheUtilsTest SYSTEM PRIVATE ${arduinojson_SOURCE_DIR}/src)
target_link_libraries(BookCacheUtilsTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(BookCacheUtilsTest)
