# Kế hoạch Phase 1 — Trang đọc → dcna-v0.2.0

**Nhánh:** `dcna/phase-1` từ `origin/m4p-custom`.
**Nguyên tắc:** TDD cho mọi logic thuần. File gốc chỉ nhận móc ngắn trong `#if CUSTOM_DCNA_FEATURES`.

---

### Task 1.1 — Tắt OTA trên máy (tạm thời, Phase 4 bật lại và trỏ về fork)

Viết phần tắt sao cho Phase 4 dễ thay: một hàm duy nhất quyết định nguồn cập nhật, bọc trong `#if CUSTOM_DCNA_FEATURES`.

**Files:** sửa `src/network/OtaUpdater.cpp` (móc ngắn), sửa màn hình cập nhật (`src/activities/settings/OtaUpdateActivity.cpp`), thêm chuỗi `STR_DCNA_UPDATE_VIA_WEB` vào `english.yaml` + `vietnamese.yaml`.

- [ ] Đọc `OtaUpdater.cpp` và `OtaUpdateActivity.cpp` để tìm điểm bắt đầu kiểm tra cập nhật.
- [ ] Dưới `CUSTOM_DCNA_FEATURES`: hàm kiểm tra cập nhật **không gọi mạng**, trả về trạng thái "không có bản mới"; màn hình hiện:
  - VI: "Bản DCNA cập nhật qua trang nạp web: tuongsupra.github.io/crosspoint-reader"
  - EN: "DCNA builds update from the web flasher: tuongsupra.github.io/crosspoint-reader"
- [ ] Nếu có chỗ khác tự kiểm tra OTA khi khởi động hoặc qua web server (grep `OtaUpdater`, `checkForUpdate`), tắt tương tự.
- [ ] Build env custom và env gốc. Env gốc **không** đổi.
- [ ] Commit `feat(dcna): disable on-device OTA in DCNA builds`.

### Task 1.2 — Logic chuyển đổi cài đặt (thuần, có test)

**Files:** tạo `src/dcna/ReaderLayoutSettings.h` (header-only hoặc + `.cpp`), test `test/dcna_reader_layout/` (đăng ký vào `test/CMakeLists.txt` theo mẫu `test/progress_comparison/`).

**Interfaces:**
```cpp
namespace dcna {
constexpr uint8_t MARGIN_MIN = 0, MARGIN_MAX = 80, MARGIN_STEP = 2;
constexpr uint8_t LINE_PCT_MIN = 100, LINE_PCT_MAX = 200, LINE_PCT_STEP = 5;
uint8_t clampMargin(int px);                       // kẹp 0..80 và làm tròn về bước 2 (xuống)
uint8_t clampLinePercent(int pct);                 // kẹp 100..200, làm tròn về bước 5 (gần nhất)
uint8_t linePercentFromLegacyIndex(uint8_t idx);   // 0..6 → 100,110,120,130,145,160,175; ngoài khoảng → 120
float lineCompressionFromPercent(uint8_t pct);     // pct / 100.0f
}
```

- [ ] **Test trước** (`ReaderLayoutSettingsTest`):
  - `clampMargin(-3)==0`, `clampMargin(5)==4`, `clampMargin(81)==80`, `clampMargin(40)==40`
  - `clampLinePercent(99)==100`, `clampLinePercent(137)==135`, `clampLinePercent(138)==140`, `clampLinePercent(250)==200`
  - `linePercentFromLegacyIndex(2)==120`, `(4)==145`, `(6)==175`, `(9)==120`
  - `lineCompressionFromPercent(145)` gần bằng `1.45f` (EXPECT_FLOAT_EQ)
- [ ] Chạy `ctest -R ReaderLayout` → **FAIL** (chưa có code). Dán lỗi.
- [ ] Viết code → PASS. Commit `test(dcna): reader layout settings helpers`.

### Task 1.3 — Cài đặt mới và chuyển đổi khi nâng cấp

**Files:** `src/CrossPointSettings.{h,cpp}` (móc), `src/SettingsList.cpp` (móc), `lib/I18n/translations/{english,vietnamese}.yaml`.

- [ ] Thêm trường (dưới `#if CUSTOM_DCNA_FEATURES`): `uint8_t screenMarginH`, `uint8_t screenMarginV`, `uint8_t lineSpacingPercent`; mặc định lấy từ `screenMargin` / `lineSpacing` hiện có.
- [ ] Khóa JSON: `dcnaMarginH`, `dcnaMarginV`, `dcnaLinePercent`. Khi đọc file cài đặt (`fromJson`, gần `CrossPointSettings.cpp:240`): khóa mới **không có** thì tính từ giá trị cũ:
  - `screenMarginH = screenMarginV = clampMargin(screenMargin)`
  - `lineSpacingPercent = linePercentFromLegacyIndex(lineSpacing)`

  Vẫn giữ và ghi khóa cũ để quay về bản gốc không hỏng.
- [ ] `getReaderLineCompression()` (`CrossPointSettings.cpp:374`): dưới cờ thì trả `lineCompressionFromPercent(lineSpacingPercent)`.
- [ ] Hàm trợ giúp `int marginH() const`, `int marginV() const`: dưới cờ trả giá trị mới, không có cờ trả `screenMargin`.
- [ ] `SettingsList.cpp`: dưới cờ, thay mục `STR_SCREEN_MARGIN` bằng 2 mục `Value` (`STR_DCNA_MARGIN_H`, `STR_DCNA_MARGIN_V`, `{0,80,2}`), thay `STR_LINE_SPACING` StaticEnum bằng `Value` (`STR_LINE_SPACING`, `{100,200,5}`, hiển thị "%"). Giữ `.withTextSettings()`.
- [ ] Chuỗi: `STR_DCNA_MARGIN_H` = "Lề trái/phải" / "Left/right margin"; `STR_DCNA_MARGIN_V` = "Lề trên/dưới" / "Top/bottom margin".
- [ ] Build OK. Commit `feat(dcna): separate H/V margins and line spacing percent`.

### Task 1.4 — Dùng lề mới ở mọi nơi

**Files:** `EpubReaderActivity.cpp` (614–615, 686, 734–735, 1775–1790, 2529), `TextSettingsActivity.cpp` (460–496), `TextSettingsPreview.cpp` (85–103), cùng mọi chỗ khác `grep -rn "screenMargin" src lib` tìm ra (XTC/TXT reader nếu có).

- [ ] Thay `SETTINGS.screenMargin` bằng `SETTINGS.marginH()` cho trái/phải và `SETTINGS.marginV()` cho trên/dưới. Đổi nguyên dòng, không bọc `#if` (vì `marginH/V` đã tự trả `screenMargin` khi không có cờ). Ghi số dòng thay đổi vào báo cáo.
- [ ] `TextSettingsActivity`: dưới cờ, hàng "ScreenMargin" tách thành 2 hàng mới, và hàng LineSpacing dùng bộ chọn %:
  - Trái/Phải ±5%
  - giữ phím ±25%
  - hoặc popup danh sách 100..200
  
  Chọn cách nào thì ghi vào báo cáo.
- [ ] Kiểm tra lại logic lề dưới có cộng chiều cao thanh trạng thái (1784–1790): lề trên/dưới là phần **thêm** vào ngoài thanh trạng thái.
- [ ] Commit `feat(dcna): apply H/V margins in reader, preview and settings`.

### Task 1.5 — Logic thước dòng (thuần, có test)

**Files:** tạo `lib/Epub/Epub/LineGuide.{h,cpp}`, test `test/dcna_line_guide/`.

**Interfaces:**
```cpp
namespace lineguide {
enum class Mode : uint8_t { Off = 0, Dots = 1, Dashes = 2 };
enum class Tone : uint8_t { Light = 0, Medium = 1 };
struct Config { Mode mode = Mode::Off; uint8_t offsetPx = 2; Tone tone = Tone::Light; };
void setConfig(const Config& c);           // reader sets before render; lib cannot read SETTINGS
const Config& config();
struct Span { int16_t x0; int16_t x1; int16_t y; bool valid; };
// firstX/lastX/lastW: absolute x of first word, last word, width of last word.
// baselineY: absolute baseline; descent: font descent (>=0); gapBelow: free px to next line's top.
Span computeSpan(int firstX, int lastX, int lastW, int baselineY, int descent, int gapBelow, uint8_t offsetPx);
// Calls plot(x, w) for each dot/dash in [x0, x1]: Dots = 1 px every 4 px (2 px wide if fontPx >= 28), Dashes = 3 px on, 3 px off.
template <typename F> void forEachMark(const Span& s, Mode m, int fontPx, F plot);
}
```

- [ ] **Test trước** (`LineGuideTest`):
  - `computeSpan(10, 200, 30, 100, 6, 20, 2)` → `x0=10, x1=230, y=108, valid`
  - offset lớn bị kẹp: `gapBelow=10`, `descent=6`, `offset=12` → `y ≤ 100+6+gapBelow/2`
  - dòng rỗng / `lastW<=0` → `valid=false`
  - `forEachMark(Dots)` trên đoạn `[0,15]` → plot tại x = 0, 4, 8, 12 (w=1); với `fontPx=30` thì w=2
  - `forEachMark(Dashes)` trên `[0,11]` → (0,3), (6,3); đoạn cuối bị cắt không vượt x1
  - `Mode::Off` → không gọi plot
- [ ] FAIL → code → PASS. Commit `test(dcna): line guide span and marks`.

### Task 1.6 — Vẽ thước dòng

**Files:** `lib/Epub/Epub/blocks/TextBlock.cpp` (cuối `render()`, móc ≤ 15 dòng), `EpubReaderActivity.cpp` (gọi `lineguide::setConfig` trước khi vẽ trang), `TextSettingsPreview.cpp`.

- [ ] Trong `TextBlock::render`, sau khi vẽ các từ: nếu `config().mode != Off` và `numWords > 0` thì:
  - lấy x từ đầu đến cuối dòng (`wordXpos(0)`, `wordXpos(n-1)` + độ rộng từ cuối, đo bằng `renderer.getTextAdvanceX`, có tính `tracking`);
  - lấy baseline theo `lineAscent` sẵn có;
  - tính `computeSpan`;
  - vẽ từng mark bằng `renderer.fillRectDither(x, y, w, 1, tone==Light ? Color::LightGray : Color::DarkGray)`.

  Xem `GHI-CHU-KY-THUAT.md` mục 3 về các lượt vẽ xám.
- [ ] Bỏ qua khi `renderer.isFontCacheScanning()` (giống chỗ ruby).
- [ ] Hướng RTL: dùng min/max của x để đoạn luôn đúng.
- [ ] Thêm 3 cài đặt vào `CrossPointSettings` + `SettingsList` (dưới cờ, khóa `dcnaGuideMode`, `dcnaGuideOffset`, `dcnaGuideTone`), mục "Thước dòng" trong cài đặt Chữ, kèm chuỗi EN/VI.
- [ ] Khẳng định **không** thêm trường vào `ReaderRenderSpec` (không làm mất cache).
- [ ] Đo thời gian vẽ trang (log `renderMs` hoặc thêm log tạm có cờ DEBUG) với thước dòng Tắt và Bật trên cùng trang. Ghi vào báo cáo; phải tăng ≤ 10%.
- [ ] Commit `feat(dcna): draw line guide under text lines`.

### Task 1.7 — Kiểm tra tổng và phát hành

- [ ] Chạy toàn bộ mục 5 của `QUY-TAC-CHUNG.md`. Ghi kích thước firmware trước/sau.
- [ ] Tự review 4 góc. Cập nhật `docs/dcna/HUONG_DAN.md` (mục mới "Cài đặt trang đọc").
- [ ] Thêm vào đầu `docs/dcna/CHANGELOG.md`:
  ```
  ## 0.2.0

  - Lề trái/phải và lề trên/dưới chỉnh riêng (0–80 px).
  - Giãn dòng theo phần trăm (100–200%).
  - Thước dòng: chấm/gạch dưới chân chữ, chỉnh được vị trí và độ đậm.
  - Tắt cập nhật OTA trên máy; cập nhật qua trang nạp web.
  ```
- [ ] Báo cáo. **Chờ "push"** rồi mới merge vào `m4p-custom` và đẩy lên.
