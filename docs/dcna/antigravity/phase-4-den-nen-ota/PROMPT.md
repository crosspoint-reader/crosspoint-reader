# PROMPT — Phase 4: Kéo viền chỉnh đèn nền + Cập nhật OTA từ fork → dcna-v0.5.0

> Dán toàn bộ nội dung dưới đây vào một hội thoại Antigravity mới (chế độ Planning). Điều kiện: Phase 3 đã đạt trên máy thật.

---

Bạn là kỹ sư C++ nhúng cấp cao làm việc trong repo `crosspoint-reader` (fork `tuongsupra/crosspoint-reader`, nhánh `m4p-custom`), firmware cho máy Metalio E-Ink4-Plus (ESP32-S31, màn cảm ứng, đèn nền chỉnh được độ sáng và độ ấm). Báo cáo bằng tiếng Việt; code, bình luận và commit bằng tiếng Anh.

**Đọc trước khi lập kế hoạch:**
1. `docs/dcna/antigravity/QUY-TAC-CHUNG.md` (bắt buộc) và `BOI-CANH.md` (có mục **dung lượng còn trống rất ít**)
2. Thiết kế `docs/superpowers/specs/2026-12-09-crosspoint-m4p-custom-design.md`: mục **F7** và **F8**
3. `docs/dcna/antigravity/phase-4-den-nen-ota/KE-HOACH.md`, `GHI-CHU-KY-THUAT.md`, `KIEM-TRA.md`
4. Trong repo:
   - `.agents/rules/ui-activities.md` (input ownership, orientation, activity lifecycle);
   - `docs/contributing/touch-and-ui.md`;
   - `src/MappedInputManager.h`, `src/activities/reader/ReaderUtils.h`;
   - `lib/hal/HalFrontlight.h`, `src/activities/util/FrontlightPanelActivity.cpp`;
   - `src/network/OtaUpdater.{h,cpp}`, `src/activities/settings/OtaUpdateActivity.cpp`;
   - `scripts/dcna/make_flash_bundle.py`, `scripts/dcna/update_site_index.py`, `.github/workflows/dcna-release.yml`.

**Nhiệm vụ:**
1. **F7 — Kéo viền chỉnh đèn nền** (trong trình đọc sách):
   - kéo **lên/xuống ở viền trái** để chỉnh **độ sáng**, ở **viền phải** để chỉnh **độ ấm**. Có cài đặt đổi bên, hoặc tắt hẳn;
   - đèn đổi **ngay khi kéo**, có ô nhỏ hiện giá trị %; thả tay thì lưu;
   - **không** được làm lật trang, mở menu hay kích hoạt cử chỉ Back/Home ngoài ý muốn. Chạm nhẹ vào viền vẫn lật trang như cũ.
2. **F8 — Cập nhật OTA từ fork:**
   - thay phần "tắt OTA" của Phase 1 bằng OTA thật, lấy bản DCNA mới nhất từ `https://tuongsupra.github.io/crosspoint-reader/firmware/ota.json`;
   - kiểm tra phiên bản, kiểm tra SHA-256 khi tải, kiểm tra loại máy (board tag có sẵn);
   - **từ chối** OTA khi bản mới cần bootloader hoặc bảng phân vùng khác, và hướng người dùng sang **Cài đầy đủ** trên trang web;
   - workflow phát hành phải sinh `ota.json`.
3. Phát hành `dcna-v0.5.0` khi tôi nói "push". Sau đó thử OTA thật bằng cách phát hành tiếp `0.5.1` (chỉ sửa CHANGELOG) và cập nhật từ máy.

**Ràng buộc:**
- Logic cử chỉ (vùng viền, ngưỡng bắt đầu, quy đổi khoảng kéo ra %, khi nào nhường cho lật trang) và logic OTA (so phiên bản, đọc `ota.json`, quyết định được OTA hay phải Cài đầy đủ) là **hàm thuần có gtest viết trước**.
- Không tạo lại thanh trượt đèn nền mới: dùng `Frontlight.*` và các trường `SETTINGS.frontlight*` có sẵn, đồng bộ với bảng đèn `FrontlightPanelActivity`.
- Ghi đèn ra phần cứng có giới hạn tần suất; vẽ ô giá trị bằng làm mới một phần, tối đa khoảng 4 lần/giây.
- OTA: bắt buộc pin ≥ 30% (hoặc đang sạc); tải lỗi giữa chừng thì máy vẫn chạy bản cũ (`esp_ota_abort`); không ghi log URL có token (ở đây không có token) hay dữ liệu nhạy cảm.
- **Dung lượng:** báo kích thước firmware trước và sau. Nếu còn dưới 32 KB trống thì dừng và báo tôi (xem `BOI-CANH.md`).

**Đầu ra bước lập kế hoạch:** Implementation Plan theo `KE-HOACH.md`, gồm:
- sơ đồ trạng thái của cử chỉ kéo viền (chờ / có thể là kéo / đang kéo / kết thúc);
- sơ đồ luồng OTA (kiểm tra → so sánh → tải → xác minh → khởi động lại);
- danh sách file gốc bị sửa và số dòng.

Chờ tôi duyệt.

Kết thúc bằng báo cáo theo `MAU-BAO-CAO.md`.
