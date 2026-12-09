# Kiểm tra Phase 3

## A. Agent tự kiểm tra

| # | Kiểm tra | Kỳ vọng |
|---|---|---|
| A1 | `pytest test/dcna -k tuya` | PASS; có bằng chứng FAIL trước |
| A2 | `ctest -R "Tuya\|ProtectedPaths"` | PASS; vector C++ khớp vector Python |
| A3 | `grep -rn "access_secret\|accessSecret\|access_token" src \| grep -i log` | không có dòng log nào in bí mật |
| A4 | Build 2 env | SUCCESS; env gốc không có `TuyaActivity` được gọi |
| A5 | Toàn bộ test + clang-format | sạch |
| A6 | Thứ tự enum `HomeButtonAction` | phần tử mới ở cuối, trước `Count`; cài đặt nút cũ giữ nguyên nghĩa |

## B. Bạn tự kiểm tra

### B1. Trên máy tính, trước khi nạp firmware (Task 3.1)
- [ ] Tạo `tuya.json` từ `docs/dcna/tuya.example.json` với khóa thật.
- [ ] `python3 scripts/dcna/tuya_probe.py --config tuya.json token` → "Token OK, hết hạn sau 7200 s".
- [ ] `… status` → liệt kê đúng các đèn và trạng thái hiện tại.
- [ ] `… toggle 0` → đèn số 0 đổi trạng thái thật.
- [ ] Đèn nào lỗi "code không có": mở app Smart Life xem loại thiết bị, đổi `code` (thường `switch_led` cho bóng đèn, `switch_1` cho công tắc/ổ cắm), chạy lại.
- [ ] Gửi agent đầu ra (đã che khóa).

### B2. Trên máy đọc (sau khi nạp 0.4.0)
- [ ] Chép `tuya.json` vào `/.crosspoint/tuya.json` trên thẻ SD.
- [ ] Home → **Đèn**: trong ≤ 8 s thấy trạng thái đúng của mọi đèn.
- [ ] Chọn một đèn → Xác nhận → đèn thật đổi trạng thái trong ≤ 3 s; màn hình khớp.
- [ ] Chạm vào một dòng → đèn đổi trạng thái.
- [ ] Giữ Xác nhận → làm mới tất cả (đổi đèn bằng app điện thoại trước, rồi làm mới để thấy cập nhật).
- [ ] Rút điện router hoặc tắt WiFi → bấm bật/tắt → hiện "!" và thông báo dễ hiểu; Quay lại vẫn thoát được.
- [ ] Để màn Đèn 3 phút không đụng → chân màn báo WiFi đã tắt; bấm phím → kết nối lại.
- [ ] Đổi tên file thành `tuya.json.bak` → màn Đèn hướng dẫn tạo file, không treo.
- [ ] Cài đặt → Nút: gán **giữ phím tắt cạnh máy = Mở bảng đèn**. Đang đọc sách → giữ phím → màn Đèn → Quay lại → **đúng trang** đang đọc.
- [ ] Trang File Transfer trên điện thoại: thư mục `.crosspoint` **không** cho tải `tuya.json`.
- [ ] Readest, thước dòng, tự đồng bộ vẫn chạy như Phase 2.
