# Kiểm tra Phase 4

## A. Agent tự kiểm tra

| # | Kiểm tra | Kỳ vọng |
|---|---|---|
| A1 | `ctest -R "EdgeLight\|DcnaOta"` | PASS; có bằng chứng FAIL trước khi code |
| A2 | `pytest test/dcna -k ota` | PASS (gồm trường hợp phát hành bản cũ hơn không ghi đè `ota.json`) |
| A3 | Skill `dcna-verify` | mọi dòng PASS; kích thước 0.4.0 → 0.5.0 và dung lượng còn trống (KB) |
| A4 | Env gốc `metalio_eink4_plus` | SUCCESS; OTA vẫn trỏ về repo gốc như upstream |
| A5 | Rà luồng OTA | mọi nhánh lỗi gọi `esp_ota_abort`; chỉ `set_boot_partition` sau khi SHA khớp |
| A6 | Rà cử chỉ | khi `active`, lần nhả tay không tới được `detectTouchPageTurn` / `wasSwipe` / Back / Home / menu |
| A7 | gh-pages sau khi phát hành | có `firmware/ota.json` với version mới nhất, sha khớp `manifest.json` |

## B. Bạn tự kiểm tra trên máy

### B1. Cài bản 0.5.0 (lần cuối dùng trang web cho bản thường)
- [ ] Trang nạp → chọn 0.5.0 → **Cập nhật**. Máy giữ cài đặt.
- [ ] Cài đặt → Giới thiệu: `…-dcna.0.5.0`.

### B2. Kéo viền chỉnh đèn (đang đọc sách, đèn nền bật)
- [ ] Đặt ngón tay ở **giữa viền trái**, kéo **lên** → đèn sáng dần ngay khi kéo; ô "Sáng …%" hiện cạnh viền.
- [ ] Kéo **xuống** hết → đèn tắt (0%). Kéo lên lại → đèn bật lại.
- [ ] **Viền phải**, kéo lên → ánh sáng **ấm hơn** (vàng hơn); kéo xuống → lạnh hơn (trắng xanh). Ô "Ấm …%".
- [ ] Thả tay → ô biến mất sau khoảng 1,5 s, trang sạch, **không bị lật trang**.
- [ ] **Chạm nhẹ** vào viền trái/phải (không kéo) → lật trang như trước.
- [ ] **Vuốt ngang** để lật trang ở giữa màn và gần viền → vẫn lật bình thường.
- [ ] Kéo ở **góc trên** hoặc **góc dưới** viền → không chỉnh đèn; cử chỉ menu/Home vẫn như cũ.
- [ ] Mở bảng đèn (menu → đèn nền): giá trị khớp với giá trị vừa kéo.
- [ ] Tắt máy, bật lại → đèn giữ mức vừa chỉnh (nếu bật "Restore light on wake").
- [ ] Cài đặt → Màn hình → **Kéo viền chỉnh đèn**:
  - [ ] đổi sang "Trái ấm – Phải sáng" → hai bên đổi chức năng;
  - [ ] chọn "Tắt" → kéo viền không làm gì, chạm vẫn lật trang.
- [ ] Xoay màn hình ngang → trái/phải theo hướng đọc mới.

### B3. OTA trên máy
- [ ] Sau khi agent phát hành **0.5.1**: máy kết nối Wi-Fi, pin > 30%.
- [ ] Cài đặt → **Cập nhật** (Check for updates) → hiện "Có bản 0.5.1", ghi chú, kích thước.
- [ ] Bấm Cập nhật → thanh % chạy → máy tự khởi động lại.
- [ ] Giới thiệu: `…-dcna.0.5.1`; cài đặt, Wi-Fi, sách, tiến độ đọc giữ nguyên.
- [ ] Vào lại Cập nhật → "Đang dùng bản mới nhất (0.5.1)".
- [ ] **Mất mạng giữa chừng**: trong lúc tải, tắt router → máy báo lỗi, khởi động lại vẫn là bản cũ, dùng bình thường.
- [ ] **Pin thấp**: rút sạc khi pin < 30% → máy từ chối và nhắc cắm sạc.
