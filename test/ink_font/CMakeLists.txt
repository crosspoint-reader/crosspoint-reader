# latin.inkfont is Libron (OFL 1.1), regular and bold, U+0020 to U+007E:
#   lib/EpdFont/scripts/inkfont.py latin.inkfont --regular Libron-Regular.ttf --bold Libron-Bold.ttf --intervals "(0x20-0x7E)"
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(noto ${REPO_ROOT}/freeink-sdk/libs/font/FreeInkNoto)
add_custom_command(OUTPUT han.inkfont shared.inkfont collection.inkfont
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/make_fixture.py ${noto}/tools ${CMAKE_CURRENT_BINARY_DIR}
    DEPENDS make_fixture.py latin.inkfont ${noto}/tools/han_file.py ${noto}/include/noto/HanData.h VERBATIM)
add_executable(InkFontTest InkFontTest.cpp han.inkfont shared.inkfont collection.inkfont
    ${REPO_ROOT}/lib/BuiltinFonts/src/InkFont.cpp
    ${REPO_ROOT}/lib/BuiltinFonts/src/InkFontFile.cpp)
target_compile_definitions(InkFontTest PRIVATE SIMULATOR BOARD_HAS_PSRAM INK_CARD_FIXTURES="${CMAKE_CURRENT_BINARY_DIR}/")
target_include_directories(InkFontTest BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/stubs ${REPO_ROOT}/lib/BuiltinFonts/src)
target_compile_definitions(InkFontTest PRIVATE INK_FONT_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/latin.inkfont")
target_link_libraries(InkFontTest PRIVATE crosspoint_builtin_fonts crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(InkFontTest)
