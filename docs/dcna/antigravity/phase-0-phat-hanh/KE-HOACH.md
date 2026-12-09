# Kế hoạch Phase 0 — Kiểm chứng build và phát hành dcna-v0.1.0

**Mục tiêu:** firmware `2.1.0-dcna.0.1.0` build được thật; trang nạp web chạy trên GitHub Pages; máy đã chuyển từ CrossPink sang CrossPoint; Readest tải sách và đồng bộ thủ công được.

**Nhánh:** `dcna/phase-0` từ `origin/m4p-custom`.

---

### Task 0.1 — Môi trường

- [ ] Làm theo `MOI-TRUONG.md` mục 1–4. Chủ dự án tự chạy lệnh cần quyền quản trị.
- [ ] Chạy mục 5. **Kỳ vọng:**
  - log có `DCNA build version: 2.1.0-dcna.0.0.1` và `[SUCCESS]`;
  - `ctest` báo 100% passed;
  - `pytest` báo `14 passed`;
  - `npm test` báo `pass 15`.
- [ ] Ghi vào báo cáo: phiên bản Python, PlatformIO, Node, cmake, clang-format; thời gian build lần đầu.

### Task 0.2 — Build thật và sửa lỗi build (nếu có)

- [ ] `DCNA_VERSION=0.1.0 pio run -e metalio_eink4_plus_custom -j1 2>&1 | tee build.log`
- [ ] Kiểm tra trong `build.log`:
  - `DCNA build version: 2.1.0-dcna.0.1.0`;
  - **không** có cảnh báo `"CROSSPOINT_VERSION" redefined`;
  - dòng `Flash:` có kích thước app < 6 553 600.
- [ ] Kiểm tra chuỗi phiên bản thật sự vào firmware:
  `strings .pio/build/metalio_eink4_plus_custom/firmware.bin | grep -c "2.1.0-dcna.0.1.0"` → kỳ vọng ≥ 1.
  `strings … | grep -c "2.1.0-metalio_eink4_plus"` → kỳ vọng **0** (định nghĩa cũ đã bị thay ở mọi file).
- [ ] Nếu bước trên thấy chuỗi cũ: tìm file nào còn dùng định nghĩa cũ (xem `GHI-CHU-KY-THUAT.md` mục 1) và sửa `scripts/dcna/dcna_version.py`. Viết test pytest trước cho trường hợp đó.
- [ ] `pio run -e metalio_eink4_plus` (env gốc) → `SUCCESS`.
- [ ] Kiểm tra `bootloader.bin` đúng chip:
  ```bash
  python3 -c "d=open('.pio/build/metalio_eink4_plus_custom/bootloader.bin','rb').read(16);print(hex(d[0]), int.from_bytes(d[12:14],'little'))"
  ```
  Kỳ vọng: `0xe9 32`.
- [ ] Commit các bản sửa (nếu có): `fix(dcna): …`.

### Task 0.3 — Thử bộ đóng gói và trang nạp cục bộ

- [ ] Đóng gói từ build thật:
  ```bash
  B=$(find ~/.platformio/packages -path '*tools/partitions/boot_app0.bin' | head -n1)
  python3 scripts/dcna/make_flash_bundle.py --build-dir .pio/build/metalio_eink4_plus_custom \
    --boot-app0 "$B" --version 0.1.0 --out /tmp/site/firmware/0.1.0
  ```
  Kỳ vọng: in ra manifest có 4 mục `full`, 2 mục `update`, không lỗi.
- [ ] Dựng site thử:
  ```bash
  (cd flasher && npm ci && npm run vendor)
  cp flasher/{index.html,style.css,app.js,core.js} /tmp/site/ && mkdir -p /tmp/site/vendor && cp flasher/vendor/esptool.js /tmp/site/vendor/
  python3 scripts/dcna/update_site_index.py --site-dir /tmp/site --entry-json '{"version":"0.1.0","tag":"dcna-v0.1.0","builtAt":"2026-01-01T00:00:00Z","notes":"test","manifest":"firmware/0.1.0/manifest.json"}'
  python3 -m http.server 8000 -d /tmp/site
  ```
- [ ] Chủ dự án mở `http://localhost:8000` bằng Chrome trên Windows. Kỳ vọng: thấy bản 0.1.0, 4 nút, không lỗi trong Console (F12).
- [ ] **Chưa nạp** ở bước này: chỉ kiểm tra giao diện.

### Task 0.4 — Phát hành (chỉ khi chủ dự án nói "push")

- [ ] Chủ dự án xác nhận đã bật **Actions** trên fork (tab Actions → enable).
- [ ] Merge `dcna/phase-0` vào `m4p-custom`, push `m4p-custom`.
  Nếu `m4p-custom` trên GitHub đã có các commit Giai đoạn 0 và phase này không sửa gì, workflow chỉ chạy khi `docs/dcna/CHANGELOG.md` thay đổi trong lần push. Khi đó thêm một dòng ghi chú vào mục `## 0.1.0` để kích hoạt.
- [ ] Theo dõi workflow `DCNA release (M4P custom)`:
  ```bash
  gh run list --workflow dcna-release.yml -L 3
  gh run watch <id>
  ```
  Kỳ vọng: job `build` và `publish` xanh; có Release `dcna-v0.1.0` với 2 file; nhánh `gh-pages` có `index.html` và `firmware/0.1.0/manifest.json`.
- [ ] Hướng dẫn chủ dự án bật **Settings → Pages → gh-pages / root**. Chờ đến khi `https://tuongsupra.github.io/crosspoint-reader/` mở được và hiện bản 0.1.0.
- [ ] Đối chiếu SHA-256: tải `firmware/0.1.0/manifest.json` từ trang và file `firmware.bin` trong Release, so `sha256sum`.
- [ ] Workflow lỗi: đọc log (`gh run view <id> --log-failed`), sửa theo TDD, commit, xin phép push lại. Workflow đã được thiết kế để chạy lại an toàn (bỏ qua chỉ khi cả tag lẫn gh-pages đều đã có phiên bản này).

### Task 0.5 — Nạp lần đầu và Readest (chủ dự án làm, agent hướng dẫn)

- [ ] Hướng dẫn từng bước theo `docs/dcna/HUONG_DAN.md` mục 1: sao lưu `.crosspoint` trên thẻ SD → **Sao lưu toàn bộ** → **Cài đầy đủ**.
- [ ] Ghi lại **chính xác** cách máy vào chế độ nạp:
  - tự nhận cổng khi đang chạy CrossPink?
  - phải giữ phím Xác nhận (BOOT)?
  - tên cổng hiện trong Chrome là gì?

  Cập nhật `HUONG_DAN.md` mục 1 bước 6 và `flasher/index.html` mục "2. Cắm máy vào máy tính" cho đúng thực tế. Commit `docs(dcna): confirm download mode steps`.
- [ ] Hướng dẫn mục 3 (Readest). Ghi nhận chỗ nào khác với hướng dẫn (tên menu thật trên máy) và sửa `HUONG_DAN.md`.
- [ ] Thu thập kết quả checklist `KIEM-TRA.md` từ chủ dự án.

### Task 0.6 — Báo cáo

- [ ] Báo cáo theo `MAU-BAO-CAO.md`. Ghi rõ kích thước firmware, thời gian build trên CI, những gì khác với kỳ vọng.
