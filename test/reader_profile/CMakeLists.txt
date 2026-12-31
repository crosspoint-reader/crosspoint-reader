FetchContent_Declare(arduinojson GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git GIT_TAG v7.4.2
                     SOURCE_SUBDIR no-build)
FetchContent_MakeAvailable(arduinojson)

add_library(reader_profile_test_support INTERFACE)
target_sources(reader_profile_test_support INTERFACE ${REPO_ROOT}/src/ReaderProfile.cpp ${REPO_ROOT}/src/ProfileMigration.cpp)
target_include_directories(reader_profile_test_support INTERFACE
  ${CMAKE_CURRENT_SOURCE_DIR}/../sync_extensions/stubs ${CMAKE_CURRENT_SOURCE_DIR}/../library_builder/stubs
  ${REPO_ROOT}/lib/Serialization ${REPO_ROOT}/src)
target_include_directories(reader_profile_test_support SYSTEM INTERFACE ${arduinojson_SOURCE_DIR}/src)

add_executable(ReaderProfileTest ReaderProfileTest.cpp)
target_link_libraries(ReaderProfileTest PRIVATE crosspoint_test_common reader_profile_test_support GTest::gtest_main)
gtest_discover_tests(ReaderProfileTest)

add_executable(SyncSettingsTest SyncSettingsTest.cpp ${REPO_ROOT}/lib/KOReaderSync/KOReaderCredentialStore.cpp)
target_include_directories(SyncSettingsTest PRIVATE stubs ../library_builder/stubs
  ${REPO_ROOT}/lib/HttpHeader ${REPO_ROOT}/lib/KOReaderSync ${REPO_ROOT}/lib/Serialization)
target_include_directories(SyncSettingsTest SYSTEM PRIVATE ${arduinojson_SOURCE_DIR}/src)
target_link_libraries(SyncSettingsTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(SyncSettingsTest)
