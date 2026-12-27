# latin.inkfont is Libron (OFL 1.1), regular and bold, U+0020 to U+007E:
#   lib/EpdFont/scripts/inkfont.py latin.inkfont --regular Libron-Regular.ttf --bold Libron-Bold.ttf --intervals "(0x20-0x7E)"
add_executable(InkFontTest InkFontTest.cpp ${REPO_ROOT}/lib/BuiltinFonts/src/InkFont.cpp)
target_include_directories(InkFontTest BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/stubs)
target_compile_definitions(InkFontTest PRIVATE INK_FONT_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/latin.inkfont")
target_link_libraries(InkFontTest PRIVATE crosspoint_builtin_fonts crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(InkFontTest)
