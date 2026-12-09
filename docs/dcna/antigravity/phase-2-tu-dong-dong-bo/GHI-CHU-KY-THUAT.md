# Ghi chú kỹ thuật Phase 2

## 1. Hiện trạng đã khảo sát (commit gốc 82b59e2)

- **Sync on Sleep** (`src/sync/SyncOnSleep.cpp`):
  - `EpubReaderActivity::prepareForSleep` gọi `syncEngine::noteSleepBook(path, position)`;
  - `main.cpp` `syncBookOnSleep()` gọi `joinWifiForSleep(false)` → `prepareSleepSync()` (mượn framebuffer) → `syncOnSleep()`;
  - `syncOnSleep()` chỉ đẩy lên khi máy ≥ máy chủ ("never move the server backwards").
- **Smart sync** (`KOReaderSyncActivity.cpp:257–280`): `compareProgress(localPosition, localPct, remotePosition, remotePct)` trả `Synchronized` / `LocalAhead` / `RemoteAhead` / `Unknown`. `RemoteAhead` → `saveProgressAndReturn(spine, page)`.
- Activity sync thủ công nhả `Epub` trước khi gọi mạng, để bắt tay TLS có đủ heap ("Release the Epub before the network call so the TLS handshake has enough free heap"). Trên S3/S31 phần mạng chạy **không giữ** render lock. Trên C3 phải giữ `FrameBufferLoan`, nhưng M4P không phải C3.
- M4P có 16 MB PSRAM. Rủi ro hết heap thấp hơn X4 nhiều, nhưng heap **internal** (DMA, WiFi) vẫn có hạn: đo giá trị `internal free/largest` trong log.

## 2. Vị trí so sánh

- Vị trí trên máy: `getCurrentPosition()` trong `EpubReaderActivity`, chuyển sang `SavedProgressPosition` bằng `ProgressMapper::toSavedProgress(epub, pos)`.
- Vị trí trên máy chủ: `Pull.remote` (XPointer + %), chuyển sang `CrossPointPosition` bằng cách giống `KOReaderSyncActivity` (đọc đoạn trước dòng 257 để lấy đúng hàm map XPointer → spine/page).
- Không được tự viết lại phép so sánh: gọi đúng `compareProgress`.

## 3. Các trường hợp mở sách

| Trường hợp | Có tự đồng bộ? |
|---|---|
| Mở từ Thư viện / Home / Gần đây | Có |
| Máy thức dậy từ ngủ sâu và mở lại sách | Có (khởi động lại = mở mới) |
| Quay về từ footnote, menu, cài đặt chữ, từ điển, màn đèn Tuya | **Không** |
| Quay về từ màn sync thủ công (`returnToReader` → `goToReader`) | **Không** (vừa sync xong) |
| Mở cuốn khác | Có (cờ gắn theo đường dẫn sách) |

Gợi ý: biến tĩnh trong `AutoSyncOnOpen` lưu `lastAutoSyncedPath` + cờ "phiên đọc đang mở"; reset khi người dùng thoát hẳn ra Home/Thư viện. Thức dậy sau ngủ sâu thì RAM mới tinh, nên cờ tự reset.

## 4. Tắt WiFi và pin

- Xong việc phải gọi `esp_wifi_stop()` (theo `KOReaderSyncActivity`) để không hao pin khi đọc (điều cấm A5).
- Pin: `HalPowerManager`/`gpio` có hàm đọc % (grep `battery` trong `main.cpp` quanh `joinWifiForSleep`, có xử lý "failed reading ≠ low battery").

## 5. Kiểm thử không cần máy chủ thật

- Với gtest: chỉ logic thuần (`AutoSyncPolicy`).
- Trên máy: dùng chính Readest (tài khoản thật của chủ dự án), theo kịch bản trong `KIEM-TRA.md`.
- Muốn thử nhanh kịch bản lỗi mạng: tắt router hoặc đổi tên WiFi đã lưu.
