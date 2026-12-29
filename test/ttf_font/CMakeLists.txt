set(FONT_ROOT "${REPO_ROOT}/freeink-sdk/libs/font/FreeInkFont")
file(GLOB FREETYPE_SOURCES "${FONT_ROOT}/src/freetype/*.c")
add_library(test_freetype STATIC
  ${FREETYPE_SOURCES}
  ${FONT_ROOT}/src/FontAlloc.c
  ${FONT_ROOT}/src/FtFont.cpp
  ${FONT_ROOT}/src/Gpos.cpp
  ${FONT_ROOT}/src/Gsub.cpp
)
target_include_directories(test_freetype PUBLIC ${FONT_ROOT}/include
  PRIVATE ${FONT_ROOT}/third_party/freetype/include)
target_compile_definitions(test_freetype PUBLIC FREEINK_FONT_ENABLE_AUTOHINT=1 FREEINK_FONT_ENABLE_CFF=1)

add_executable(TtfEpdFontTest
  TtfEpdFontTest.cpp
  ${REPO_ROOT}/lib/EpdFont/TtfEpdFont.cpp
  ${REPO_ROOT}/lib/EpdFont/EpdFont.cpp
  ${REPO_ROOT}/lib/EpdFont/EpdFontFamily.cpp
  ${REPO_ROOT}/lib/EpdFont/ComplexShaper.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
  ${OT_SHAPER_SOURCES}
)
target_include_directories(TtfEpdFontTest PRIVATE
  stubs
  ${FONT_ROOT}/include
  ${REPO_ROOT}/test/complex_shaper/stubs
  ${REPO_ROOT}/test/chapter_html_slim_parser/stubs
  ${REPO_ROOT}/lib/EpdFont
  ${REPO_ROOT}/lib/Utf8
  ${OT_SHAPER_INCLUDE_DIR}
)
target_compile_definitions(TtfEpdFontTest PRIVATE
  BOARD_HAS_PSRAM
  TTF_FIXTURE="${REPO_ROOT}/freeink-sdk/libs/book/FreeInkBook/test/fixtures/fonts/DejaVuSans.ttf"
)
target_link_libraries(TtfEpdFontTest PRIVATE test_freetype crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(TtfEpdFontTest)
