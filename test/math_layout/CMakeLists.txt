add_executable(MathLayoutTest
  MathLayoutTest.cpp
  ${REPO_ROOT}/lib/Epub/Epub/math/MathDraw.cpp
  ${REPO_ROOT}/lib/Epub/Epub/math/MathLayout.cpp
  ${REPO_ROOT}/lib/Epub/Epub/math/MathTree.cpp
  ${REPO_ROOT}/lib/Epub/Epub/math/MathWord.cpp
)

target_include_directories(MathLayoutTest PRIVATE
  ${REPO_ROOT}/lib/Epub/Epub/math
  ${REPO_ROOT}/lib/Memory
)

target_link_libraries(MathLayoutTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(MathLayoutTest)
