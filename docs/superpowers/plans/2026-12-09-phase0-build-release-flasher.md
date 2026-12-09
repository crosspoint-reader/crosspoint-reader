# Giai đoạn 0 — Build, phát hành và trang nạp web: Kế hoạch triển khai

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Từ repo `tuongsupra/crosspoint-reader`, đẩy một tag là có bản firmware CrossPoint M4P build sẵn trên GitHub Releases, kèm trang web (GitHub Pages) để sao lưu, cài đầy đủ, cập nhật và khôi phục firmware qua USB.

**Architecture:**
- Môi trường PlatformIO mới `metalio_eink4_plus_custom` kế thừa `metalio_eink4_plus`. Giai đoạn 0 chưa có tính năng mới, chỉ có cờ và hậu tố phiên bản.
- Một script Python gom các file build thành "bộ nạp" có `manifest.json` (offset + SHA-256).
- Workflow GitHub Actions `dcna-release.yml` build, tạo Release và đẩy trang nạp cùng file firmware lên nhánh `gh-pages`. File phải nằm chung origin với trang, vì asset của Release không có CORS.
- Trang nạp là HTML/JS tĩnh dùng `esptool-js` 0.7.1 qua Web Serial. Phần logic thuần nằm trong module riêng để test bằng `node --test`.

**Tech Stack:** PlatformIO (pioarduino 61.04.00-RC1, core 6.2.0), Python 3.13 + pytest, GitHub Actions, HTML/CSS/JS thuần (ES modules), esptool-js 0.7.1 (jsDelivr), Node 20 `node:test`.

**Spec:** [Thiết kế firmware CrossPoint tùy biến cho Metalio eInk 4 Plus](https://claude.ai/artifact/CHZsWexjfCCMmS5mC4AVzn). Bản markdown gốc: `docs/superpowers/specs/2026-12-09-crosspoint-m4p-custom-design.md`. Phạm vi: mục F5, F6, Giai đoạn 0 của bảng Lộ trình, ràng buộc C1/C2.

## Global Constraints

- Repo `tuongsupra/crosspoint-reader`, nhánh làm việc `m4p-custom` tách từ `feat-metalio-eink4plus` (`82b59e2`).
- Chip ESP32-S31, `IMAGE_CHIP_ID = 32`, flash 16 MB.
- Offset ghi flash:

  | File | Offset |
  |---|---|
  | bootloader | `0x2000` |
  | partitions | `0x8000` |
  | boot_app0 / otadata | `0xe000` |
  | app | `0x10000` |

- Ảnh app phải ≤ `0x640000` byte (6 553 600). Vượt quá thì build phát hành **thất bại**.
- Bootloader phải build bằng cùng ESP-IDF với app (freeink-sdk `metalio-eink4-plus-support.md`). Vì vậy **chỉ** bộ "Cài đầy đủ" mới ghi bootloader, và chế độ "Cập nhật" phải cảnh báo nếu bản đang chạy khác dòng ESP-IDF (xem Review Focus 4).
- Tag phát hành dạng `dcna-vMAJOR.MINOR.PATCH`; Giai đoạn 0 là `dcna-v0.1.0`. **Workflow tự tạo tag**: tech lead chỉ đẩy được file qua GitHub API (không có `git push` hay tạo tag từ máy build), nên phát hành được kích hoạt bằng một commit lên `m4p-custom` có sửa `docs/dcna/CHANGELOG.md`; version lấy từ tiêu đề `## X.Y.Z` đầu tiên trong file. Chuỗi phiên bản firmware: `${crosspoint.version}-dcna.<MAJOR.MINOR.PATCH>`.
- Không sửa `release.yml`, `release_candidate.yml`, `ci.yml` của upstream. Release do `GITHUB_TOKEN` tạo không kích hoạt workflow khác, và `ci.yml` chỉ chạy trên `develop`.
- Toàn bộ chữ trên trang nạp bằng **tiếng Việt**.
- Trang nạp chỉ hỗ trợ Chrome/Edge trên máy tính (cần Web Serial). Trình duyệt khác thì báo rõ, không treo.
- Không bao giờ ghi flash khi chip đọc được khác `ESP32-S31`.

## Review Focus

1. **Rút cáp hoặc máy ngủ giữa lúc nạp hay sao lưu**: người dùng mong được báo lỗi rõ và biết cách làm lại. Không được báo "thành công" khi chưa ghi xong. → test trong Task 4 (`runPlan` ném lỗi thì trạng thái là `failed`).
2. **File tải về hỏng hoặc thiếu** (mạng chập chờn, gh-pages đang cập nhật): mong trang **từ chối ghi** vì SHA-256 không khớp. → test trong Task 4.
3. **Chọn nhầm file khôi phục** (file không phải 16 MB, hoặc là file `.bin` app lẻ): mong trang từ chối trước khi xóa flash. → test trong Task 4.
4. **Chọn "Cập nhật" khi máy vẫn đang chạy CrossPink**: bootloader khác IDF nên máy có thể không lên hoặc chạy cực chậm. Mong trang chặn, hoặc ít nhất cảnh báo và gợi ý "Cài đầy đủ". → Task 4: đọc bảng phân vùng ở `0x8000`; nếu khác `partitions.bin` của bản phát hành thì chặn "Cập nhật".
5. **Phiên bản quá lớn** (app > 6,25 MB sau này khi thêm tính năng): mong build phát hành đỏ ngay, không ra bản lỗi. → test trong Task 2.

---

### Task 1: Môi trường build `metalio_eink4_plus_custom`

**Files:**
- Modify: `platformio.ini` (thêm khối mới ngay sau `[env:metalio_eink4_plus]`, khoảng dòng 535)
- Create: `docs/dcna/README.md` (giải thích fork, cách build, cách phát hành; tiếng Việt)

**Interfaces:**
- Produces: env `metalio_eink4_plus_custom`. Sau khi build, `.pio/build/metalio_eink4_plus_custom/` có `firmware.bin`, `bootloader.bin`, `partitions.bin`. Macro `CUSTOM_DCNA_FEATURES=1`. `CROSSPOINT_VERSION` = `"${crosspoint.version}-dcna.${sysenv.DCNA_VERSION}"`; thiếu biến môi trường thì dùng `0.0.0-dev`.

- [ ] **Step 1:** Thêm `[env:metalio_eink4_plus_custom]` với `extends = env:metalio_eink4_plus`.
  - `build_flags = ${env:metalio_eink4_plus.build_flags} -DCUSTOM_DCNA_FEATURES=1`.
  - Thay định nghĩa `CROSSPOINT_VERSION` như trong Interfaces. Gỡ định nghĩa cũ bằng `build_unflags` hoặc định nghĩa lại sau cờ cũ; chọn cách mà compiler không báo redefinition warning.
  - Giữ `USB_PRODUCT` gốc.
- [ ] **Step 2:** Build cục bộ.
  - Chạy: `DCNA_VERSION=0.1.0 pio run -e metalio_eink4_plus_custom`
  - Kỳ vọng: `SUCCESS`. Ba file `firmware.bin`, `bootloader.bin`, `partitions.bin` tồn tại. Log có `Flash: [...]` và kích thước app < 6 553 600.
  - Môi trường cloud không chạy nổi toolchain RC thì ghi lại lỗi rồi để Task 3 build trên GitHub Actions. Ghi kết quả vào `docs/dcna/README.md`.
- [ ] **Step 3:** Xác nhận `bootloader.bin` đúng chip.
  - Chạy: `python3 -c "d=open('.pio/build/metalio_eink4_plus_custom/bootloader.bin','rb').read(16);print(d[0]==0xe9, int.from_bytes(d[12:14],'little'))"`
  - Kỳ vọng: `True 32`.
- [ ] **Step 4:** Tìm `boot_app0.bin` trong gói framework:
  - Chạy: `find ~/.platformio/packages -path '*partitions/boot_app0.bin' | head -1`
  - Ghi đường dẫn tương đối vào `docs/dcna/README.md`.
- [ ] **Step 5:** Commit: `build(dcna): add metalio_eink4_plus_custom env`.

### Task 2: Script gom bộ nạp `make_flash_bundle.py`

**Files:**
- Create: `scripts/dcna/make_flash_bundle.py`
- Test: `test/dcna/test_make_flash_bundle.py` (pytest, không cần PlatformIO)

**Interfaces:**
- Consumes: thư mục build của Task 1, đường dẫn `boot_app0.bin`.
- Produces:
  - CLI `python3 scripts/dcna/make_flash_bundle.py --build-dir DIR --boot-app0 FILE --version X.Y.Z --out OUTDIR`
  - Hàm `build_bundle(build_dir: Path, boot_app0: Path, version: str, out_dir: Path) -> dict` (trả về chính manifest)
  - Ghi ra `OUTDIR/{bootloader.bin, partitions.bin, boot_app0.bin, firmware.bin, manifest.json}`.

  Dạng `manifest.json`:
  ```json
  {
    "version": "0.1.0",
    "chip": "ESP32-S31",
    "chipId": 32,
    "flashSize": 16777216,
    "builtAt": "2026-12-09T05:00:00Z",
    "full":   [{"file":"bootloader.bin","offset":8192,"size":N,"sha256":"..."},
               {"file":"partitions.bin","offset":32768,"size":N,"sha256":"..."},
               {"file":"boot_app0.bin","offset":57344,"size":N,"sha256":"..."},
               {"file":"firmware.bin","offset":65536,"size":N,"sha256":"..."}],
    "update": [{"file":"boot_app0.bin","offset":57344,"size":N,"sha256":"..."},
               {"file":"firmware.bin","offset":65536,"size":N,"sha256":"..."}]
  }
  ```

- [ ] **Step 1: Viết test lỗi trước**
  ```python
  def test_manifest_offsets_and_hashes(tmp_path):  # tạo 3 file giả: bootloader (byte0=0xE9, chip id 32), partitions, firmware 1000 byte
      m = build_bundle(build_dir, boot_app0, "0.1.0", out)
      assert [e["offset"] for e in m["full"]] == [0x2000, 0x8000, 0xE000, 0x10000]
      assert [e["file"] for e in m["update"]] == ["boot_app0.bin", "firmware.bin"]
      assert m["full"][3]["sha256"] == hashlib.sha256(fw_bytes).hexdigest()
      assert json.loads((out/"manifest.json").read_text()) == m

  def test_rejects_oversized_app(tmp_path):   # firmware 6_553_601 byte
      with pytest.raises(SystemExit, match="vượt 0x640000"): build_bundle(...)

  def test_rejects_wrong_chip_bootloader(tmp_path):  # byte 12-13 = 9 (ESP32-S3)
      with pytest.raises(SystemExit, match="ESP32-S31"): build_bundle(...)

  def test_rejects_bad_version():
      with pytest.raises(SystemExit): build_bundle(..., version="v0.1", ...)
  ```
- [ ] **Step 2:** Chạy `python3 -m pytest test/dcna -q`. Kỳ vọng: FAIL (`ModuleNotFoundError`).
- [ ] **Step 3:** Viết `build_bundle`.
  - Version phải khớp `^\d+\.\d+\.\d+$`.
  - Kiểm tra magic `0xE9` và chip id 32 ở cả bootloader lẫn firmware.
  - Kiểm tra giới hạn kích thước app.
  - Copy các file, tính SHA-256, ghi manifest với `indent=2`.
  - Lỗi thì `sys.exit("…")` bằng tiếng Việt.
- [ ] **Step 4:** Chạy `python3 -m pytest test/dcna -q`. Kỳ vọng: `4 passed`.
- [ ] **Step 5:** Commit: `build(dcna): flash bundle script with manifest and size guard`.

### Task 3: Workflow phát hành `dcna-release.yml`

**Files:**
- Create: `.github/workflows/dcna-release.yml`
- Create: `scripts/dcna/update_site_index.py` + test `test/dcna/test_update_site_index.py`

**Interfaces:**
- Consumes: env của Task 1, `build_bundle` CLI của Task 2, thư mục `flasher/` của Task 4.
- Produces:
  - Release `dcna-vX.Y.Z` có asset `crosspoint-dcna-X.Y.Z-m4p-full.zip` (đủ 5 file) và `crosspoint-dcna-X.Y.Z-m4p-firmware.bin`.
  - Nhánh `gh-pages` gồm:
    - nội dung `flasher/`;
    - `firmware/X.Y.Z/*` (bộ nạp);
    - `firmware/index.json` = `{"releases":[{"version","tag","builtAt","notes","manifest":"firmware/X.Y.Z/manifest.json"}]}`, mới nhất đứng đầu, **giữ tối đa 5 bản** (bản cũ hơn bị xóa khỏi gh-pages, vẫn còn trên Releases).
  - Hàm `update_index(index: dict, entry: dict, keep: int = 5) -> tuple[dict, list[str]]` trả về index mới và danh sách version bị loại.

- [ ] **Step 1: Test lỗi trước** cho `update_index`:
  ```python
  def test_newest_first_and_keep_five():
      idx = {"releases":[{"version":f"0.0.{i}"} for i in range(5,0,-1)]}
      new, dropped = update_index(idx, {"version":"0.1.0"})
      assert [r["version"] for r in new["releases"]][:2] == ["0.1.0","0.0.5"]
      assert len(new["releases"]) == 5 and dropped == ["0.0.1"]

  def test_republish_same_version_replaces_not_duplicates():
      new, _ = update_index({"releases":[{"version":"0.1.0","notes":"a"}]}, {"version":"0.1.0","notes":"b"})
      assert new["releases"] == [{"version":"0.1.0","notes":"b"}]
  ```
- [ ] **Step 2:** `python3 -m pytest test/dcna -q`. Kỳ vọng: FAIL. Viết `update_index` cùng CLI (`--index`, `--entry-json`, `--site-dir`; CLI xóa thư mục `firmware/<dropped>`). Chạy lại. Kỳ vọng: PASS.
- [ ] **Step 3:** Viết workflow.
  - Trigger: `push` lên nhánh `m4p-custom` với `paths: ['docs/dcna/CHANGELOG.md']`, và `workflow_dispatch`.
  - Bước đầu: đọc version từ `## X.Y.Z` đầu tiên của CHANGELOG. Tag `dcna-vX.Y.Z` đã có thì dừng job, không báo lỗi (tránh phát hành trùng).
  - Job `build`:
    - checkout có `submodules: recursive`;
    - cài Python 3.13, uv, PlatformIO 6.2.0 và các gói pin, **chép y nguyên khối "Install PlatformIO Core" và "Pin pioarduino core inside the platform penv" từ `ci.yml`**, đổi env thành `metalio_eink4_plus_custom`;
    - cache `~/.platformio` với key `pio-dcna-${{ hashFiles('platformio.ini') }}`;
    - `DCNA_VERSION=<ver> pio run -e metalio_eink4_plus_custom -j1`;
    - lấy `boot_app0.bin` theo đường dẫn ghi ở Task 1 Step 4;
    - `make_flash_bundle.py` → `dist/`;
    - `python3 -m pytest test/dcna -q`.
  - Job `publish` (`permissions: contents: write`):
    - tạo tag và Release bằng `gh release create dcna-vX.Y.Z --target <sha>` với notes lấy từ `docs/dcna/CHANGELOG.md` (mục của version);
    - checkout `gh-pages` (chưa có thì tạo nhánh orphan);
    - chép `flasher/*`, `dist/*` → `firmware/<ver>/`;
    - chạy `update_site_index.py`;
    - commit `site: dcna-v<ver>`, push.
- [ ] **Step 4:** Tạo `docs/dcna/CHANGELOG.md` với mục `## 0.1.0`: "Bản CrossPoint M4P nguyên gốc (nhánh feat-metalio-eink4plus @ 82b59e2), chưa có tính năng riêng."
- [ ] **Step 5:** Kiểm tra cú pháp: `python3 -c "import yaml,sys;yaml.safe_load(open('.github/workflows/dcna-release.yml'))"` không lỗi; `actionlint` nếu có.
- [ ] **Step 6:** Commit: `ci(dcna): release workflow publishing bundle and flasher site`.

### Task 4: Trang nạp web `flasher/`

**Files:**
- Create: `flasher/index.html`, `flasher/style.css`, `flasher/app.js` (UI và kết nối esptool-js), `flasher/core.js` (logic thuần, không chạm DOM hay Serial)
- Test: `flasher/core.test.mjs` (chạy `node --test flasher/`)

**Interfaces:**
- Consumes: `firmware/index.json` và `manifest.json` (Task 3).
- Produces (từ `core.js`):
  - `assertChip(chipName: string): void`: ném `Error("Thiết bị không phải ESP32-S31 (đọc được: …). Không ghi gì.")` nếu khác `"ESP32-S31"`.
  - `buildPlan(manifest, mode: "full"|"update"): {eraseAll: boolean, writes: {file, offset, size, sha256}[]}`. `full` → `eraseAll: true`.
  - `verifyBytes(bytes: Uint8Array, expectedSha256: string): Promise<void>`: dùng `crypto.subtle`; lệch thì ném `Error("File tải về bị hỏng (SHA-256 không khớp). Tải lại trang và thử lại.")`.
  - `checkRestoreFile(size: number, flashSize: number): void`: khác `flashSize` thì ném `Error("File sao lưu phải đúng 16 MB…")`.
  - `canUpdate(devicePartitionTable: Uint8Array, releasePartitionTable: Uint8Array): boolean`: so 3072 byte đầu.
  - `async runPlan(plan, io): Promise<"done">`. `io` là `{erase(), write(bytes, offset, onProgress), fetchFile(name)}`. Mọi lỗi được bọc thành `Error` có message tiếng Việt và trạng thái `failed`.

- [ ] **Step 1: Test lỗi trước** (`node:test` + `assert/strict`), dùng manifest mẫu như Task 2:
  - `assertChip("ESP32-S3")` ném; `assertChip("ESP32-S31")` không ném.
  - `buildPlan(m,"full")` → `eraseAll === true`, offsets `[0x2000,0x8000,0xE000,0x10000]`; `buildPlan(m,"update")` → `eraseAll === false`, offsets `[0xE000,0x10000]`.
  - `verifyBytes(new Uint8Array([1,2,3]), "<sha của 1,2,3>")` resolve; sai hash thì reject với message có "SHA-256".
  - `checkRestoreFile(16777216, 16777216)` ok; `checkRestoreFile(1048576, 16777216)` ném.
  - `canUpdate(a, aCopy) === true`; `canUpdate(a, b) === false`.
  - `runPlan` với `io.write` ném ở lần ghi thứ 2 → reject, và `io.erase` chỉ được gọi khi `eraseAll`.
  - `runPlan` khi `fetchFile` trả bytes sai hash → reject **trước** khi gọi `io.erase`. Tức là tải và kiểm tra hết file rồi mới xóa (Review Focus 2).
- [ ] **Step 2:** `node --test flasher/`. Kỳ vọng: FAIL. Viết `core.js`. Chạy lại. Kỳ vọng: tất cả PASS.
- [ ] **Step 3:** Viết `index.html` + `app.js`. Import `esptool-js` từ `https://cdn.jsdelivr.net/npm/esptool-js@0.7.1/+esm`. Màn hình gồm:
  1. Kiểm tra `"serial" in navigator`; không có thì chỉ hiện khung: "Trình duyệt này không hỗ trợ nạp qua USB. Hãy dùng Chrome hoặc Edge trên máy tính."
  2. Danh sách bản từ `firmware/index.json`: version, ngày, ghi chú; chọn mặc định bản mới nhất.
  3. Bốn nút hành động:
     - **Sao lưu toàn bộ**: `readFlash(0, 16 MB)` → tải về `backup-m4p-YYYYMMDD-HHmm.bin`.
     - **Cài đầy đủ**: hộp xác nhận: "Sẽ xóa toàn bộ bộ nhớ trong của máy (cài đặt, WiFi). Sách trên thẻ SD giữ nguyên. Bạn đã sao lưu chưa?"
     - **Cập nhật**: chặn nếu `canUpdate` sai, với thông báo "Máy đang chạy firmware khác (ví dụ CrossPink). Hãy dùng Cài đầy đủ."
     - **Khôi phục từ file sao lưu**: `checkRestoreFile` → `eraseAll` → ghi file ở offset 0.
  4. Thanh tiến trình %, nhật ký thu gọn được.
  5. Màn kết quả rõ ràng (Thành công / Thất bại + bước làm lại).
  6. Hướng dẫn vào chế độ nạp: cắm USB-C, bấm Kết nối; không thấy cổng thì giữ phím xác nhận (BOOT, GPIO61) trong lúc cắm cáp. Thợ build xác nhận trên tài liệu SDK hoặc máy thật và cập nhật câu chữ.

  Baudrate `921600`. Sau khi ghi xong thì `hardReset()`.
- [ ] **Step 4:** Kiểm thử thủ công cục bộ (`python3 -m http.server -d site`, dựng `site/` = `flasher/` + `firmware/0.1.0/` giả). Không có máy thì kiểm tra:
  - trang tải được, danh sách bản hiện đúng;
  - mở bằng Firefox ra thông báo không hỗ trợ;
  - console không có lỗi.

  Chụp màn hình bằng Playwright, lưu `docs/dcna/flasher.png`.
- [ ] **Step 5:** Commit: `feat(dcna): web flasher with backup, full install, update, restore`.

### Task 5: Hướng dẫn người dùng và phát hành `dcna-v0.1.0`

**Files:**
- Create: `docs/dcna/HUONG_DAN.md`. Nội dung: bật GitHub Pages; nạp lần đầu (sao lưu → cài đầy đủ); xóa hoặc đổi tên `/.crosspoint` cũ trên thẻ SD (rủi ro R3); cài và đăng nhập plugin Readest (spec F5, bước 1–5); checklist nghiệm thu Giai đoạn 0.
- Modify: `README.md` gốc chỉ thêm 1 dòng trỏ tới `docs/dcna/HUONG_DAN.md` ở đầu file (móc nhỏ, dễ merge).

- [ ] **Step 1:** Viết `HUONG_DAN.md`. Checklist nghiệm thu lấy nguyên từ spec (Giai đoạn 0 + F5 + F6):
  - [ ] máy khởi động;
  - [ ] đọc 1 EPUB;
  - [ ] WiFi kết nối được;
  - [ ] Readest tải sách và sync thủ công OK;
  - [ ] sao lưu ra file 16 MB;
  - [ ] cài đầy đủ từ CrossPink OK;
  - [ ] cập nhật giữ nguyên cài đặt (thử ở Giai đoạn 1);
  - [ ] cắm nhầm chip khác thì bị từ chối (nếu có thiết bị để thử).
- [ ] **Step 2:** Đẩy các commit lên `m4p-custom` qua GitHub API (commit cuối có `docs/dcna/CHANGELOG.md` mục `## 0.1.0`). Người dùng bật GitHub Pages (Settings → Pages → nhánh `gh-pages`) sau lần chạy đầu.
  - Kỳ vọng: workflow `dcna-release` xanh;
  - Release có 2 asset;
  - `gh-pages` có `index.html` và `firmware/0.1.0/manifest.json`;
  - `https://tuongsupra.github.io/crosspoint-reader/` mở được trang nạp, hiện bản 0.1.0.
- [ ] **Step 3:** Mở trang Pages, tải `firmware/0.1.0/manifest.json` và đối chiếu SHA-256 với file Release (`sha256sum`).
- [ ] **Step 4:** Commit tài liệu: `docs(dcna): user guide and phase 0 acceptance checklist`.
