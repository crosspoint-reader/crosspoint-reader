# Kế hoạch Phase 4 — Kéo viền chỉnh đèn nền + OTA từ fork → dcna-v0.5.0

**Nhánh:** `dcna/phase-4` từ `origin/m4p-custom`.

---

## Phần A — F7: Kéo viền chỉnh đèn nền

### Task 4.1 — Khảo sát cảm ứng (không sửa code)

- [ ] Trả lời trong plan, có dẫn file và dòng:
  1. Toạ độ từ `isScreenTouchHeld(x, y)` / `wasScreenTouchDown(x, y)` đã theo hướng màn hình (xoay) chưa? Chiều rộng/cao dùng để chia vùng lấy từ đâu (`renderer.getScreenWidth()` …)?
  2. `wasSwipe()`, `wasBackGesture()`, `wasMenuGesture()`, `wasReaderMenuSwipeUp()` và chạm lật trang được tính lúc nào (khi nhả tay?) và bằng ngưỡng nào?
  3. Làm sao "nuốt" (consume) một lần chạm để nó không thành chạm lật trang hay vuốt khi nhả tay? Có hàm sẵn không (`consumePowerGesture`, `discardBufferedTouch` …), hay cần thêm cờ?
  4. Ở đâu trong `EpubReaderActivity::loop()` nên gọi bộ nhận cử chỉ, để nó chạy **trước** `detectTouchPageTurn` và các cử chỉ menu?
  5. Tần suất `loop()` khi đang giữ tay (ms).

### Task 4.2 — Bộ nhận cử chỉ (thuần, gtest trước)

**Files:** `src/dcna/EdgeLightGesture.{h,cpp}`, test `test/dcna_edge_light/`.

**Interfaces:**
```cpp
namespace dcna {
enum class EdgeLightMode : uint8_t { Off = 0, LeftBrightRightWarm = 1, LeftWarmRightBright = 2 };
enum class LightTarget : uint8_t { None, Brightness, Warmth };

struct EdgeLightConfig {
  int screenW, screenH;          // oriented screen size
  EdgeLightMode mode;
  bool hasWarmth;                // Frontlight.hasColorTemperature(); false -> warmth edge does nothing
};

struct EdgeLightUpdate {
  LightTarget target = LightTarget::None;
  bool active = false;           // gesture owns this touch (suppress page turn / swipes on release)
  bool changed = false;          // value changed since last update -> write hardware / redraw badge
  bool finished = false;         // finger lifted after an active drag -> persist settings
  uint8_t value = 0;             // 0..100
};

class EdgeLightGesture {
 public:
  void reset();
  // Call on touch down, every frame while held, and once on release.
  EdgeLightUpdate down(const EdgeLightConfig& c, int x, int y, uint8_t brightness, uint8_t warmth);
  EdgeLightUpdate move(const EdgeLightConfig& c, int x, int y);
  EdgeLightUpdate up();
};
// Pure helpers (also tested directly)
LightTarget edgeTarget(const EdgeLightConfig& c, int x, int y);    // None outside the edge zones
uint8_t valueForDrag(uint8_t startValue, int dyPx, int usableHeight); // up (dy<0) increases; clamp 0..100
}
```

Thông số (theo `GHI-CHU-KY-THUAT.md` mục 1):
- Vùng viền: rộng `max(40 px, 12% chiều rộng)`; bỏ phần trên cùng và dưới cùng, mỗi phần **15%** chiều cao, vì ở đó có cử chỉ menu và Home.
- Bắt đầu nhận là kéo khi `|dy| ≥ 16 px` **và** `|dy| ≥ 2·|dx|`. Nếu `|dx|` vượt trước thì bỏ, nhường cho vuốt/Back.
- Quy đổi: kéo hết `usableHeight` (70% chiều cao) = 100 điểm %. Lên = tăng.

- [ ] **Test trước** (`EdgeLightGestureTest`), màn 1072×1448 dọc, mode `LeftBrightRightWarm`:
  - `edgeTarget(x=20, y=700)` → `Brightness`; `edgeTarget(x=1060, y=700)` → `Warmth`; `edgeTarget(x=536, y=700)` → `None`; `edgeTarget(x=20, y=100)` → `None` (vùng trên 15%); `edgeTarget(x=20, y=1400)` → `None`.
  - mode `LeftWarmRightBright` → đổi ngược hai bên. mode `Off` → luôn `None`. `hasWarmth=false` → viền ấm trả `None`.
  - `down(20,700)` rồi `move(22,690)` (dy = −10) → `active=false` (chưa đủ ngưỡng); `move(24,680)` (dy = −20) → `active=true`.
  - Kéo ngang: `down(20,700)`, `move(80,705)` → không bao giờ `active`, `up()` → `finished=false`.
  - `valueForDrag(60, -1014, 1014)` → 100 (kẹp); `valueForDrag(60, -101, 1014)` → 70; `valueForDrag(60, 1014, 1014)` → 0.
  - Kéo 2 lần qua cùng một giá trị → lần sau `changed=false`.
  - `up()` sau khi active → `finished=true, active=true` (vẫn nuốt lần nhả này); `up()` khi chưa active → `active=false`.
  - Xoay ngang 1448×1072: vùng tính theo kích thước mới.
- [ ] FAIL → code → PASS. Commit `test(dcna): edge light gesture`.

### Task 4.3 — Gắn vào trình đọc

**Files:** `src/activities/reader/EpubReaderActivity.cpp` (móc ≤ 30 dòng), `src/activities/reader/ReaderUtils.h` (nếu cần cờ nuốt chạm), `src/dcna/EdgeLightBadge.{h,cpp}` (vẽ ô giá trị), cài đặt và chuỗi.

- [ ] Trong `loop()`, trước `detectTouchPageTurn`:
  - chạm xuống → `down(...)` với `SETTINGS.frontlightBrightness/Warmth`;
  - đang giữ → `move(...)`;
  - nhả → `up()`.
- [ ] Khi `changed`:
  - `Brightness` → `Frontlight.setBrightness(v)`; `v == 0` → `Frontlight.setOn(false)`; `v > 0` và đèn đang tắt → `setOn(true)`;
  - `Warmth` → `Frontlight.setWarmth(v)`.

  Ghi phần cứng tối đa mỗi 40 ms.
- [ ] Ô giá trị: hiện cạnh viền đang kéo, nội dung "Sáng 65%" / "Ấm 40%" (chuỗi I18n). Vẽ bằng làm mới một phần, tối đa 4 lần/giây. Biến mất 1,5 s sau khi nhả, và vùng trang dưới ô được vẽ lại sạch.
- [ ] `finished` → cập nhật `SETTINGS.frontlightBrightness/Warmth/frontlightOn` và lưu **một lần**.
- [ ] Khi `active` thì lần nhả tay đó **không** được thành lật trang, vuốt, Back, Home hay menu.
- [ ] Cài đặt `dcnaEdgeLight` (Enum: Tắt / Trái sáng – Phải ấm / Trái ấm – Phải sáng), mặc định "Trái sáng – Phải ấm", đặt trong nhóm cài đặt Màn hình (cạnh "Restore light on wake"). Máy không có đèn nền (`FREEINK_CAP_FRONTLIGHT` = 0) thì không hiện mục này.
- [ ] Chuỗi: `STR_DCNA_EDGE_LIGHT` = "Kéo viền chỉnh đèn" / "Edge swipe light"; 3 giá trị enum; `STR_DCNA_LIGHT_BADGE_BRIGHT` = "Sáng %d%%" / "Light %d%%"; `STR_DCNA_LIGHT_BADGE_WARM` = "Ấm %d%%" / "Warm %d%%". Kiểm bằng skill `dcna-ui-string`.
- [ ] Commit `feat(dcna): edge swipe brightness and warmth in reader`.

## Phần B — F8: OTA từ fork

### Task 4.4 — `ota.json` trong workflow phát hành (Python, pytest trước)

**Files:** `scripts/dcna/make_flash_bundle.py` (thêm hàm), `scripts/dcna/update_site_index.py` (ghi `firmware/ota.json`), `test/dcna/test_ota_manifest.py`, `.github/workflows/dcna-release.yml` (nếu cần).

**Định dạng `firmware/ota.json`** (luôn chỉ bản mới nhất, URL tương đối với `firmware/`):
```json
{
  "version": "0.5.0",
  "firmware": { "url": "0.5.0/firmware.bin", "size": 6353056, "sha256": "…" },
  "bootloader": { "size": 19472, "sha256": "…" },
  "partitions": { "size": 3072, "sha256": "…" },
  "notes": "- …"
}
```

- [ ] **Test trước:**
  - `ota_entry(manifest, notes)` lấy đúng `size` / `sha256` từ mục `full` của `manifest.json`;
  - URL = `"<version>/firmware.bin"`;
  - ghi `site/firmware/ota.json`;
  - phát hành bản **cũ hơn** bản đang có trên site (do sửa CHANGELOG nhầm) thì **không** ghi đè `ota.json`.
- [ ] Workflow: bước "Update gh-pages flasher site" gọi hàm mới. Chạy lại an toàn, giống `index.json`.
- [ ] Commit `ci(dcna): publish ota.json for on-device updates`.

### Task 4.5 — Logic OTA (thuần, gtest trước)

**Files:** `src/dcna/DcnaOta.{h,cpp}`, test `test/dcna_ota/`.

**Interfaces:**
```cpp
namespace dcna::ota {
struct Version { uint16_t major, minor, patch; };
bool parseVersion(std::string_view s, Version& out);            // "0.5.0"; rejects "v0.5", "0.5", "1.2.3.4"
bool dcnaVersionFromBuild(std::string_view crosspointVersion, Version& out); // "2.1.0-dcna.0.5.0" -> 0.5.0; "...-dcna.0.0.0-dev" -> false
int compare(const Version& a, const Version& b);                  // -1 / 0 / 1
struct Manifest { Version version; std::string firmwareUrl; size_t firmwareSize; std::string firmwareSha256;
                  size_t bootloaderSize; std::string bootloaderSha256; size_t partitionsSize; std::string partitionsSha256;
                  std::string notes; };
bool parseManifest(std::string_view json, Manifest& out);          // ArduinoJson; all fields required; sha256 = 64 hex
enum class Decision : uint8_t { UpToDate, UpdateAvailable, NeedsFullInstall, DevBuild, BadManifest };
Decision decide(const Version* running /* nullptr if dev build */, const Manifest& m,
                std::string_view deviceBootloaderSha256, std::string_view devicePartitionsSha256);
std::string resolveUrl(std::string_view baseDir, std::string_view relative); // ".../firmware/" + "0.5.0/firmware.bin"
}
```

- [ ] **Test trước:**
  - `parseVersion` hợp lệ và không hợp lệ;
  - `dcnaVersionFromBuild` với `"2.1.0-dcna.0.5.0"`, `"2.1.0-metalio_eink4_plus"` (→ false), bản dev;
  - `compare`;
  - `decide`:
    - mới hơn + bootloader/partitions khớp → `UpdateAvailable`;
    - bằng hoặc cũ hơn → `UpToDate`;
    - mới hơn nhưng bootloader khác → `NeedsFullInstall`;
    - bản dev → `DevBuild`;
  - `parseManifest` thiếu trường hoặc sha sai độ dài → false;
  - `resolveUrl`.
- [ ] FAIL → code → PASS. Commit `test(dcna): ota version and manifest logic`.

### Task 4.6 — Nối vào `OtaUpdater` và màn hình cập nhật

**Files:** `src/network/OtaUpdater.{h,cpp}` (móc dưới `#if CUSTOM_DCNA_FEATURES`, **thay** phần tắt OTA của Phase 1), `src/activities/settings/OtaUpdateActivity.cpp`, `src/dcna/DcnaOtaDevice.{h,cpp}` (đọc và băm vùng flash, chỉ chạy trên máy).

- [ ] `checkForUpdate()` (bản DCNA):
  1. tải `ota.json` bằng `HttpDownloader`/HTTPS có sẵn (giới hạn kích thước ≤ 8 KB);
  2. `parseManifest`;
  3. băm SHA-256 của `bootloader` (đọc `size` byte tại `0x2000` bằng `esp_flash_read`) và bảng phân vùng (tại `0x8000`) bằng mbedTLS;
  4. `decide`.
- [ ] `installUpdate()` (bản DCNA):
  - dùng lại đường ghi `esp_ota_*` và kiểm tra board tag có sẵn, URL = `resolveUrl(...)`;
  - băm SHA-256 **trên luồng dữ liệu** khi ghi; sai SHA hoặc sai kích thước → `esp_ota_abort`, báo lỗi, máy vẫn chạy bản cũ;
  - đúng → `esp_ota_end` → `esp_ota_set_boot_partition` → khởi động lại như luồng gốc.
- [ ] Màn hình:
  - đang kiểm tra;
  - "Đang dùng bản mới nhất (0.5.0)";
  - "Có bản 0.5.1" + ghi chú + kích thước + nút Cập nhật;
  - "Bản 0.6.0 cần Cài đầy đủ qua trang web: tuongsupra.github.io/crosspoint-reader";
  - đang tải x% → đang kiểm tra → khởi động lại;
  - lỗi (mạng, SHA, sai máy) kèm gợi ý.
- [ ] Chặn khi pin < 30% và không cắm sạc: "Cần pin trên 30% hoặc cắm sạc để cập nhật".
- [ ] Gỡ chuỗi `STR_DCNA_UPDATE_VIA_WEB` của Phase 1 nếu không còn dùng, hoặc dùng nó cho trạng thái `NeedsFullInstall`.
- [ ] Commit `feat(dcna): on-device OTA from the fork's flasher site`.

## Phần C — Kiểm tra và phát hành

### Task 4.7 — Kiểm tra tổng

- [ ] Skill `dcna-verify`: mọi dòng PASS. Báo kích thước firmware 0.4.0 → 0.5.0 (KB) và dung lượng còn trống.
- [ ] Subagent `dcna-reviewer` (đặc biệt: luồng OTA khi mất mạng hoặc mất điện giữa chừng; cử chỉ không chiếm nhầm lần chạm lật trang); `dcna-vi-editor` cho các chuỗi mới.
- [ ] `HUONG_DAN.md`: mục "Chỉnh đèn bằng kéo viền" và "Cập nhật OTA trên máy". Ghi rõ: chỉ khi trang web báo cần **Cài đầy đủ** mới phải cắm máy tính.
- [ ] CHANGELOG `## 0.5.0`:
  - Kéo lên/xuống ở viền trái/phải để chỉnh độ sáng và độ ấm đèn nền khi đọc sách.
  - Cập nhật firmware ngay trên máy (Cài đặt → Cập nhật), lấy bản DCNA mới nhất.
  - Bản này cài bằng **Cập nhật** trên trang nạp web (lần cuối phải dùng máy tính cho bản thường).

### Task 4.8 — Phát hành và thử OTA thật

- [ ] Chờ "push" → skill `dcna-release` cho `0.5.0`. Chủ dự án cập nhật lên 0.5.0 bằng trang web.
- [ ] Phát hành **`0.5.1`**, chỉ thêm vào CHANGELOG mục `## 0.5.1` "Bản thử cập nhật OTA, không đổi tính năng". Chờ "push".
- [ ] Chủ dự án vào Cài đặt → Cập nhật trên máy → thấy 0.5.1 → Cập nhật → máy khởi động lại vào `…-dcna.0.5.1`, cài đặt giữ nguyên.
- [ ] Báo cáo cuối phase.
