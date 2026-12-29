# latin.inkfont is Libron (OFL 1.1), regular and bold, U+0020 to U+007E:
#   lib/EpdFont/scripts/inkfont.py latin.inkfont --regular Libron-Regular.ttf --bold Libron-Bold.ttf --intervals "(0x20-0x7E)"
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(noto ${REPO_ROOT}/freeink-sdk/libs/font/FreeInkNoto)
set(fixtures han.inkfont shared.inkfont collection.inkfont paged.inkfont quotes.inkfont)
add_custom_command(OUTPUT ${fixtures}
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/make_fixture.py ${noto}/tools ${CMAKE_CURRENT_BINARY_DIR}
    DEPENDS make_fixture.py latin.inkfont ${noto}/tools/han_file.py ${noto}/include/noto/HanData.h VERBATIM)
add_custom_target(InkFontFixtures DEPENDS ${fixtures})

function(add_ink_font_test name)
  add_executable(${name} InkFontTest.cpp
      ${REPO_ROOT}/lib/BuiltinFonts/src/InkFont.cpp
      ${REPO_ROOT}/lib/BuiltinFonts/src/InkFontFile.cpp)
  add_dependencies(${name} InkFontFixtures)
  target_compile_definitions(${name} PRIVATE SIMULATOR INK_CARD_FIXTURES="${CMAKE_CURRENT_BINARY_DIR}/"
                             INK_FONT_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/latin.inkfont")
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
