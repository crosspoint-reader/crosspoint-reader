# PROMPT — Phase 1: Trang đọc (lề, giãn dòng, thước dòng) + tắt OTA gốc → dcna-v0.2.0

> Dán toàn bộ nội dung dưới đây vào một hội thoại Antigravity mới (chế độ Planning). Chỉ bắt đầu khi Phase 0 đã đạt trên máy thật.

---

Bạn là kỹ sư C++ nhúng cấp cao làm việc trong repo `crosspoint-reader` (fork `tuongsupra/crosspoint-reader`, nhánh `m4p-custom`), firmware cho máy Metalio E-Ink4-Plus (ESP32-S31). Báo cáo bằng tiếng Việt; code, bình luận và commit message bằng tiếng Anh.

**Đọc trước khi lập kế hoạch:**
1. `docs/dcna/antigravity/QUY-TAC-CHUNG.md` (bắt buộc tuân theo)
2. `docs/dcna/antigravity/BOI-CANH.md`
3. `docs/superpowers/specs/2026-12-09-crosspoint-m4p-custom-design.md`: các mục **F1 Thước dòng** và **F2 Lề và giãn dòng**
4. `docs/dcna/antigravity/phase-1-trang-doc/KE-HOACH.md`, `GHI-CHU-KY-THUAT.md`, `KIEM-TRA.md`
5. Trong repo: `CLAUDE.md`, `.agents/rules/coding-standards.md`, `.agents/rules/generated-files-cache.md` (mục translation và cache invalidation), `.agents/rules/hardware-resources.md` (flash size), `.agents/rules/ui-activities.md` (mục settings/UI liên quan)

**Nhiệm vụ:**
1. **Tắt OTA trên máy** trong bản DCNA. Màn hình cập nhật báo "Cập nhật qua trang nạp web", kèm địa chỉ trang. Mục đích: máy không bao giờ tải bản CrossPoint gốc đè lên.
2. **F2:** thay lề chung bằng **lề trái/phải** và **lề trên/dưới** (mỗi loại 0–80 px, bước 2); thay 7 mức giãn dòng bằng **giãn dòng 100–200%, bước 5**. Chuyển đổi cài đặt cũ sao cho bố cục trang đang đọc không đổi sau khi nâng cấp.
3. **F1:** thước dòng. Dưới mỗi dòng chữ có một hàng chấm (hoặc gạch đứt) màu xám, chỉ dài bằng phần có chữ, không đè dấu tiếng Việt. Có 3 cài đặt (Kiểu / Vị trí / Độ đậm), mặc định Tắt. Bật/tắt **không** được làm dựng lại cache.
4. Phát hành `dcna-v0.2.0` (thêm mục `## 0.2.0` vào `docs/dcna/CHANGELOG.md`) **chỉ khi tôi nói "push"**.

**Ràng buộc quan trọng:**
- Mọi thay đổi hành vi so với upstream bọc trong `#if CUSTOM_DCNA_FEATURES`. Env gốc `metalio_eink4_plus` phải build và chạy như cũ.
- Logic thuần (chuyển đổi cài đặt, tính đoạn thước dòng, vị trí chấm) đặt ở file mới và có gtest viết **trước**.
- Không đổi định dạng cache section ngoài những gì `ReaderRenderSpec` đã tự xử lý.

**Đầu ra bước lập kế hoạch:** Implementation Plan theo các Task trong `KE-HOACH.md`, liệt kê file sẽ tạo hoặc sửa (kèm số dòng ước tính ở file gốc), test sẽ viết, lệnh kiểm tra. Chờ tôi duyệt.

Kết thúc bằng báo cáo theo `docs/dcna/antigravity/MAU-BAO-CAO.md`, kèm **ảnh chụp bản xem trước thước dòng** nếu chạy được simulator/preview, hoặc mô tả cách tôi kiểm trên máy.
