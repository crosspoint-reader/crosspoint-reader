# Kiểm tra Phase 5 (hồi quy toàn bộ cho bản 1.0.0)

## A. Agent tự kiểm tra

| # | Kiểm tra | Kỳ vọng |
|---|---|---|
| A1 | Build 2 env sau merge | SUCCESS; ghi kích thước 0.5.0 → 1.0.0 |
| A2 | `ctest`, `pytest test/dcna`, `node --test flasher/core.test.mjs` | 100% |
| A3 | 8 lỗi nhỏ | mỗi lỗi có commit + test FAIL→PASS (hoặc kiểm Playwright) |
| A4 | `git diff upstream/<nguồn>...HEAD --stat` | chỉ file DCNA và các móc trong bảng ở `GHI-CHU-KY-THUAT.md` |
| A5 | Chuyển đổi cài đặt 0.5.0 → 1.0.0 | test với JSON mẫu, giữ nguyên lề, giãn dòng, thước dòng, auto sync, nút, kéo viền chỉnh đèn |
| A6 | Trang nạp (Playwright) | danh sách phiên bản; manifest 404 → báo lỗi; nút chọn phiên bản bị khóa khi bận |

## B. Bạn tự kiểm tra trên máy (bản 1.0.0)

**Trước khi nạp:** **Sao lưu toàn bộ** (file mới, cất riêng), ghi lại các cài đặt quan trọng.

### B1. Cài đặt bản mới
- [ ] Theo ghi chú phát hành, dùng **Cập nhật** hoặc **Cài đầy đủ**. Nếu trang chặn Cập nhật thì dùng Cài đầy đủ.
- [ ] Giới thiệu: `…-dcna.1.0.0`.

### B2. Đọc sách (hồi quy Phase 0–1)
- [ ] EPUB tiếng Việt hiển thị đúng; lật trang phím và cảm ứng.
- [ ] Lề trái/phải, trên/dưới; giãn dòng %; thước dòng Chấm/Gạch, Nhạt/Vừa: giống Phase 1.
- [ ] Đèn nền, từ điển, highlight, bookmark.

### B3. Readest và tự đồng bộ (hồi quy Phase 0, 2)
- [ ] Duyệt và tải sách từ Readest.
- [ ] Kịch bản B1–B6 của Phase 2: điện thoại đi trước → máy tự nhảy; máy đi trước → Readest nhận; không lùi; không mạng thì im lặng.

### B4. Đèn Tuya (hồi quy Phase 3)
- [ ] Màn Đèn: trạng thái đúng, bật/tắt ≤ 3 s, phím tắt mở bảng đèn từ trong sách và quay về đúng trang.

### B5. Trang nạp (lỗi nhỏ đã sửa)
- [ ] Chọn **Khôi phục** với file `firmware.bin` (không phải file sao lưu) → bị từ chối ngay, máy không bị xóa.
- [ ] Rút cáp giữa lúc **Cập nhật** → báo lỗi; cắm lại, Cập nhật lần nữa → máy chạy bình thường.

### B6. Dùng thực tế 3 ngày
- [ ] Không treo, không khởi động lại bất thường.
- [ ] Pin: ghi % mỗi tối; so với Phase 1 không giảm nhanh bất thường.
- [ ] Ghi lại mọi điều khó chịu để làm bản 1.1.
