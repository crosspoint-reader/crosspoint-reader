find_package(Python3 REQUIRED COMPONENTS Interpreter)

# Copy unchanged source into the build tree so quoted includes use the stubs.
# configure_file tracks the original and refreshes the copy when it changes.
configure_file(${REPO_ROOT}/src/MappedInputManager.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/MappedInputManager.cpp COPYONLY)

# Build one real-seam target per device configuration. Both use the same
# production translation unit and test doubles; only the device flags differ.
function(add_input_seams_test target source)
  add_executable(${target}
    ${source}
    ${CMAKE_CURRENT_BINARY_DIR}/MappedInputManager.cpp
  )

  target_include_directories(${target} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${REPO_ROOT}/src
    ${REPO_ROOT}/src/activities/reader
  )

  target_link_libraries(${target} PRIVATE
    crosspoint_test_common
    GTest::gtest_main
  )

  gtest_discover_tests(${target} TEST_PREFIX "${ARGV2}")
endfunction()

add_input_seams_test(MappedInputSeamsTest MappedInputSeamsTest.cpp)
target_compile_definitions(MappedInputSeamsTest PRIVATE
  FREEINK_DEVICE_X3=1
  FREEINK_DEVICE_X4=1
)

# Unsupported X4 Pro configuration: no X3/X4 flag. This must keep the develop
# input contract while the zoom machinery stays out of the build.
add_input_seams_test(MappedInputBaselineSeamsTest MappedInputBaselineSeamsTest.cpp)
target_compile_definitions(MappedInputBaselineSeamsTest PRIVATE
  FREEINK_DEVICE_X4PRO=1
  FREEINK_CAP_TOUCH=1
)

# The same legacy callers must behave identically when zoom is available.
add_input_seams_test(MappedInputLegacySeamsTest MappedInputBaselineSeamsTest.cpp "X3X4Legacy.")
target_compile_definitions(MappedInputLegacySeamsTest PRIVATE
  FREEINK_DEVICE_X3=1
  FREEINK_DEVICE_X4=1
  FREEINK_CAP_TOUCH=1
)
