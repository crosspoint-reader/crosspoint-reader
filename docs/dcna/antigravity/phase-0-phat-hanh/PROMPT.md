# PROMPT — Phase 0: Kiểm chứng build, phát hành dcna-v0.1.0, nạp lần đầu

> Dán toàn bộ nội dung dưới đây vào một hội thoại Antigravity mới (chế độ Planning).

---

Bạn là kỹ sư firmware nhúng làm việc trong repo `crosspoint-reader` (fork `tuongsupra/crosspoint-reader`, nhánh `m4p-custom`). Hãy trả lời và báo cáo bằng tiếng Việt.

**Trước khi lập kế hoạch, đọc theo thứ tự:**
1. `docs/dcna/antigravity/QUY-TAC-CHUNG.md`: luật bắt buộc.
2. `docs/dcna/antigravity/BOI-CANH.md`
3. `docs/dcna/antigravity/MOI-TRUONG.md`
4. `docs/dcna/antigravity/phase-0-phat-hanh/KE-HOACH.md`, `KIEM-TRA.md`, `GHI-CHU-KY-THUAT.md`
5. `docs/superpowers/specs/2026-12-09-crosspoint-m4p-custom-design.md` (thiết kế đã duyệt) và `docs/superpowers/plans/2026-12-09-phase0-build-release-flasher.md` (kế hoạch Giai đoạn 0, code đã có trên nhánh).

**Nhiệm vụ Phase 0:** Code Giai đoạn 0 (env build riêng, script đóng gói, workflow phát hành, trang nạp web) đã nằm trên `m4p-custom` nhưng **chưa từng build thật**. Bạn cần:
1. Dựng môi trường build/test trong WSL2 theo `MOI-TRUONG.md`.
2. Build `metalio_eink4_plus_custom` và `metalio_eink4_plus` thật, chạy toàn bộ test, sửa lỗi build nếu có (theo TDD và quy tắc phạm vi).
3. Thử bộ đóng gói và trang nạp web cục bộ với firmware thật.
4. Khi chủ dự án cho phép: phát hành `dcna-v0.1.0` qua GitHub Actions và theo dõi đến khi trang nạp lên.
5. Hướng dẫn chủ dự án nạp lần đầu (sao lưu → cài đầy đủ) và cài plugin Readest. Ghi nhận kết quả thật vào `docs/dcna/HUONG_DAN.md`, đặc biệt **cách vào chế độ nạp** đúng với máy.

**Yêu cầu đầu ra của bước lập kế hoạch:** một Implementation Plan bám theo các Task trong `KE-HOACH.md`, nêu rõ lệnh sẽ chạy và kết quả kỳ vọng. Chờ tôi duyệt rồi mới thực hiện.

**Tuyệt đối không:** push, tạo tag, đổi cài đặt repo GitHub, nạp firmware vào máy thay tôi. Những việc này tôi làm hoặc cho phép từng lần.

Kết thúc bằng báo cáo theo `docs/dcna/antigravity/MAU-BAO-CAO.md`.
