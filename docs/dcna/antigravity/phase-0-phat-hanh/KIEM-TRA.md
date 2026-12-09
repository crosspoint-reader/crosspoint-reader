# Kiểm tra Phase 0

## A. Agent tự kiểm tra (dán đầu ra vào báo cáo)

| # | Lệnh / thao tác | Kỳ vọng |
|---|---|---|
| A1 | `DCNA_VERSION=0.1.0 pio run -e metalio_eink4_plus_custom` | `[SUCCESS]`, app < 6 553 600 byte |
| A2 | `grep -c "redefined" build.log` | `0` |
| A3 | `strings firmware.bin \| grep -c 2.1.0-dcna.0.1.0` | ≥ 1 |
| A4 | `strings firmware.bin \| grep -c 2.1.0-metalio_eink4_plus` | `0` |
| A5 | `pio run -e metalio_eink4_plus` | `[SUCCESS]` |
| A6 | `ctest --test-dir build/test` | 100% passed |
| A7 | `python3 -m pytest test/dcna -q` | 14 passed (hoặc hơn nếu thêm test) |
| A8 | `cd flasher && npm test` | pass 15, fail 0 |
| A9 | Bootloader byte 0 và chip id | `0xe9 32` |
| A10 | Workflow `dcna-release` trên GitHub | build + publish xanh |
| A11 | SHA-256 `firmware.bin` (Release) = `manifest.json` (Pages) | khớp |

## B. Bạn tự kiểm tra (trên máy tính và máy đọc sách)

### B1. Trang nạp (Chrome trên Windows)
- [ ] Mở `https://tuongsupra.github.io/crosspoint-reader/` → thấy bản **0.1.0 · mới nhất**.
- [ ] Mở bằng Firefox → thấy thông báo "Trình duyệt này không hỗ trợ nạp qua USB".

### B2. Sao lưu (BẮT BUỘC trước khi cài)
- [ ] Cắm máy, bấm **Sao lưu toàn bộ**, chọn cổng.
- [ ] Đợi 3–6 phút → "Đã sao lưu…". File `backup-m4p-….bin` tải về có dung lượng **đúng 16 384 KB** (16 777 216 byte; chuột phải → Properties).
- [ ] Chép file sao lưu ra 2 nơi (máy tính + Google Drive).
- [ ] Thử: rút cáp giữa chừng một lần sao lưu khác → trang báo lỗi tiếng Việt trong vài giây, không báo thành công.

### B3. Cài đầy đủ
- [ ] Đã chép và xóa thư mục `.crosspoint` trên thẻ SD (xem HUONG_DAN mục 1).
- [ ] Bấm **Cài đầy đủ** → hộp xác nhận → OK → thanh tiến trình chạy hết → "Đã cài đầy đủ bản 0.1.0".
- [ ] Máy khởi động vào CrossPoint. Vào **Settings → About** (hoặc **Cài đặt → Giới thiệu**): phiên bản là `2.1.0-dcna.0.1.0`.

### B4. Đọc sách
- [ ] Đổi ngôn ngữ giao diện sang Tiếng Việt (Settings → Language).
- [ ] Mở 1 cuốn EPUB tiếng Việt: chữ có dấu hiển thị đúng, lật trang bằng phím và cảm ứng được.
- [ ] Đèn nền bật/tắt và chỉnh được.
- [ ] Để máy tự ngủ, bấm nút nguồn → máy thức dậy và mở lại đúng trang.

### B5. Nút Cập nhật
- [ ] Bấm **Cập nhật** với bản 0.1.0 → trang cho phép (không bị chặn), cài xong máy giữ nguyên cài đặt và WiFi.

### B6. Readest
- [ ] Bật Plugins, cài Readest, đăng nhập qua trang File Transfer.
- [ ] Home → Plugins → Readest: thấy thư viện cloud; tải 1 cuốn về `/Readest/`.
- [ ] Đọc vài trang trên máy → menu → **Sync Progress** → mở Readest trên điện thoại: vị trí gần đúng (lệch ≤ 3 dòng là chấp nhận được).
- [ ] Đọc tiếp trên điện thoại → trên máy **Sync Progress** → máy nhảy tới đúng chỗ.

### B7. Quay về CrossPink (chỉ thử nếu muốn, hoặc khi có sự cố)
- [ ] **Khôi phục từ file sao lưu** → chọn file 16 MB → máy chạy lại CrossPink.

**Gửi lại cho agent:** kết quả từng ô, ảnh chụp màn hình lỗi (nếu có), và mô tả chính xác cách máy vào chế độ nạp.
