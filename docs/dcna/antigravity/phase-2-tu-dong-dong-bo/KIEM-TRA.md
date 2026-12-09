# Kiểm tra Phase 2

## A. Agent tự kiểm tra

| # | Kiểm tra | Kỳ vọng |
|---|---|---|
| A1 | `ctest -R AutoSync` | PASS; có bằng chứng FAIL trước khi code |
| A2 | Test "không bao giờ lùi" | lặp qua mọi giá trị enum, không có kết quả lùi |
| A3 | `ctest`, `pytest`, `node --test`, clang-format | sạch |
| A4 | Build 2 env | SUCCESS; env gốc không có `AutoSyncOnOpen` được gọi |
| A5 | Rà code task nền | có đường hủy khi `onExit`; không vẽ trong task; WiFi tắt ở mọi nhánh kết thúc |
| A6 | Log heap (từ chủ dự án) | internal largest free block trước sync ≥ mức đủ TLS (ghi số); sau sync trở lại như trước (không rò) |

## B. Bạn tự kiểm tra trên máy (sau khi nạp 0.3.0 bằng **Cập nhật**)

Chuẩn bị: điện thoại có Readest, cùng tài khoản. Máy đọc đã đăng nhập plugin Readest (Phase 0). Cùng một cuốn sách có trên cả 2 bên (tải từ thư viện Readest).

### B1. Điện thoại đi trước → máy tự nhảy
- [ ] Trên máy đọc tới trang X, để máy ngủ.
- [ ] Trên điện thoại đọc tiếp thêm khoảng 10 trang.
- [ ] Bấm nút nguồn đánh thức máy đọc:
  - [ ] trang cũ (X) **hiện ngay**, không chờ;
  - [ ] trong ≤ 10 giây máy **tự nhảy** tới gần vị trí trên điện thoại (lệch ≤ 3 dòng) và hiện "Đã đồng bộ từ Readest".

### B2. Máy đi trước → Readest nhận
- [ ] Đọc thêm 5 trang trên máy, để máy tự ngủ (hoặc bấm nút nguồn).
- [ ] Mở Readest trên điện thoại → nhảy tới vị trí mới.

### B3. Không lùi
- [ ] Trên điện thoại kéo về trang **trước** vị trí trên máy, đóng Readest.
- [ ] Đánh thức máy đọc → máy **giữ nguyên** trang, không nhảy lùi.

### B4. Không có mạng
- [ ] Tắt WiFi router (hoặc ra chỗ không có WiFi). Đánh thức máy, mở sách:
  - [ ] sách mở bình thường, **không** có thông báo lỗi;
  - [ ] đọc tiếp được ngay.

### B5. Đang lật trang thì không giật
- [ ] Điện thoại đi trước như B1. Đánh thức máy và **lật trang ngay lập tức**:
  - [ ] máy **không** nhảy giữa chừng khi bạn đã lật trang.

### B6. Không lặp lại
- [ ] Đang đọc → mở menu → quay lại sách: **không** sync lại (không có toast).
- [ ] Mở từ điển hoặc footnote rồi quay lại: không sync lại.

### B7. Pin và tắt tính năng
- [ ] Cài đặt → KOReader Sync: có "Tự đồng bộ khi mở sách" (Bật) và "Sync on Sleep" (Bật).
- [ ] Tắt "Tự đồng bộ khi mở sách" → làm lại B1 → máy **không** tự nhảy.
- [ ] Ghi lại mức pin sau 1 ngày dùng bình thường, so với Phase 1 (để phát hiện hao pin bất thường).

### B8. Log (nếu agent yêu cầu)
- [ ] Mở trang esptool-js Console (hoặc PuTTY), cắm máy, đánh thức và mở sách, chép toàn bộ log gửi agent.
