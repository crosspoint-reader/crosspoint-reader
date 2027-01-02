add_library(crosspoint_builtin_fonts STATIC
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
target_include_directories(crosspoint_builtin_fonts PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${REPO_ROOT}/test/complex_shaper/stubs
    ${REPO_ROOT}/lib/BuiltinFonts/include
    ${REPO_ROOT}/lib/EpdFont
    ${REPO_ROOT}/lib/Memory
    ${REPO_ROOT}/lib/Utf8
    ${REPO_ROOT}/lib/uzlib/src
    ${OT_SHAPER_INCLUDE_DIR}
    ${REPO_ROOT}/test/ink_font/stubs
    ${REPO_ROOT}/freeink-sdk/libs/font/FreeInkNoto/include
  )
target_compile_definitions(crosspoint_builtin_fonts PRIVATE SIMULATOR)
target_link_libraries(crosspoint_builtin_fonts PUBLIC FreeInkNeural PRIVATE crosspoint_test_common)

add_executable(BuiltinFontsTest BuiltinFontsTest.cpp)
target_link_libraries(BuiltinFontsTest PRIVATE crosspoint_builtin_fonts crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(BuiltinFontsTest)
