cmake_minimum_required(VERSION 3.16)
project(crosspoint_reader_tests C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

include(FetchContent)

FetchContent_Declare(
  googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG v1.17.0
)

set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

set(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")

find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(FREEINK_TYPE ${REPO_ROOT}/freeink-type/src/freeinktype/crosspoint)
set(FONT_EXPORT ${CMAKE_CURRENT_BINARY_DIR}/freeink-type)
set(FONT_BUILDER ${REPO_ROOT}/lib/EpdFont/scripts/freeink_type.py)
file(GLOB_RECURSE FONT_INPUTS CONFIGURE_DEPENDS
    ${FREEINK_TYPE}/common/* ${FREEINK_TYPE}/profiles/small/* ${FREEINK_TYPE}/profiles/regional/*)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${FONT_BUILDER} ${FONT_INPUTS} ${FREEINK_TYPE}/exports.txt ${FREEINK_TYPE}/edges.ecn
    ${FREEINK_TYPE}/library.py ${FREEINK_TYPE}/embed.py ${FREEINK_TYPE}/compile_edge_model.py)
execute_process(COMMAND ${Python3_EXECUTABLE} -B ${FONT_BUILDER} build ${FONT_EXPORT}
    RESULT_VARIABLE export_result)
if(NOT export_result EQUAL 0)
  message(FATAL_ERROR "Could not export FreeInkType from the pinned submodule")
endif()
add_subdirectory(${FONT_EXPORT}/FreeInkNeural ${FONT_EXPORT}/build)

# lib/OtShaper, the Indic shaping engine, for tests that shape.
file(GLOB OT_SHAPER_SOURCES ${REPO_ROOT}/lib/OtShaper/*.cpp)
set(OT_SHAPER_INCLUDE_DIR ${REPO_ROOT}/lib/OtShaper)

add_library(crosspoint_test_common INTERFACE)
target_include_directories(crosspoint_test_common INTERFACE
  ${REPO_ROOT}
  ${REPO_ROOT}/lib
  ${REPO_ROOT}/lib/Fnv1a
  ${FONT_EXPORT}/FreeInkNeural/include
)
target_compile_options(crosspoint_test_common INTERFACE
  -Wall
  -Wextra
  -pedantic
)

enable_testing()
include(GoogleTest)

add_subdirectory(streaming_json_parser)
add_subdirectory(release_json_parser)
add_subdirectory(differential_rounding)
add_subdirectory(scaled_glyph)
add_subdirectory(builtin_fonts)
add_subdirectory(hyphenation_eval)
add_subdirectory(utf8_compose)
add_subdirectory(indic_text)
add_subdirectory(ot_shaper)
add_subdirectory(complex_shaper)
add_subdirectory(flash_blob_cache)
add_subdirectory(text_block_display)
add_subdirectory(opds_filename)
add_subdirectory(url_utils)
add_subdirectory(tap_zones)
add_subdirectory(opds_feed_error)
add_subdirectory(html_to_plain_text)
add_subdirectory(fnv1a)
add_subdirectory(library_text)
add_subdirectory(library_format)
add_subdirectory(library_index_file)
add_subdirectory(library_builder)
add_subdirectory(minibidi_arabic)
add_subdirectory(combining_marks)
add_subdirectory(credential_integrity)
add_subdirectory(xml_parser_utils)
add_subdirectory(token_boundary)
add_subdirectory(koreader_xpath_resolver)
add_subdirectory(progress_comparison)
add_subdirectory(font_cache_manager)
add_subdirectory(css_parser)
add_subdirectory(chapter_html_slim_parser)
add_subdirectory(korean_line_breaking)
add_subdirectory(em_dash_line_breaking)
add_subdirectory(ligature_guard)
add_subdirectory(page_link)
add_subdirectory(content_opf_parser)
add_subdirectory(chapter_position)
add_subdirectory(book_metadata_cache)
add_subdirectory(home_button)
add_subdirectory(button_press_navigation)

add_subdirectory(inflate_stream)
add_subdirectory(inflate_reader)
add_subdirectory(zip_file)
add_subdirectory(xtc_parser)
add_subdirectory(fs_helpers)
add_subdirectory(http_header)
add_subdirectory(txt_to_html)

add_subdirectory(absolute_grayscale)

add_subdirectory(gif_support)
add_subdirectory(image_cache_replay)

add_subdirectory(bmp_to_bmp)
add_subdirectory(png_to_bmp)
add_subdirectory(cover_image)

add_subdirectory(sd_card_font)
add_subdirectory(ink_font)
add_subdirectory(packed_plane)
add_subdirectory(sd_font_registry)
add_subdirectory(clipping_preview)
add_subdirectory(glyph_bitmap)
add_subdirectory(bmp_stream_writer)

add_subdirectory(clipping_store)
add_subdirectory(reader_session)
add_subdirectory(plugin_catalog_paging)
add_subdirectory(plugin_event_budget)
add_subdirectory(chunked_reply)
add_subdirectory(font_manifest_reader)
add_subdirectory(plugin_manifest_classification)
add_subdirectory(plugin_picker_layout)
add_subdirectory(protected_paths)
add_subdirectory(ota_version)
add_subdirectory(edge_light_slide)

add_test(NAME FreeInkTypeExport COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_freeink_type.py)
add_test(NAME VectorFontIdentity COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_vector_font_identity.py)
add_test(NAME ImageOps COMMAND ${CMAKE_COMMAND} -E env "CXX=${CMAKE_CXX_COMPILER}"
  "CXX_COMPILER_ARG1=${CMAKE_CXX_COMPILER_ARG1}"
  ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/image_ops/run_image_ops.py)
add_test(NAME translation_spacing COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_translation_spacing.py)
add_test(NAME TrustedTimeTimezone COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_trusted_time.py)
add_test(NAME RemoteButtonInputIntegration COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_remote_button_input.py)
add_test(NAME SideButtonOrientation COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_side_button_orientation.py)
add_test(NAME i18n_packing COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_i18n_packing.py)
add_test(NAME confirmation_translations COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_confirmation_translations.py)
add_test(NAME BleLearning COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_ble_learning.py)
add_subdirectory(ble_link_note_title)
add_subdirectory(ble_chapter_build_gate)
add_subdirectory(ble_remote_turn_gate)
add_subdirectory(queued_turns)

add_subdirectory(${REPO_ROOT}/lib/BlePageTurner/test BlePageTurnerTests)

add_test(NAME selection_buttons COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_selection_buttons.py)
add_test(NAME button_remap_release COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_button_remap_release.py)
add_test(NAME xtc_saved_page COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_xtc_saved_page.py)
add_test(NAME epub_saved_page COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_epub_saved_page.py)
add_test(NAME list_viewport COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_list_viewport.py)
add_test(NAME wifi_scan_retry COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_wifi_scan_retry.py)
add_test(NAME clipping_highlight_planes COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_clipping_highlight_planes.py)
add_test(NAME page_prerender_invalidation COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_page_prerender_invalidation.py)
add_test(NAME clipping_selection_text COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_clipping_selection_text.py)

add_test(NAME recursive_dictionary COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_recursive_dictionary.py)
add_test(NAME find_anchor_during_build COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_find_anchor_during_build.py)
