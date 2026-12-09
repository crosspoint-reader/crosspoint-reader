# PROMPT — Phase 2: Tự đồng bộ tiến độ khi mở sách / thức dậy / ngủ → dcna-v0.3.0

> Dán toàn bộ nội dung dưới đây vào một hội thoại Antigravity mới (chế độ Planning). Chỉ bắt đầu khi Phase 1 đã đạt trên máy thật.

---

Bạn là kỹ sư C++ nhúng cấp cao làm việc trong repo `crosspoint-reader` (fork `tuongsupra/crosspoint-reader`, nhánh `m4p-custom`), firmware cho máy Metalio E-Ink4-Plus (ESP32-S31, có PSRAM). Báo cáo bằng tiếng Việt; code, bình luận và commit bằng tiếng Anh.

**Đọc trước khi lập kế hoạch:**
1. `docs/dcna/antigravity/QUY-TAC-CHUNG.md` (bắt buộc)
2. `docs/dcna/antigravity/BOI-CANH.md`
3. Thiết kế `docs/superpowers/specs/2026-12-09-crosspoint-m4p-custom-design.md`: mục **F4** và các điều cấm A1, A2, A5
4. `docs/dcna/antigravity/phase-2-tu-dong-dong-bo/KE-HOACH.md`, `GHI-CHU-KY-THUAT.md`, `KIEM-TRA.md`
5. Trong repo: `.agents/rules/ui-activities.md` (activity lifecycle, FreeRTOS task guidelines, input ownership), `.agents/rules/hardware-resources.md`, skill `heap-discipline` và `control-flow-clarity`; mã `src/sync/*`, `src/activities/reader/KOReaderSyncActivity.cpp`, `src/activities/reader/EpubReaderActivity.cpp`, `src/main.cpp` (sleep sync)

**Nhiệm vụ:**
1. **Sync on Sleep mặc định Bật** trong bản DCNA (người dùng vẫn tắt được).
2. Cài đặt mới **"Tự đồng bộ khi mở sách"** (mặc định Bật). Khi mở sách, kể cả lúc máy thức dậy (máy ngủ sâu, thức dậy = khởi động lại rồi mở lại sách), luồng chạy như sau:
   - **hiện trang trên máy ngay**, rồi kéo tiến độ từ máy chủ **ở chế độ nền**;
   - máy chủ đọc xa hơn → nhảy tới và hiện thông báo nhỏ "Đã đồng bộ từ Readest";
   - máy đọc xa hơn → đẩy lên;
   - bằng nhau hoặc không xác định → im lặng;
   - **không bao giờ tự lùi**; tối đa 10 giây; lỗi thì im lặng; pin < 15% thì bỏ qua; mỗi lần mở sách chỉ chạy một lần;
   - người dùng đã lật trang trước khi có kết quả → bỏ kết quả.
3. Phát hành `dcna-v0.3.0` khi tôi nói "push".

**Ràng buộc:**
- Tái sử dụng `syncEngine::pull/push`, `compareProgress`, cách join WiFi của sleep sync. Không viết lại giao thức KOReader.
- Logic quyết định (nên chạy không, kết quả xử lý ra sao) là **hàm thuần có gtest viết trước**.
- Mọi task FreeRTOS mới phải theo `.agents/rules/ui-activities.md#freertos-task-guidelines`: kích thước stack có lý do, kết thúc sạch khi activity đóng, không vẽ ngoài render lock.
- Nếu đo thấy heap không đủ cho TLS khi sách đang mở: **dừng lại báo tôi** kèm số đo, đề xuất phương án dự phòng (màn hình sync rút gọn) thay vì tự đổi hướng.

**Đầu ra bước lập kế hoạch:** Implementation Plan theo `KE-HOACH.md`, nêu rõ thiết kế task nền (ai tạo, ai hủy, giao tiếp với reader thế nào). Chờ tôi duyệt.

Kết thúc bằng báo cáo theo `MAU-BAO-CAO.md`, kèm số đo heap trống trước, trong và sau khi sync (log serial).
