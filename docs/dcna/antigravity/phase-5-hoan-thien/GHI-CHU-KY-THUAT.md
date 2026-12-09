# Ghi chú kỹ thuật Phase 5

## 1. Danh sách móc DCNA trong file gốc (để giải quyết xung đột)

Agent cập nhật bảng này sau mỗi phase. Bảng dưới là dự kiến theo kế hoạch các phase:

| File gốc | Móc | Phase |
|---|---|---|
| `platformio.ini` | env `metalio_eink4_plus_custom` (khối riêng) | 0 |
| `README.md` | 1 dòng trỏ tới `docs/dcna/HUONG_DAN.md` | 0 |
| `src/network/OtaUpdater.cpp`, `OtaUpdateActivity.cpp` | tắt OTA dưới cờ | 1 |
| `src/CrossPointSettings.{h,cpp}` | trường + khóa JSON `dcna*`, `marginH/V()`, `getReaderLineCompression` | 1, 2 |
| `src/SettingsList.cpp` | mục cài đặt DCNA | 1, 2 |
| `EpubReaderActivity.cpp`, `TextSettingsActivity.cpp`, `TextSettingsPreview.cpp` | `marginH/V()`, `lineguide::setConfig`, móc auto sync | 1, 2 |
| `lib/Epub/Epub/blocks/TextBlock.cpp` | gọi thước dòng cuối `render()` | 1 |
| `lib/KOReaderSync/KOReaderCredentialStore.h` | mặc định `syncOnSleep` | 2 |
| `src/util/HomeButtonInput.h`, `src/HomeButtonSettings.h`, `HomeActivity.cpp` | thao tác/mục "Đèn" | 3 |
| `src/network/ProtectedPaths.h` | thêm `tuya.json` | 3 |
| `src/network/OtaUpdater.cpp`, `OtaUpdateActivity.cpp` | OTA từ fork qua `ota.json` (thay chỗ tắt OTA của Phase 1) | 4 |
| `src/activities/reader/ReaderUtils.h`, `EpubReaderActivity.cpp` | kéo viền chỉnh đèn, nhường cử chỉ cho lật trang | 4 |
| `lib/I18n/translations/{english,vietnamese}.yaml` | khóa `STR_DCNA_*` | 1–3 |

Nguyên tắc khi xung đột:
1. Lấy phiên bản upstream.
2. Áp lại móc DCNA.
3. Chạy test của phase tương ứng.

Không gộp sửa đổi khác vào commit merge.

## 2. Chuỗi dịch

Upstream thường thêm khóa mới vào `english.yaml`/`vietnamese.yaml`. Xung đột ở đây gần như luôn là "cả hai đều thêm". Giữ cả hai, sắp xếp theo quy ước của file, rồi chạy `scripts/gen_i18n.py`. Build sẽ tự chạy script này.

## 3. Phiên bản

- `[crosspoint] version` trong `platformio.ini` sẽ đổi theo upstream (ví dụ 2.2.0). Firmware thành `2.2.0-dcna.1.0.0`. Tag và trang nạp dùng `1.0.0` (theo CHANGELOG).
- Trang nạp chặn **Cập nhật** khi bootloader khác. Nếu upstream đổi IDF/bootloader, người dùng sẽ được hướng sang **Cài đầy đủ** (mất cài đặt trên máy, không mất sách). Ghi rõ trong ghi chú phát hành và nhắc **Sao lưu toàn bộ** trước.

## 4. Lỗi nhỏ số 1 (thứ tự ghi khi cập nhật)

Ghi `firmware.bin` (0x10000) trước, `boot_app0.bin` (0xe000) sau. Nếu mất kết nối giữa chừng thì otadata cũ vẫn trỏ phân vùng đang chạy, và máy vẫn khởi động được bản cũ. Sửa ở `scripts/dcna/make_flash_bundle.py` (`UPDATE` list). Test ở cả pytest lẫn node.
