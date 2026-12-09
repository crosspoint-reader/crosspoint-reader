# Ghi chú kỹ thuật Phase 3

## 1. Tuya Cloud API (bản ký HMAC-SHA256)

Nguồn: tài liệu Tuya Developer "Sign requests for cloud authorization", và mã nguồn `tuya-iot-python-sdk` (`TuyaOpenAPI`). **Kiểm chứng bằng `tuya_probe.py` với khóa thật trước khi viết C++.**

- Header mọi request:
  - `client_id`: Access ID;
  - `sign`: chữ ký, hex viết hoa;
  - `t`: thời gian, mili giây kể từ epoch, dạng chuỗi;
  - `sign_method: HMAC-SHA256`;
  - `nonce`: có thể rỗng;
  - `access_token`: mọi lệnh **trừ** lệnh lấy token.
- `stringToSign = METHOD + "\n" + SHA256_hex(body) + "\n" + "" + "\n" + url`
  - `url` = đường dẫn + query, các khóa query **sắp xếp theo thứ tự chữ**;
  - body rỗng thì băm chuỗi rỗng.
- Lấy token: `sign = HMAC(secret, client_id + t + nonce + stringToSign)`.
- Các lệnh khác: `sign = HMAC(secret, client_id + access_token + t + nonce + stringToSign)`.
- `GET /v1.0/token?grant_type=1` → `result.access_token`, `result.expire_time` (giây, thường 7200), `result.refresh_token`.
- `GET /v1.0/iot-03/devices/{device_id}/status` → `result: [{code, value}, …]`; tìm `code` của đèn.
- `POST /v1.0/iot-03/devices/{device_id}/commands`, body `{"commands":[{"code":"switch_led","value":true}]}` → `success: true`.
- Lệch giờ quá ~15 phút → Tuya từ chối chữ ký. Vì vậy cần SNTP.
- Endpoint theo data center của tài khoản app:
  - Western America: `https://openapi.tuyaus.com`
  - Central Europe: `https://openapi.tuyaeu.com`
  - India: `https://openapi.tuyain.com`
  - China: `https://openapi.tuyacn.com`
  - Singapore: xem trong Tuya IoT console

  Lấy đúng endpoint từ trang Overview của project; **không đoán**.
- Lỗi hay gặp: `1004` sign invalid (sai secret/giờ/chuỗi ký), `1010` token invalid, `1106` permission deny (chưa link app account hoặc gói API hết hạn), `2009` thiết bị không thuộc project.

## 2. Cấu hình `/.crosspoint/tuya.json`

```json
{
  "endpoint": "https://openapi.tuyaus.com",
  "access_id": "xxxxxxxxxxxxxxxxxxxx",
  "access_secret": "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx",
  "devices": [
    { "name": "Đèn phòng khách", "id": "bf12ab34cd56ef7890abcd", "code": "switch_led" },
    { "name": "Đèn ngủ", "id": "bf98cd76ab54ef3210dcba", "code": "switch_1" }
  ]
}
```

- Tối đa 8 thiết bị. `code` mặc định `switch_led`. Tên hiển thị có dấu (UTF-8).
- File nằm trên thẻ SD, đọc được nếu rút thẻ. Chấp nhận được với thiết bị cá nhân, nhưng **phải** chặn qua trang web của máy (`ProtectedPaths`).

## 3. Màn hình Đèn

```
┌──────────────────────────────┐
│ Đèn                    WiFi ● │
├──────────────────────────────┤
│ ▶ Đèn phòng khách       Bật  │
│   Đèn ngủ               Tắt  │
│   Đèn bàn                …   │
│   Đèn hành lang          !   │
├──────────────────────────────┤
│ Xác nhận: bật/tắt · Giữ: làm │
│ mới · Quay lại: thoát        │
│ (dòng lỗi ngắn nếu có)       │
└──────────────────────────────┘
```

| Trạng thái | Khi nào | Màn hình |
|---|---|---|
| Đang kết nối | Vừa mở hoặc vừa bấm sau khi WiFi đã tắt | mọi dòng "…" |
| Sẵn sàng | Đã có token và đã đọc trạng thái | Bật / Tắt |
| Đang gửi | Vừa bấm Xác nhận | đổi ngay (lạc quan), chờ kết quả |
| Lỗi dòng | Lệnh hoặc đọc trạng thái lỗi | "!" + dòng lỗi ở chân |
| Lỗi chung | Không WiFi / không giờ / sai khóa / hết quyền | thông báo giữa màn + gợi ý cách sửa |
| WiFi tắt | 3 phút không thao tác | "…", chân màn: "Bấm phím bất kỳ để kết nối lại" |

- Phím: Lên/Xuống chọn; Xác nhận đảo trạng thái; giữ Xác nhận làm mới tất cả; Quay lại thoát. Chạm vào dòng = đảo trạng thái dòng đó.
- Tuân theo quy tắc input ownership (`.agents/rules/ui-activities.md#input-frames-and-ownership`): không xử lý sự kiện nhả phím còn sót lại từ màn hình trước.

## 4. Mục tiêu đo

- Mở màn → thấy trạng thái thật: ≤ 8 s với WiFi đã lưu.
- Bấm → đèn đổi trạng thái: ≤ 3 s khi đã có kết nối.
- Ghi thời gian thực tế vào báo cáo (log mức INFO).
