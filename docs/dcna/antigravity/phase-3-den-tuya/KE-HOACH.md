# Kế hoạch Phase 3 — Đèn Tuya → dcna-v0.4.0

**Nhánh:** `dcna/phase-3` từ `origin/m4p-custom`.

---

### Task 3.1 — Công cụ thử trên máy tính `tuya_probe.py` (làm trước tiên)

**Files:** `scripts/dcna/tuya_probe.py`, `test/dcna/test_tuya_probe.py`, `docs/dcna/tuya.example.json`.

**Interfaces (Python):**
```python
def string_to_sign(method: str, path_with_query: str, body: str) -> str
    # METHOD + "\n" + sha256_hex(body) + "\n" + "" + "\n" + path_with_sorted_query
def sorted_path(path: str, query: dict) -> str   # "/v1.0/token?grant_type=1" (keys sorted, no encoding beyond Tuya's rule)
def sign(client_id: str, secret: str, t_ms: int, nonce: str, sts: str, access_token: str = "") -> str
    # HMAC-SHA256(secret, client_id + access_token + str(t_ms) + nonce + sts).hexdigest().upper()
def load_config(path) -> dict   # validates endpoint (https), access_id, access_secret, 1..8 devices with name/id/code (default "switch_led")
CLI: tuya_probe.py --config tuya.json token | status | toggle <index> | on <index> | off <index>
```

- [ ] **Test pytest trước** (không gọi mạng):
  - `string_to_sign("GET", "/v1.0/token?grant_type=1", "")` có dòng 2 = `e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855` (SHA-256 của chuỗi rỗng).
  - `sorted_path("/v1.0/devices/status", {"device_ids":"b,a","x":"1"})` → khóa sắp xếp theo thứ tự chữ.
  - `sign(...)`: so với `hmac.new(...)` tính độc lập trong test; viết hoa; dài 64 ký tự.
  - `load_config`: thiếu `access_secret` → lỗi tiếng Việt; 9 thiết bị → lỗi; `code` thiếu → `switch_led`; endpoint `http://` → lỗi.
- [ ] FAIL → code → PASS.
- [ ] CLI in kết quả **che khóa** (chỉ hiện 4 ký tự đầu của id, không in secret/token). Dùng thư viện chuẩn Python (`urllib.request`, `hmac`, `hashlib`), không thêm thư viện ngoài.
- [ ] Sinh **vector test cho C++**: `tuya_probe.py vectors > test/dcna_tuya/vectors.json`, với khóa giả cố định (không phải khóa thật). Gồm 3 trường hợp: lấy token, đọc trạng thái, gửi lệnh có body JSON.
- [ ] Viết hướng dẫn ngắn trong `docs/dcna/HUONG_DAN.md` (mục "Đèn Tuya – chuẩn bị"): tạo `tuya.json` từ `tuya.example.json`, chạy
  ```bash
  python3 scripts/dcna/tuya_probe.py --config tuya.json token
  python3 scripts/dcna/tuya_probe.py --config tuya.json status
  python3 scripts/dcna/tuya_probe.py --config tuya.json toggle 0
  ```
- [ ] Commit `feat(dcna): tuya_probe host tool and signing vectors`.
- [ ] **DỪNG.** Chờ chủ dự án chạy với khóa thật và báo: token OK? trạng thái đúng? đèn bật/tắt được? `code` đúng cho từng đèn? Sai endpoint/code thì sửa cấu hình theo kết quả, không đoán.

### Task 3.2 — Chữ ký và cấu hình C++ (thuần, gtest trước)

**Files:** `src/dcna/tuya/TuyaSign.{h,cpp}`, `src/dcna/tuya/TuyaConfig.{h,cpp}`, test `test/dcna_tuya/` (đọc `vectors.json` hoặc nhúng hằng số sinh từ đó).

**Interfaces:**
```cpp
namespace tuya {
std::string sha256Hex(std::string_view data);
std::string stringToSign(std::string_view method, std::string_view pathWithSortedQuery, std::string_view body);
std::string sign(std::string_view clientId, std::string_view secret, uint64_t tMs, std::string_view nonce,
                 std::string_view sts, std::string_view accessToken = {});   // uppercase hex
struct Device { std::string name, id, code; };
struct Config { std::string endpoint, accessId, accessSecret; std::vector<Device> devices; };
enum class ConfigError : uint8_t { None, Missing, BadJson, NoEndpoint, NotHttps, NoCredentials, NoDevices, TooManyDevices };
ConfigError parseConfig(std::string_view json, Config& out);   // ArduinoJson; code defaults to "switch_led"; max 8 devices
}
```

- [ ] Test: mọi vector trong `vectors.json` khớp; các lỗi cấu hình giống test Python.
- [ ] HMAC/SHA-256: trên thiết bị dùng mbedTLS (`mbedtls/md.h`); trên host test dùng bản thay thế có sẵn trong `test/` (xem các test khác đã giả lập mbedTLS ra sao) hoặc bản SHA-256 nhỏ chỉ dùng cho test. Ghi quyết định vào báo cáo.
- [ ] FAIL → code → PASS. Commit `feat(dcna): tuya signing and config parsing`.

### Task 3.3 — `TuyaClient` (mạng)

**Files:** `src/dcna/tuya/TuyaClient.{h,cpp}`.

**Interfaces:**
```cpp
namespace tuya {
enum class Result : uint8_t { Ok, NoWifi, NoTime, Http, TokenInvalid, PermissionDenied, Timeout, BadResponse };
class Client {
 public:
  explicit Client(const Config& cfg);
  Result ensureToken();                               // GET /v1.0/token?grant_type=1; refresh if < 60 s left or after code 1010
  Result readState(const Device& d, bool& on);        // GET /v1.0/iot-03/devices/{id}/status; finds d.code
  Result setState(const Device& d, bool on);          // POST /v1.0/iot-03/devices/{id}/commands
  void close();                                       // ends the TLS session
};
const char* resultMessageId(Result r);                 // StrId name for the UI
}
```

- [ ] Một phiên TLS duy nhất (`freeink::SecureHttpClient`, giống `PluginCatalogActivity`). Timeout 8 s mỗi request.
- [ ] Giờ chuẩn: trước khi ký, kiểm tra đồng hồ hợp lệ (`TrustedTime` / SNTP khi join WiFi). Chưa có giờ → chờ tối đa 5 s → `NoTime`.
- [ ] Phân tích JSON trả về: `success`, `code`, `msg`, `result`. Mã 1010 → `TokenInvalid` (làm mới token, thử lại 1 lần); 1106 / 28841002 hoặc "permission deny" → `PermissionDenied` (gói IoT Core hết hạn hoặc chưa cấp quyền).
- [ ] Không log secret/token; log mã lỗi và thời gian.
- [ ] Test host cho phần phân tích phản hồi (tách thành hàm thuần `parseStatusResponse`, `parseCommandResponse`, `parseTokenResponse` với JSON mẫu từ `tuya_probe.py` đầu ra thật đã che).
- [ ] Commit `feat(dcna): tuya cloud client`.

### Task 3.4 — Màn hình Đèn

**Files:** `src/activities/tuya/TuyaActivity.{h,cpp}`, chuỗi I18n.

- [ ] Theo `GHI-CHU-KY-THUAT.md` mục 3 (hành vi, trạng thái, phím, chạm).
- [ ] Mạng chạy ngoài luồng vẽ (task nền như Phase 2, hoặc cơ chế có sẵn cho activity mạng; chọn và ghi lý do).
- [ ] Cập nhật lạc quan: bấm thì đổi ngay trên màn; lỗi thì trả lại trạng thái cũ, hiện "!" và dòng lỗi ngắn ở chân màn.
- [ ] Chỉ làm mới phần thay đổi (partial refresh như các list activity khác).
- [ ] 3 phút không thao tác → tắt WiFi, trạng thái về "…"; bấm phím bất kỳ thì kết nối lại.
- [ ] Thiếu hoặc sai `tuya.json` → màn hướng dẫn: đường dẫn file và lỗi cụ thể (theo `ConfigError`).
- [ ] Commit `feat(dcna): tuya lights screen`.

### Task 3.5 — Lối vào và bảo vệ file

**Files:** `src/activities/home/HomeActivity.cpp` (mục "Đèn"), `src/util/HomeButtonInput.h` + `src/HomeButtonSettings.h` (thêm thao tác `OpenLights` **trước** `Count`, kèm nhãn), nơi xử lý thao tác nút trong reader, `src/network/ProtectedPaths.h` (thêm `"/.crosspoint/tuya.json"`), test `test/protected_paths/` (thêm case).

- [ ] **Test trước:** `test/protected_paths` có case `/.crosspoint/tuya.json`, `/.CROSSPOINT/TUYA.JSON`, alias 8.3 → bị chặn.
- [ ] Kiểm tra cài đặt nút đã lưu theo chỉ số enum: thêm phần tử mới ở cuối (trước `Count`) để cài đặt cũ không bị lệch nghĩa. Có `static_assert` kích thước mảng nhãn.
- [ ] Mở từ reader → thoát → về đúng trang (dùng cơ chế activity stack sẵn có).
- [ ] Commit `feat(dcna): lights entry points and protect tuya.json`.

### Task 3.6 — Kiểm tra tổng và phát hành

- [ ] Toàn bộ kiểm tra `QUY-TAC-CHUNG.md` mục 5; kích thước firmware trước/sau.
- [ ] Dùng `curl` qua trang File Transfer của máy (chủ dự án làm, hoặc mô tả cách làm) để chắc `tuya.json` không tải được.
- [ ] `HUONG_DAN.md`: mục "Đèn Tuya" (tạo project, lấy khóa, `tuya.json`, chép vào thẻ, gán phím tắt, gia hạn IoT Core).
- [ ] CHANGELOG `## 0.4.0`: màn hình Đèn (Tuya Cloud), phím tắt "Mở bảng đèn", công cụ `tuya_probe.py`.
- [ ] Báo cáo; chờ "push".
