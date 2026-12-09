# PROMPT — Phase 5: Hoàn thiện, cập nhật CrossPoint mới nhất → dcna-v1.0.0

> Dán toàn bộ nội dung dưới đây vào một hội thoại Antigravity mới (chế độ Planning). Điều kiện: Phase 4 đạt trên máy thật.

---

Bạn là kỹ sư C++ nhúng cấp cao làm việc trong repo `crosspoint-reader` (fork `tuongsupra/crosspoint-reader`, nhánh `m4p-custom`), firmware cho máy Metalio E-Ink4-Plus (ESP32-S31). Báo cáo bằng tiếng Việt; code, bình luận và commit bằng tiếng Anh.

**Đọc trước khi lập kế hoạch:**
1. `docs/dcna/antigravity/QUY-TAC-CHUNG.md` (bắt buộc)
2. `docs/dcna/antigravity/BOI-CANH.md`, nhất là mục **"Lỗi nhỏ còn nợ"**
3. `docs/dcna/antigravity/phase-5-hoan-thien/KE-HOACH.md`, `GHI-CHU-KY-THUAT.md`, `KIEM-TRA.md`
4. `.agents/rules/git-workflow.md` của repo; `docs/dcna/CHANGELOG.md`; báo cáo các phase trước (nếu chủ dự án đính kèm)

**Nhiệm vụ:**
0. Từ Phase 4, máy đã tự cập nhật OTA từ fork. Bản 1.0.0 phải **cập nhật được bằng OTA** từ 0.5.0 (trừ khi upstream đổi bootloader/bảng phân vùng: khi đó máy phải từ chối OTA và hướng sang Cài đầy đủ).
1. **Cập nhật CrossPoint mới nhất:** merge nhánh `feat-metalio-eink4plus` mới nhất của upstream (`crosspoint-reader/crosspoint-reader`) vào nhánh làm việc. Nếu nhánh đó đã được gộp vào `develop` của upstream thì merge từ `develop`. Giải quyết xung đột, giữ nguyên mọi tính năng DCNA.
2. **Sửa 8 lỗi nhỏ còn nợ** từ review Giai đoạn 0 (liệt kê trong `BOI-CANH.md`). Mỗi lỗi một commit, có test viết trước khi test được.
3. **Kiểm thử hồi quy toàn bộ** theo `KIEM-TRA.md`.
4. Chốt tài liệu (`HUONG_DAN.md`, `README.md` của `docs/dcna/`), phát hành **`dcna-v1.0.0`** khi tôi nói "push".

**Ràng buộc:**
- Merge, **không rebase** nhánh `m4p-custom` đã công bố.
- Xung đột ở file gốc: giữ code upstream mới, áp lại móc DCNA nhỏ nhất có thể. Liệt kê từng file xung đột và cách xử lý trong báo cáo.
- Upstream đã có tính năng trùng với DCNA (ví dụ lề tách riêng, thước dòng): **dừng lại báo tôi** để chọn bỏ bản DCNA hay giữ.
- Upstream đổi định dạng cài đặt hoặc cache: kiểm tra chuyển đổi từ cài đặt của bản 0.5.0 (có test).

**Đầu ra bước lập kế hoạch:** Implementation Plan theo `KE-HOACH.md`, kèm danh sách commit upstream sẽ được merge (`git log --oneline` rút gọn) và các file dự kiến xung đột. Chờ tôi duyệt.

Kết thúc bằng báo cáo theo `MAU-BAO-CAO.md` và ghi chú phát hành 1.0.0 dễ hiểu cho người dùng.
