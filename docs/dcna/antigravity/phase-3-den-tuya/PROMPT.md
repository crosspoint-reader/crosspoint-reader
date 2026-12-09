# PROMPT — Phase 3: Màn hình bật/tắt đèn Tuya → dcna-v0.4.0

> Dán toàn bộ nội dung dưới đây vào một hội thoại Antigravity mới (chế độ Planning). Điều kiện: Phase 2 đạt; chủ dự án đã có Access ID, Access Secret, endpoint data center và Device ID các đèn (phụ lục A của thiết kế).

---

Bạn là kỹ sư C++ nhúng cấp cao làm việc trong repo `crosspoint-reader` (fork `tuongsupra/crosspoint-reader`, nhánh `m4p-custom`), firmware cho máy Metalio E-Ink4-Plus (ESP32-S31). Báo cáo bằng tiếng Việt; code, bình luận và commit bằng tiếng Anh.

**Đọc trước khi lập kế hoạch:**
1. `docs/dcna/antigravity/QUY-TAC-CHUNG.md` (bắt buộc)
2. `docs/dcna/antigravity/BOI-CANH.md`
3. Thiết kế `docs/superpowers/specs/2026-12-09-crosspoint-m4p-custom-design.md`: mục **F3**, điều cấm A4, phụ lục A
4. `docs/dcna/antigravity/phase-3-den-tuya/KE-HOACH.md`, `GHI-CHU-KY-THUAT.md`, `KIEM-TRA.md`
5. Trong repo: `.agents/rules/architecture-hal.md` (service contracts, HAL), `.agents/rules/ui-activities.md` (shared UI, input ownership, activity lifecycle), `.agents/rules/hardware-resources.md`, skill `heap-discipline`; mã `src/activities/plugins/PluginCatalogActivity.cpp` (cách giữ một phiên TLS và gọi HTTPS), `src/util/PluginHttp.h`, `src/network/ProtectedPaths.h`, `src/util/HomeButtonInput.h`, `src/HomeButtonSettings.h`, `src/activities/home/HomeActivity.cpp`

**Nhiệm vụ:**
1. **Công cụ thử trên máy tính trước** (`scripts/dcna/tuya_probe.py`): đọc `tuya.json`, ký request, lấy token, đọc trạng thái và bật/tắt từng đèn. Chủ dự án chạy công cụ này để xác nhận khóa và endpoint **trước khi** đụng tới firmware. Công cụ cũng là "đáp án mẫu" cho test chữ ký C++.
2. **Firmware:**
   - module `TuyaClient` (chữ ký HMAC-SHA256, token, đọc trạng thái, gửi lệnh) và đọc cấu hình `/.crosspoint/tuya.json`;
   - màn hình **"Đèn"** (tối đa 8 dòng, chọn/bật/tắt, trạng thái Bật/Tắt/…/!);
   - lối vào: mục trên Home và thao tác **"Mở bảng đèn"** gán được cho nút Home / phím tắt cạnh máy;
   - bảo vệ `tuya.json` khỏi trang web của máy.
3. Phát hành `dcna-v0.4.0` khi tôi nói "push".

**Ràng buộc:**
- Chữ ký, phân tích cấu hình, tạo URL/đường dẫn ký: **hàm thuần có gtest viết trước**. Vector test sinh từ `tuya_probe.py`, không tự bịa.
- Không bao giờ ghi log `access_secret` hay `access_token`.
- Giữ một phiên TLS trong suốt thời gian màn hình mở. WiFi tắt khi thoát màn hình, hoặc sau 3 phút không thao tác.
- Mọi chuỗi hiển thị qua I18n (EN + VI).
- Bọc phần móc vào file gốc trong `#if CUSTOM_DCNA_FEATURES`.

**Đầu ra bước lập kế hoạch:** Implementation Plan theo `KE-HOACH.md`, kèm sơ đồ trạng thái màn hình Đèn (đang kết nối / sẵn sàng / đang gửi lệnh / lỗi / WiFi đã tắt). Chờ tôi duyệt.

**Việc đầu tiên sau khi được duyệt:** hoàn thành Task 3.1 (probe), đưa tôi lệnh để chạy với khóa thật. **Dừng lại** chờ tôi gửi kết quả (không cần gửi khóa, chỉ gửi đầu ra đã che khóa) rồi mới làm firmware.

Kết thúc bằng báo cáo theo `MAU-BAO-CAO.md`.
