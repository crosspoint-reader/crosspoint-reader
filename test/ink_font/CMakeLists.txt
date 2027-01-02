set(fixtures regular.inkpack pair.inkpack)
add_custom_command(OUTPUT ${fixtures}
    COMMAND ${Python3_EXECUTABLE} -B ${FONT_BUILDER} fixtures ${CMAKE_CURRENT_BINARY_DIR}
    DEPENDS ${FONT_BUILDER} ${FREEINK_TYPE}/fixture.py ${FREEINK_TYPE}/field_fit.py
            ${FREEINK_TYPE}/neural_pack.py VERBATIM)
add_custom_target(InkFontFixtures DEPENDS ${fixtures})

function(add_ink_font_test name)
  add_executable(${name} InkFontTest.cpp
      ${REPO_ROOT}/lib/BuiltinFonts/src/InkFont.cpp)
  add_dependencies(${name} InkFontFixtures)
  target_compile_definitions(${name} PRIVATE SIMULATOR INK_CARD_FIXTURES="${CMAKE_CURRENT_BINARY_DIR}/")
  target_include_directories(${name} BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/stubs ${REPO_ROOT}/lib/BuiltinFonts/src)
  target_link_libraries(${name} PRIVATE crosspoint_builtin_fonts crosspoint_test_common GTest::gtest_main)
endfunction()

add_ink_font_test(InkFontTest)
target_compile_definitions(InkFontTest PRIVATE BOARD_HAS_PSRAM)
gtest_discover_tests(InkFontTest)

add_ink_font_test(InkFontFlashTest)
target_sources(InkFontFlashTest PRIVATE ${REPO_ROOT}/lib/EpdFont/FlashBlobCache.cpp)
target_include_directories(InkFontFlashTest PRIVATE ${REPO_ROOT}/test/flash_blob_cache)
target_compile_definitions(InkFontFlashTest PRIVATE FLASH_BLOB_CACHE_EXTERNAL_BACKEND FAKE_FLASH_SIZE=0x100000u)
gtest_discover_tests(InkFontFlashTest TEST_PREFIX Flash.)
