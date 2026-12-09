# Kiểm tra Phase 1

## A. Agent tự kiểm tra

| # | Kiểm tra | Kỳ vọng |
|---|---|---|
| A1 | `ctest -R "ReaderLayout\|LineGuide"` | các test mới PASS; đã có bằng chứng FAIL trước khi code |
| A2 | `ctest` toàn bộ | 100% passed |
| A3 | `pio run -e metalio_eink4_plus_custom` | SUCCESS; kích thước tăng ≤ 20 KB so với 0.1.0 |
| A4 | `pio run -e metalio_eink4_plus` | SUCCESS, **không** có symbol `lineguide` trong `firmware.map` (hoặc có nhưng không được gọi; ghi rõ) |
| A5 | `git diff origin/m4p-custom --stat` | file gốc bị sửa chỉ là các móc đã liệt kê trong kế hoạch |
| A6 | `grep -rn "screenMargin" src lib` | chỉ còn ở `CrossPointSettings`, `SettingsList`, và hàm `marginH/V` |
| A7 | Đọc `settings.json` cũ (từ bản 0.1.0) | test chuyển đổi: H = V = margin cũ; % = hệ số cũ × 100 |
| A8 | `pytest`, `node --test`, `clang-format` | sạch |

## B. Bạn tự kiểm tra trên máy (sau khi nạp 0.2.0 bằng **Cập nhật**)

### B1. Nâng cấp giữ nguyên
- [ ] Trước khi cập nhật: mở 1 cuốn sách, nhớ trang, chụp ảnh màn hình.
- [ ] Bấm **Cập nhật** trên trang nạp → máy giữ nguyên WiFi và cài đặt.
- [ ] Mở lại cuốn đó: **cùng trang, cùng bố cục** như ảnh chụp (không hiện "Indexing…" chỉ vì nâng cấp).
- [ ] Cài đặt → Giới thiệu: `2.1.0-dcna.0.2.0`.
- [ ] Cài đặt → Cập nhật hệ thống: hiện "Bản DCNA cập nhật qua trang nạp web…", không tải gì.

### B2. Lề
- [ ] Cài đặt → Chữ: có **Lề trái/phải** và **Lề trên/dưới**, chọn được 0–80 theo bước 2.
- [ ] Đặt trái/phải = 0: chữ sát mép nhưng **không bị cắt**.
- [ ] Đặt trên/dưới = 40, trái/phải = 10: trang thay đổi đúng như chọn; thanh trạng thái vẫn ở đáy và không đè chữ.
- [ ] Xoay màn hình ngang: lề vẫn hợp lý.

### B3. Giãn dòng
- [ ] Chọn 100%, 150%, 200%: khoảng cách dòng thay đổi rõ, chữ không đè nhau ở 100%.

### B4. Thước dòng (so với ảnh CrossPink)
- [ ] Bật **Thước dòng = Chấm**, Độ đậm Nhạt, Vị trí 2.
- [ ] Chấm nằm **dưới** đuôi g/p/y và dấu nặng, không chạm. Thử cỡ chữ nhỏ nhất và lớn nhất.
- [ ] Dòng cuối đoạn ngắn → hàng chấm ngắn theo; dòng thụt đầu đoạn → chấm bắt đầu từ chỗ thụt.
- [ ] Không có chấm ở khoảng trống giữa đoạn và quanh ảnh.
- [ ] Đổi **Gạch đứt**, **Vừa**, Vị trí 0 và 12: thấy khác biệt.
- [ ] Bật/tắt thước dòng: **không** hiện "Indexing…".
- [ ] Lật 20 trang liên tục: tốc độ không chậm thấy rõ so với khi tắt.
- [ ] Gửi agent **2 ảnh chụp** (Nhạt và Vừa) cùng một trang để so với ảnh CrossPink.

### B5. Không hỏng tính năng cũ
- [ ] Readest: Sync Progress vẫn chạy.
- [ ] Highlight/clipping, từ điển vẫn dùng được.
