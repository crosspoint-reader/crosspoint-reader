add_executable(ReaderSessionTest
  ReaderSessionTest.cpp
  ${REPO_ROOT}/src/activities/reader/ReaderSession.cpp
)

target_include_directories(ReaderSessionTest PRIVATE
  ${REPO_ROOT}/src
  ${REPO_ROOT}/src/activities/reader
)

target_link_libraries(ReaderSessionTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(ReaderSessionTest)

add_executable(ReaderSessionIdentityTest
  ReaderSessionIdentityTest.cpp
  ${REPO_ROOT}/src/activities/reader/ReaderSession.cpp
)
target_compile_definitions(ReaderSessionIdentityTest PRIVATE FREEINK_DEVICE_X3=1)

target_include_directories(ReaderSessionIdentityTest PRIVATE
  ${REPO_ROOT}/src
  ${REPO_ROOT}/src/activities/reader
)

target_link_libraries(ReaderSessionIdentityTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(ReaderSessionIdentityTest)

foreach(profile IN ITEMS X3 X4PRO)
  add_executable(ReaderSessionProfile${profile}Test ReaderSessionProfileTest.cpp)
  target_include_directories(ReaderSessionProfile${profile}Test PRIVATE
    ${REPO_ROOT}/src ${REPO_ROOT}/src/activities/reader)
  target_compile_definitions(ReaderSessionProfile${profile}Test PRIVATE FREEINK_DEVICE_${profile}=1)
  target_link_libraries(ReaderSessionProfile${profile}Test PRIVATE crosspoint_test_common GTest::gtest_main)
  gtest_discover_tests(ReaderSessionProfile${profile}Test TEST_PREFIX "${profile}.")
endforeach()
