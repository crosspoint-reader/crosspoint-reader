# Ghi chú kỹ thuật Phase 4

## 1. F7 — Kéo viền chỉnh đèn nền

### Vùng và cử chỉ

```
 ┌──────────────────────────────┐  ← 15% trên: menu đọc (vuốt từ mép trên) — KHÔNG nhận
 │                              │
 ├────┐                  ┌──────┤
 │ ↑  │                  │   ↑  │
 │SÁNG│   vùng đọc /     │  ẤM  │  ← viền rộng max(40 px, 12% chiều rộng)
 │ ↓  │   chạm lật trang │   ↓  │     kéo dọc = chỉnh; chạm nhẹ = lật trang như cũ
 ├────┘                  └──────┤
 │                              │
 └──────────────────────────────┘  ← 15% dưới: Home / menu vuốt lên — KHÔNG nhận
```

- Toạ độ dùng theo **hướng màn hình hiện tại**. Khi xoay, "trái/phải" là theo người đọc. Task 4.1 xác nhận `MappedInputManager` đã trả toạ độ theo hướng chưa.
- Chỉ nhận là kéo khi đi **dọc** đủ 16 px và độ dọc ≥ 2 lần độ ngang. Kéo ngang (vuốt lật trang, Back từ mép trái) không bị ảnh hưởng.
- Một lần chạm đã thành kéo thì **toàn bộ** lần chạm đó thuộc về cử chỉ này: lúc nhả tay không được lật trang, không vuốt, không Back/Home/menu.
- Ví dụ test trong `KE-HOACH.md` dùng màn 1072×1448. Thêm một test với **độ phân giải thật** của M4P (lấy từ `renderer.getScreenWidth/Height()` hoặc board profile) và ghi số đó vào báo cáo.

### Quy đổi

- Chiều dài dùng để kéo = 70% chiều cao màn hình (phần giữa). Kéo hết chiều dài đó = 100 điểm %.
- Giá trị = giá trị lúc bắt đầu + (−dy / chiều dài) × 100, làm tròn, kẹp 0..100. Kéo lên là tăng.
- Độ sáng về 0 → tắt đèn (`Frontlight.setOn(false)`). Kéo lên lại → bật đèn và đặt độ sáng mới.
- Máy không chỉnh được độ ấm (`!Frontlight.hasColorTemperature()`) → viền ấm không làm gì, chạm vẫn lật trang.

### Phần cứng, màn hình, lưu

- `Frontlight.setBrightness/setWarmth` ghi ngay ra phần cứng. Giới hạn mỗi 40 ms để không làm nghẽn I2C/PWM.
- E-ink chậm: chỉ vẽ ô giá trị bằng làm mới một phần (chế độ nhanh), tối đa khoảng 4 lần/giây. Đèn vẫn đổi liên tục dù ô hiển thị chậm hơn.
- Lưu cài đặt **một lần** khi nhả tay, không lưu mỗi lần đổi, để đỡ ghi thẻ SD nhiều.
- Bảng đèn `FrontlightPanelActivity` đọc lại `SETTINGS.frontlight*` khi mở, nên hai cách chỉnh luôn khớp nhau.

## 2. F8 — OTA từ fork

### Vì sao dùng `ota.json` trên GitHub Pages thay vì GitHub API

- API `releases/latest` trả JSON lớn và bị giới hạn số lượt gọi. File `ota.json` nhỏ (< 1 KB), cùng tên miền với file firmware, nên dễ kiểm soát.
- Firmware tải từ `https://tuongsupra.github.io/crosspoint-reader/firmware/<ver>/firmware.bin`, đúng file trang nạp web dùng, đã có SHA-256 trong `manifest.json`.
- Rủi ro chứng chỉ: kiểm tra bộ chứng chỉ gốc của `SecureHttpClient` có chấp nhận `github.io` không (Task 4.6, log khi chạy thật). Không chấp nhận thì báo lỗi rõ, **không** tắt kiểm tra chứng chỉ.

### Khi nào được OTA

| Tình huống | Kết quả |
|---|---|
| Bản mới hơn, bootloader + bảng phân vùng trên máy trùng với bản mới | Cho cập nhật |
| Bản bằng hoặc cũ hơn | "Đang dùng bản mới nhất" |
| Bản mới hơn nhưng bootloader hoặc bảng phân vùng khác | Từ chối, hướng sang **Cài đầy đủ** trên trang web (bootloader phải khớp ESP-IDF của app) |
| Bản build dev (`0.0.0-dev`) | Không tự cập nhật, báo là bản thử nghiệm |
| `ota.json` hỏng hoặc thiếu trường | Báo lỗi, không làm gì |

### An toàn khi ghi

- Ghi vào phân vùng OTA **không đang chạy** (`esp_ota_get_next_update_partition`). Lỗi giữa chừng → `esp_ota_abort`, phân vùng đang chạy không bị đụng tới, máy vẫn khởi động bản cũ.
- Băm SHA-256 trên luồng dữ liệu, so với `ota.json` **trước** `esp_ota_set_boot_partition`.
- Giữ kiểm tra board tag có sẵn (`FirmwareBoardTag.h`), để file của máy khác không cài được.
- Pin ≥ 30% hoặc đang sạc.

### Quan hệ với trang nạp web

- Trang web vẫn là cách duy nhất cho: lần cài đầu, Cài đầy đủ, Khôi phục, Sao lưu.
- Chế độ "Cập nhật" trên trang web và OTA trên máy dùng chung một file `firmware.bin`.
