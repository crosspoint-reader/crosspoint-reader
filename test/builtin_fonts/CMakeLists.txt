# The built-in fonts, also for tests that measure text with them.
function(add_builtin_fonts NAME PARTIAL)
  add_library(${NAME} STATIC
    ${REPO_ROOT}/lib/BuiltinFonts/src/BuiltinFonts.cpp
    ${REPO_ROOT}/lib/BuiltinFonts/src/ScriptLayout.cpp
    ${REPO_ROOT}/lib/EpdFont/ComplexShaper.cpp
    ${REPO_ROOT}/lib/EpdFont/EpdFont.cpp
    ${REPO_ROOT}/lib/EpdFont/EpdFontFamily.cpp
    ${REPO_ROOT}/lib/EpdFont/FlashBlobCache.cpp
    ${REPO_ROOT}/lib/Utf8/Utf8.cpp
    ${REPO_ROOT}/lib/uzlib/src/tinflate.c
    ${OT_SHAPER_SOURCES}
    stubs/UzlibChecksums.cpp
  )
  target_include_directories(${NAME} PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${REPO_ROOT}/test/complex_shaper/stubs
    ${REPO_ROOT}/lib/BuiltinFonts/include
    ${REPO_ROOT}/lib/EpdFont
    ${REPO_ROOT}/lib/Memory
    ${REPO_ROOT}/lib/Utf8
    ${REPO_ROOT}/lib/uzlib/src
    ${OT_SHAPER_INCLUDE_DIR}
    ${REPO_ROOT}/freeink-sdk/libs/font/FreeInkType/include
    ${REPO_ROOT}/freeink-sdk/libs/font/FreeInkNoto/include
  )
  target_compile_definitions(${NAME} PRIVATE SIMULATOR)
  target_compile_definitions(${NAME} PUBLIC FREEINK_NOTO_PARTIAL=${PARTIAL})
  target_link_libraries(${NAME} PRIVATE crosspoint_test_common)
endfunction()
add_builtin_fonts(crosspoint_builtin_fonts 1)  # as in env:default
target_compile_definitions(crosspoint_builtin_fonts PUBLIC FREEINK_NOTO_COMPACT=1)
add_builtin_fonts(crosspoint_builtin_fonts_serif 1)  # SDK option: Latin Serif
target_compile_definitions(crosspoint_builtin_fonts_serif PUBLIC FREEINK_NOTO_COMPACT=1 FREEINK_NOTO_LATIN_SERIF=1)
add_builtin_fonts(crosspoint_builtin_fonts_full 0)  # SDK option: every font

add_executable(BuiltinFontsTest BuiltinFontsTest.cpp)
target_link_libraries(BuiltinFontsTest PRIVATE crosspoint_builtin_fonts crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(BuiltinFontsTest)

add_executable(BuiltinFontsSerifTest BuiltinFontsTest.cpp)
target_link_libraries(BuiltinFontsSerifTest PRIVATE crosspoint_builtin_fonts_serif crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(BuiltinFontsSerifTest TEST_PREFIX Serif.)

add_executable(BuiltinFontsFullTest BuiltinFontsTest.cpp)
target_link_libraries(BuiltinFontsFullTest PRIVATE crosspoint_builtin_fonts_full crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(BuiltinFontsFullTest TEST_PREFIX Full.)
