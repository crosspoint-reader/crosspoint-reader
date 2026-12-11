add_executable(ThumbCacheTest
  ThumbCacheTest.cpp
  ${REPO_ROOT}/lib/ThumbCache/ThumbCache.cpp
)

target_include_directories(ThumbCacheTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/lib/ThumbCache
)

target_link_libraries(ThumbCacheTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(ThumbCacheTest)
