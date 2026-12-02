find_package(EXPAT REQUIRED)

add_executable(Fb2Test
  Fb2Test.cpp
  ${REPO_ROOT}/lib/Txt/Fb2.cpp
)

target_include_directories(Fb2Test PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/lib/Txt
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/lib/XmlParserUtils
  ${REPO_ROOT}/test
)

target_link_libraries(Fb2Test PRIVATE
  crosspoint_test_common
  EXPAT::EXPAT
  GTest::gtest_main
)

gtest_discover_tests(Fb2Test)
