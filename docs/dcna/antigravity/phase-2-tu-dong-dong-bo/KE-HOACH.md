# Kế hoạch Phase 2 — Tự đồng bộ → dcna-v0.3.0

**Nhánh:** `dcna/phase-2` từ `origin/m4p-custom`.

---

### Task 2.1 — Khảo sát (không sửa code)

- [ ] Đọc và tóm tắt trong Implementation Plan:
  - `syncEngine::pull/push/localProgress` (`src/sync/SyncEngine.h`);
  - `KOReaderSyncActivity`: cách bật WiFi, `WiFi.setSleep(false)`, `WifiPowerSaveGuard`, `esp_wifi_stop()`, `smart sync` ở dòng 257–280;
  - `ProgressComparison.h` (`compareProgress`, các giá trị `Synchronized/LocalAhead/RemoteAhead/Unknown`);
  - `main.cpp` `joinWifiForSleep` (428) và `syncBookOnSleep`;
  - cơ chế "deferred reposition" trong `EpubReaderActivity` (grep `clearDeferredReposition`, `deferred`);
  - vòng đời `EpubReaderActivity::onEnter/onExit/loop` và render lock (`RenderLock`).
- [ ] Trả lời trong plan:
  1. Hàm nào join WiFi bằng thông tin đã lưu mà không hiện UI? Cần tách `joinWifiForSleep` thành hàm dùng chung không? Nếu có, đặt ở `src/dcna/` và đề xuất móc tối thiểu.
  2. Reader biết "lần mở đầu tiên của phiên" thế nào? (mở từ thư viện, từ Home, sau khi thức dậy, so với quay về từ footnote/cài đặt/màn đèn/sync thủ công)
  3. Heap trống (internal + PSRAM) lúc đang đọc là bao nhiêu? Đo bằng log có sẵn (grep `internal free/largest`).

### Task 2.2 — Logic quyết định (thuần, gtest trước)

**Files:** `src/dcna/AutoSyncPolicy.{h,cpp}`, test `test/dcna_auto_sync/`.

**Interfaces:**
```cpp
namespace dcna {
struct AutoSyncInputs {
  bool settingEnabled;      // "Tự đồng bộ khi mở sách"
  bool hasCredentials;      // KOREADER_STORE.hasCredentials()
  bool hasSavedWifi;        // WIFI_STORE has at least one network
  int batteryPercent;       // -1 = unknown
  bool alreadySyncedThisOpen;
};
enum class AutoSyncStart : uint8_t { Run, SkipDisabled, SkipNoAccount, SkipNoWifi, SkipLowBattery, SkipAlreadyDone };
AutoSyncStart shouldStart(const AutoSyncInputs& in);   // battery < 15 -> SkipLowBattery; unknown (-1) -> Run

enum class AutoSyncAction : uint8_t { None, JumpToRemote, PushLocal };
// comparison from compareProgress(); userMovedSinceOpen = user turned a page after the sync started.
AutoSyncAction decide(ProgressComparison comparison, bool userMovedSinceOpen);
}
```

- [ ] **Test trước:**
  - `shouldStart`: tắt → `SkipDisabled`; không có tài khoản → `SkipNoAccount`; không có WiFi → `SkipNoWifi`; pin 14 → `SkipLowBattery`; pin 15 → `Run`; pin -1 → `Run`; đã chạy → `SkipAlreadyDone`. Thứ tự ưu tiên: Disabled > NoAccount > NoWifi > AlreadyDone > LowBattery.
  - `decide(RemoteAhead, false)` → `JumpToRemote`; `decide(RemoteAhead, true)` → `None` (không giật trang khi người dùng đang đọc); `decide(LocalAhead, *)` → `PushLocal`; `decide(Synchronized, *)` → `None`; `decide(Unknown, *)` → `None`.
  - Không có trường hợp nào trả về hành động lùi trang (kiểm bằng vòng lặp qua mọi giá trị enum).
- [ ] FAIL → code → PASS. Commit `test(dcna): auto sync policy`.

### Task 2.3 — Cài đặt

**Files:** `lib/KOReaderSync/KOReaderCredentialStore.h` (móc: mặc định `syncOnSleep = true` dưới cờ), `src/CrossPointSettings.{h,cpp}` + `src/SettingsList.cpp` (thêm `dcnaAutoSyncOpen`, mặc định 1, cạnh mục `STR_SYNC_ON_SLEEP` ~ dòng 342), chuỗi `STR_DCNA_AUTO_SYNC_OPEN` = "Tự đồng bộ khi mở sách" / "Sync when opening a book", `STR_DCNA_SYNCED_FROM_SERVER` = "Đã đồng bộ từ Readest" / "Synced from server".

Lưu ý: chuỗi thông báo nên trung tính ("từ máy chủ") hay ghi "Readest"? Dùng "Readest" theo yêu cầu chủ dự án; nếu sau này đổi server thì sửa chuỗi.

- [ ] Kiểm tra: người dùng đã **tự tắt** Sync on Sleep trước đó (file `koreader.json` có giá trị false) thì giữ false. Mặc định mới chỉ áp cho file chưa có khóa.
- [ ] Commit `feat(dcna): auto sync settings and defaults`.

### Task 2.4 — Chạy nền khi mở sách

**Files:** `src/dcna/AutoSyncOnOpen.{h,cpp}` (mới), móc trong `EpubReaderActivity` (≤ 30 dòng): bắt đầu sau lần vẽ trang đầu, hủy khi `onExit`, áp kết quả trong `loop()`.

- [ ] Thiết kế (ghi trong plan trước khi code):
  - Một task FreeRTOS duy nhất cho mỗi lần mở sách. Stack theo đo đạc (TLS thường cần ≥ 8 KB); ưu tiên thấp hơn task UI. Nếu `xTaskCreate` thất bại thì bỏ qua im lặng.
  - Task làm theo thứ tự: join WiFi đã lưu (timeout tổng 10 s) → `syncEngine::pull(path, true)` → trả `Pull` về reader qua một cấu trúc có khóa (mutex hoặc atomic flag). Task **không** vẽ.
  - `loop()` của reader đọc kết quả. Gọi `compareProgress` với vị trí hiện tại → `dcna::decide(...)`:
    - `JumpToRemote` → dùng deferred reposition để nhảy, hiện toast 3 s.
    - `PushLocal` → task (hoặc lần chạy thứ 2) gọi `syncEngine::push`.
  - Xong hoặc hết giờ → tắt WiFi (`esp_wifi_stop` như `KOReaderSyncActivity`), giải phóng task.
  - Reader bị đóng (thoát sách, ngủ) khi task đang chạy → báo hủy, chờ task kết thúc tối đa 2 s, không rò bộ nhớ.
  - `prepareForSleep` vẫn ghi sách cho Sync on Sleep như cũ.
- [ ] Trong lúc sync, thanh trạng thái hiện ký hiệu nhỏ (ví dụ "⟳" nếu font có, hoặc "*"). Ghi lựa chọn vào báo cáo.
- [ ] Log (mức INFO, không có bí mật): bắt đầu, lý do bỏ qua, kết quả compare, hành động, thời gian, heap trống trước/sau.
- [ ] Commit `feat(dcna): background progress pull when a book opens`.

### Task 2.5 — Đo và kiểm tra

- [ ] Thêm log đo "mở sách → trang đầu hiện" (ms) có cờ, chạy với tính năng Tắt/Bật. Yêu cầu tăng ≤ 100 ms. Ghi vào báo cáo; nhờ chủ dự án chép log serial nếu cần.
- [ ] Chạy toàn bộ kiểm tra của `QUY-TAC-CHUNG.md` mục 5.
- [ ] CHANGELOG `## 0.3.0`:
  - Tự đồng bộ tiến độ khi mở sách và khi máy thức dậy (chỉ tiến tới, không lùi).
  - Đồng bộ khi vào chế độ ngủ bật sẵn.
- [ ] Cập nhật `docs/dcna/HUONG_DAN.md` mục Readest.
- [ ] Báo cáo; chờ "push".
