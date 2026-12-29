#pragma once

#include <GfxRenderer.h>

#if CROSSPOINT_HIRES_UI_ICONS

// Hi-res artwork for the UI icons, for GfxRenderer::setHiResIcons: each icon
// drawn from the same Lucide SVG at three times its 1x size, which is twice
// its drawn size on a board with a 1.5x UI scale. An icon with no row here is
// drawn by enlarging its 1x bitmap.
//
// Regenerate the *2x.h headers with the command in each .manifest, using
// three times its --sizes (24,32 becomes 72,96). The *_96.h headers come from
// scripts/convert_icon.py with a 96 px PNG of the SVG on a white background.
// Cover and Bookmark use the filled SVGs kept in this folder (book-open-filled,
// bookmark-filled), for the 96 px variants.
// The keyboard icons are the one exception: their artwork is generated at
// the size this board's keyboard requests (42/36 px, 1.5x the SDK icons'
// 28/24 px size), so the panel draw is 1:1 instead of resampling. A
// different key geometry scales the artwork smoothly, as before.

#include "blocks.h"
#include "blocks_96.h"
#include "book.h"
#include "book_96.h"
#include "bookmark.h"
#include "bookmark_96.h"
#include "cover.h"
#include "cover_96.h"
#include "folder.h"
#include "folder_96.h"
#include "headerIcons.h"
#include "headerIcons2x.h"
#include "hotspot.h"
#include "hotspot_96.h"
#include "keyboardIcons.h"
#include "keyboardIcons2x.h"
#include "library.h"
#include "library_96.h"
#include "listIcons.h"
#include "listIcons2x.h"
#include "navIcons.h"
#include "navIcons2x.h"
#include "opdsIcons.h"
#include "opdsIcons2x.h"
#include "readerToolbarIcons.h"
#include "readerToolbarIcons2x.h"
#include "recent.h"
#include "recent_96.h"
#include "settings2.h"
#include "settings2_96.h"
#include "transfer.h"
#include "transfer_96.h"
#include "wifi.h"
#include "wifi_96.h"

// The SDK's lucideGlobeIcon24 raster, verbatim: its inline array predates a
// lucide globe.svg refresh, so the regenerated 24 px copy differs from it,
// and the content match in GfxRenderer::hiResIcon needs the SDK's exact
// bytes as the source.
static const uint8_t kSdkGlobe24Bits[] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0x81, 0xFF, 0xFE, 0x00, 0x7F, 0xF8, 0x00, 0x1F, 0xF1, 0x99, 0x8F, 0xE3, 0x18, 0xC7,
    0xE7, 0x3C, 0xE7, 0xCF, 0x3C, 0xF3, 0xCE, 0x3C, 0x73, 0x9E, 0x7E, 0x79, 0x9E, 0x7E, 0x79, 0x80, 0x00, 0x01,
    0x80, 0x00, 0x01, 0x9E, 0x7E, 0x79, 0x9E, 0x7E, 0x79, 0xCE, 0x3C, 0x73, 0xCF, 0x3C, 0xF3, 0xE7, 0x3C, 0xE7,
    0xE3, 0x19, 0xC7, 0xF1, 0x99, 0x8F, 0xF8, 0x00, 0x1F, 0xFE, 0x00, 0x7F, 0xFF, 0x81, 0xFF, 0xFF, 0xFF, 0xFF,
};

static const GfxRenderer::HiResIcon kHiResIcons[] = {
    {BlocksIcon, Blocks_96Icon, 32, 96},
    {BookIcon, Book_96Icon, 32, 96},
    {BookmarkIcon, Bookmark_96Icon, 32, 96},
    {CoverIcon, Cover_96Icon, 32, 96},
    {FolderIcon, Folder_96Icon, 32, 96},
    {HotspotIcon, Hotspot_96Icon, 32, 96},
    {LibraryIcon, Library_96Icon, 32, 96},
    {RecentIcon, Recent_96Icon, 32, 96},
    {Settings2Icon, Settings2_96Icon, 32, 96},
    {TransferIcon, Transfer_96Icon, 32, 96},
    {WifiIcon, Wifi_96Icon, 32, 96},
    {icon_folder_24_bits, icon_folder_72_bits, 24, 72},
    {icon_folder_32_bits, icon_folder_96_bits, 32, 96},
    {icon_file_text_24_bits, icon_file_text_72_bits, 24, 72},
    {icon_file_text_32_bits, icon_file_text_96_bits, 32, 96},
    {icon_image_24_bits, icon_image_72_bits, 24, 72},
    {icon_image_32_bits, icon_image_96_bits, 32, 96},
    {icon_book_24_bits, icon_book_72_bits, 24, 72},
    {icon_book_32_bits, icon_book_96_bits, 32, 96},
    {icon_file_24_bits, icon_file_72_bits, 24, 72},
    {icon_file_32_bits, icon_file_96_bits, 32, 96},
    {icon_wifi_24_bits, icon_wifi_72_bits, 24, 72},
    {icon_wifi_32_bits, icon_wifi_96_bits, 32, 96},
    {icon_library_24_bits, icon_library_72_bits, 24, 72},
    {icon_library_32_bits, icon_library_96_bits, 32, 96},
    {icon_blocks_24_bits, icon_blocks_72_bits, 24, 72},
    {icon_blocks_32_bits, icon_blocks_96_bits, 32, 96},
    {icon_radio_tower_24_bits, icon_radio_tower_72_bits, 24, 72},
    {icon_radio_tower_32_bits, icon_radio_tower_96_bits, 32, 96},
    {icon_sun_24_bits, icon_sun_72_bits, 24, 72},
    {icon_sun_32_bits, icon_sun_96_bits, 32, 96},
    {icon_moon_24_bits, icon_moon_72_bits, 24, 72},
    {icon_moon_32_bits, icon_moon_96_bits, 32, 96},
    {icon_upload_24_bits, icon_upload_72_bits, 24, 72},
    {icon_upload_32_bits, icon_upload_96_bits, 32, 96},
    {icon_download_24_bits, icon_download_72_bits, 24, 72},
    {icon_download_32_bits, icon_download_96_bits, 32, 96},
    {icon_bookmark_24_bits, icon_bookmark_72_bits, 24, 72},
    {icon_bookmark_32_bits, icon_bookmark_96_bits, 32, 96},
    {icon_usb_24_bits, icon_usb_72_bits, 24, 72},
    {icon_usb_32_bits, icon_usb_96_bits, 32, 96},
    {icon_refresh_cw_24_bits, icon_refresh_cw_72_bits, 24, 72},
    {icon_refresh_cw_32_bits, icon_refresh_cw_96_bits, 32, 96},
    {icon_checkbox_off_24_bits, icon_checkbox_off_72_bits, 24, 72},
    {icon_checkbox_off_32_bits, icon_checkbox_off_96_bits, 32, 96},
    {icon_settings_24_bits, icon_settings_72_bits, 24, 72},
    {icon_settings_32_bits, icon_settings_96_bits, 32, 96},
    {icon_smartphone_24_bits, icon_smartphone_72_bits, 24, 72},
    {icon_smartphone_32_bits, icon_smartphone_96_bits, 32, 96},
    {icon_book_open_24_bits, icon_book_open_72_bits, 24, 72},
    {icon_book_open_32_bits, icon_book_open_96_bits, 32, 96},
    {icon_pointer_24_bits, icon_pointer_72_bits, 24, 72},
    {icon_pointer_32_bits, icon_pointer_96_bits, 32, 96},
    {icon_trash_2_24_bits, icon_trash_2_72_bits, 24, 72},
    {icon_trash_2_32_bits, icon_trash_2_96_bits, 32, 96},
    {icon_bluetooth_24_bits, icon_bluetooth_72_bits, 24, 72},
    {icon_bluetooth_32_bits, icon_bluetooth_96_bits, 32, 96},
    {icon_bluetooth_off_24_bits, icon_bluetooth_off_72_bits, 24, 72},
    {icon_bluetooth_off_32_bits, icon_bluetooth_off_96_bits, 32, 96},
    {icon_page_first_24_bits, icon_page_first_72_bits, 24, 72},
    {icon_page_first_32_bits, icon_page_first_96_bits, 32, 96},
    {icon_page_prev_24_bits, icon_page_prev_72_bits, 24, 72},
    {icon_page_prev_32_bits, icon_page_prev_96_bits, 32, 96},
    {icon_page_next_24_bits, icon_page_next_72_bits, 24, 72},
    {icon_page_next_32_bits, icon_page_next_96_bits, 32, 96},
    {icon_page_last_24_bits, icon_page_last_72_bits, 24, 72},
    {icon_page_last_32_bits, icon_page_last_96_bits, 32, 96},
    {icon_header_back_32_bits, icon_header_back_96_bits, 32, 96},
    {icon_chevron_up_24_bits, icon_chevron_up_72_bits, 24, 72},
    {icon_chevron_up_32_bits, icon_chevron_up_96_bits, 32, 96},
    {icon_chevron_down_24_bits, icon_chevron_down_72_bits, 24, 72},
    {icon_chevron_down_32_bits, icon_chevron_down_96_bits, 32, 96},
    {icon_chevron_right_24_bits, icon_chevron_right_72_bits, 24, 72},
    {icon_chevron_right_32_bits, icon_chevron_right_96_bits, 32, 96},
    {icon_check_24_bits, icon_check_72_bits, 24, 72},
    {icon_check_32_bits, icon_check_96_bits, 32, 96},
    {icon_rotate_ccw_32_bits, icon_rotate_ccw_96_bits, 32, 96},
    {icon_reader_contents_24_bits, icon_reader_contents_72_bits, 24, 72},
    {icon_reader_text_24_bits, icon_reader_text_72_bits, 24, 72},
    {icon_reader_more_24_bits, icon_reader_more_72_bits, 24, 72},
    {icon_reader_back_24_bits, icon_reader_back_72_bits, 24, 72},
    {icon_reader_next_24_bits, icon_reader_next_72_bits, 24, 72},
    {icon_keyboard_delete_28_bits, icon_keyboard_delete_42_bits, 28, 42},
    {icon_keyboard_shift_24_bits, icon_keyboard_shift_36_bits, 24, 36},
    {kSdkGlobe24Bits, icon_keyboard_globe_36_bits, 24, 36},
};

#endif  // CROSSPOINT_HIRES_UI_ICONS
