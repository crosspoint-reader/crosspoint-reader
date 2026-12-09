# Bối cảnh dự án

## Mục tiêu

Thay firmware CrossPink (fork đóng, không có mã nguồn) trên máy **Metalio E-Ink4-Plus** bằng **CrossPoint** mã nguồn mở, nhánh `feat-metalio-eink4plus`, bản 2.1.0. Firmware có thêm các tính năng riêng:

| Mã | Tính năng | Phase |
|---|---|---|
| F6 | Trang web nạp firmware (sao lưu / cài đầy đủ / cập nhật / khôi phục) | 0 (đã code) |
| F5 | Readest qua plugin chính thức: tải sách, tiến độ, highlight. **Không viết code** | 0 |
| F2 | Lề trái/phải tách riêng với lề trên/dưới; giãn dòng theo % | 1 |
| F1 | Thước dòng: hàng chấm xám dưới chân chữ mỗi dòng | 1 |
| F4 | Tự đồng bộ tiến độ khi mở sách / thức dậy; Sync on Sleep mặc định bật | 2 |
| F3 | Màn hình bật/tắt tối đa 8 đèn Tuya qua Tuya Cloud API | 3 |
| F7 | Kéo lên/xuống ở viền trái/phải màn hình để chỉnh độ sáng / độ ấm đèn nền | 4 |
| F8 | Cập nhật OTA trên máy, lấy bản mới từ fork (trang nạp `ota.json`) | 4 |

Thiết kế đầy đủ: `docs/superpowers/specs/2026-12-09-crosspoint-m4p-custom-design.md`.

## Đã có trên nhánh `m4p-custom` (Giai đoạn 0)

| Thứ | Ở đâu |
|---|---|
| Env build `metalio_eink4_plus_custom`, cờ `CUSTOM_DCNA_FEATURES=1` | `platformio.ini` |
| Số phiên bản `2.1.0-dcna.<DCNA_VERSION>` | `scripts/dcna/dcna_version.py` |
| Đóng gói bộ nạp + `manifest.json` (offset, SHA-256, giới hạn 0x640000) | `scripts/dcna/make_flash_bundle.py` |
| Danh mục phiên bản trên gh-pages, đọc CHANGELOG | `scripts/dcna/update_site_index.py` |
| Workflow phát hành (kích hoạt khi sửa CHANGELOG trên `m4p-custom`) | `.github/workflows/dcna-release.yml` |
| Trang nạp web (esptool-js 0.7.1 đóng gói sẵn) | `flasher/` |
| Test host | `test/dcna/*.py` (pytest), `flasher/core.test.mjs` (node) |
| Hướng dẫn người dùng | `docs/dcna/HUONG_DAN.md` |

## Thông số phần cứng và flash

- ESP32-S31, chip id 32, flash 16 MB. Offset: bootloader `0x2000`, partitions `0x8000`, otadata `0xe000`, app0 `0x10000`.
- Mỗi slot app tối đa `0x640000` byte (6 553 600). Nếu firmware vượt, workflow sẽ dừng.
- **Dung lượng còn trống rất ít:** bản 0.1.0 (CrossPoint M4P gốc) đã dùng **6 334 632 / 6 553 600 byte = 96,7%**, chỉ còn khoảng **214 KB**. Mỗi phase phải ghi kích thước trước/sau vào báo cáo. Nếu một phase làm vượt hoặc còn dưới 32 KB trống, **dừng lại báo chủ dự án** kèm hai phương án: (a) tắt tính năng không dùng trong env custom (ví dụ BLE page turner), (b) đổi `partitions.csv` cho env custom để nới slot app (flash 16 MB, `spiffs` đang chiếm 3,4 MB). Phương án (b) bắt buộc **Cài đầy đủ**.
- RAM tĩnh bản 0.1.0: 122 608 / 327 680 byte (37,4%).
- Bootloader phải build cùng ESP-IDF với app (`freeink-sdk/docs/metalio-eink4-plus-support.md`).
- Phím: BOOT (GPIO61) là phím Xác nhận. Ngoài ra có phím tắt cạnh máy (shortcut, xem `src/HomeButtonSettings.h`) và màn hình cảm ứng.

## Bản đồ mã nguồn cho các phase

| Chủ đề | File (commit gốc `82b59e2`) |
|---|---|
| Lề | `src/activities/reader/EpubReaderActivity.cpp` (614, 686, 734, 1775–1790, 2529); `src/activities/settings/TextSettingsActivity.cpp` (460–496); `TextSettingsPreview.cpp` (85–103) |
| Giãn dòng | `src/ReaderLineSpacing.h`; `src/CrossPointSettings.cpp` (240–243, 353, 374–376); `src/SettingsList.cpp` (80–97) |
| Cache layout | `lib/Epub/Epub/ReaderRenderSpec.h`. Đổi kích thước vùng đọc hoặc `lineCompression` sẽ tự dựng lại cache |
| Vẽ dòng chữ | `lib/Epub/Epub/Page.h` (`PageLine`); `lib/Epub/Epub/blocks/TextBlock.{h,cpp}` (`render()` dòng 234; `wordXpos(i)`, `wordCount()`) |
| Renderer | `GfxRenderer.h`: `Color::LightGray/DarkGray`, `fillRectDither`, `drawPixel`, `RenderMode {BW, GRAYSCALE_LSB, GRAYSCALE_MSB}` |
| Đồng bộ | `src/sync/SyncEngine.h` (`pull`, `push`, `localProgress`); `src/sync/SyncOnSleep.cpp`; `src/activities/reader/KOReaderSyncActivity.cpp` (smart sync 257–280); `ProgressComparison.h`; `EpubReaderActivity::prepareForSleep` (~3559); `main.cpp` `joinWifiForSleep` (428) |
| Cài đặt sync | `lib/KOReaderSync/KOReaderCredentialStore.h` (`syncOnSleep`, dòng 49/108/109) |
| OTA trên máy | `src/network/OtaUpdater.{h,cpp}` (`latestReleaseUrl` dòng 22, `installUpdate` ghi bằng `esp_ota_*`, kiểm tra board tag); `src/activities/settings/OtaUpdateActivity.cpp`; `src/network/FirmwareFlasher.cpp` |
| Đèn nền | `lib/hal/HalFrontlight.h` (`Frontlight.setBrightness/setWarmth/setOn`, `hasColorTemperature`); `src/activities/util/FrontlightPanelActivity.cpp`; cài đặt `frontlightBrightness/Warmth/On` (`SettingsList.cpp:238–245`) |
| Cảm ứng | `src/MappedInputManager.h` (`isScreenTouchHeld`, `wasScreenTouchDown`, `wasSwipe`, `wasBackGesture`, `wasReaderMenuSwipeUp`); `src/activities/reader/ReaderUtils.h` (`detectTouchPageTurn`, `isInMenuTapZone`) |
| Nút tắt | `src/util/HomeButtonInput.h` (`enum class HomeButtonAction`); `src/HomeButtonSettings.h` |
| File bảo vệ khỏi web | `src/network/ProtectedPaths.h` (`SENSITIVE_FILES`); test `test/protected_paths/` |
| Plugin / HTTPS | `src/util/PluginHttp.h`, `freeink::SecureHttpClient`, `src/activities/plugins/PluginCatalogActivity.cpp` (giữ một phiên TLS) |
| Chuỗi dịch | `lib/I18n/translations/{english,vietnamese}.yaml`, sinh code bằng `scripts/gen_i18n.py` |
| Test host gtest | `test/CMakeLists.txt`, ví dụ `test/progress_comparison/`, `test/protected_paths/` |

## Quyết định đã chốt (không tự ý đổi)

1. Thước dòng: 3 cài đặt (Tắt/Chấm/Gạch đứt; vị trí 0–12 px; Nhạt/Vừa), mặc định **Tắt**.
2. Lề trái/phải và lề trên/dưới: mỗi loại 0–80 px, bước 2. Giãn dòng 100–200%, bước 5. **Không** làm giãn từ (giãn chữ đã có sẵn).
3. Tuya: tối đa 8 đèn, chỉ bật/tắt, WiFi tự tắt sau 3 phút không thao tác. File `/.crosspoint/tuya.json` được bảo vệ khỏi trang web của máy.
4. Tự đồng bộ: mặc định **Bật** cả khi ngủ lẫn khi mở sách; pin < 15% thì bỏ qua; tối đa 10 giây; lỗi thì im lặng; **không bao giờ tự lùi**.
5. Fork riêng, env build riêng, mọi tính năng có cờ để tắt.
6. OTA trên máy bị **tắt** từ Phase 1 đến Phase 3 (để không tải nhầm bản gốc). Phase 4 **bật lại OTA nhưng chỉ lấy bản DCNA** từ `https://tuongsupra.github.io/crosspoint-reader/firmware/ota.json`, kiểm tra SHA-256, và từ chối OTA khi bản mới cần bootloader/bảng phân vùng khác (phải Cài đầy đủ qua trang web).

## Lỗi nhỏ còn nợ từ review Giai đoạn 0 (xử lý ở Phase 5)

1. Chế độ Cập nhật ghi otadata trước firmware → đổi thứ tự thành firmware trước, otadata sau.
2. Khôi phục chỉ kiểm tra kích thước 16 MB → kiểm tra thêm byte `0x2000 == 0xE9` và chip id ở `0x200C–0x200D == 32`.
3. `selectRelease` trong `flasher/app.js` chưa xử lý lỗi; nút chọn phiên bản chưa bị khóa khi đang nạp.
4. Workflow tìm `boot_app0.bin` bằng `find | head` → gắn với đúng gói framework của env.
5. Workflow thiếu `permissions: contents: read` ở cấp workflow.
6. Danh sách phiên bản dựng bằng `innerHTML` → dùng DOM API.
7. Báo sao lưu xong ngay lúc `a.click()`; chưa `URL.revokeObjectURL`.
8. Chưa kiểm tra version trong CHANGELOG có mới hơn các bản đã phát hành hay không.
