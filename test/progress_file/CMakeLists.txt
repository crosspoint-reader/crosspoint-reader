add_executable(ProgressFileTest
  ProgressFileTest.cpp
  ${REPO_ROOT}/src/util/BookProgress.cpp
)
target_include_directories(ProgressFileTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/src
  ${REPO_ROOT}/src/activities/reader
  ${REPO_ROOT}/src/util
)
target_link_libraries(ProgressFileTest PRIVATE crosspoint_test_common)
add_test(NAME progress_file_recovery COMMAND ProgressFileTest)
