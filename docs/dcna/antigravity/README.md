# Bộ giao việc cho Antigravity — Firmware CrossPoint DCNA (Metalio E-Ink4-Plus)

Bộ tài liệu này chia dự án thành 5 phase. Mỗi phase nằm trong một thư mục riêng, giao cho Antigravity trong **một cuộc hội thoại riêng**.

## Cấu trúc

```
antigravity/
├── README.md               ← file này: cách dùng
├── QUY-TAC-CHUNG.md        ← luật agent phải theo ở MỌI phase (đính kèm mỗi lần)
├── MOI-TRUONG.md           ← cài môi trường build/test trên máy Windows (WSL2)
├── BOI-CANH.md             ← bối cảnh dự án, bản đồ mã nguồn, quyết định đã chốt
├── MAU-BAO-CAO.md          ← mẫu báo cáo agent phải nộp cuối mỗi phase
├── HARNESS.md              ← rules / skills / agents / hook / extension đã cấu hình sẵn trong repo
├── phase-0-phat-hanh/      ← đẩy code Giai đoạn 0, phát hành dcna-v0.1.0, nạp lần đầu
├── phase-1-trang-doc/      ← lề + giãn dòng, thước dòng, tắt OTA gốc → dcna-v0.2.0
├── phase-2-tu-dong-dong-bo/← tự đồng bộ khi mở sách / thức dậy / ngủ → dcna-v0.3.0
├── phase-3-den-tuya/       ← màn hình bật/tắt đèn Tuya → dcna-v0.4.0
├── phase-4-den-nen-ota/    ← kéo viền chỉnh sáng/ấm + cập nhật OTA từ fork → dcna-v0.5.0
└── phase-5-hoan-thien/     ← merge upstream, sửa lỗi nhỏ còn nợ, bản 1.0.0
```

Mỗi thư mục phase có 4 file:

| File | Dùng để làm gì |
|---|---|
| `PROMPT.md` | **Dán vào Antigravity** để giao việc |
| `KE-HOACH.md` | Các bước chi tiết: file nào, hàm nào, test nào, lệnh nào |
| `KIEM-TRA.md` | Kiểm tra tự động (agent chạy) + kịch bản thử trên máy thật (bạn làm) |
| `GHI-CHU-KY-THUAT.md` | Chi tiết kỹ thuật riêng của phase (công thức, API, chỗ móc vào code) |

## Cấu hình Antigravity (làm một lần)

Rules, skills, agents phụ và hook đã có sẵn trong thư mục `.agents/` của repo. Chúng giữ cho mọi phase thống nhất ngôn ngữ (bảng thuật ngữ `docs/dcna/THUAT-NGU.md`) và giao diện (component của CrossPoint, kiểu trang nạp). Đọc `HARNESS.md` mục 3 để kiểm tra Antigravity đã nạp đủ, và mục 4 để cài extension.

## Cách giao việc (mỗi phase)

1. Mở Antigravity, mở thư mục repo `crosspoint-reader` (đã clone, đang ở nhánh `m4p-custom`).
2. Tạo cuộc hội thoại mới. Chọn chế độ **Planning** (agent lập kế hoạch trước, bạn duyệt rồi mới làm).
3. Dán **toàn bộ** nội dung `phase-N-.../PROMPT.md`. Prompt đã dặn agent đọc các file còn lại.
4. Agent sẽ nộp **Implementation Plan** trước: đọc kỹ, so với `KE-HOACH.md`. Sai lệch thì yêu cầu sửa trước khi bấm duyệt.
5. Khi agent báo xong: kiểm tra báo cáo theo `MAU-BAO-CAO.md`, chạy phần "Bạn tự kiểm tra" trong `KIEM-TRA.md`.
6. Chỉ khi bạn đồng ý mới cho agent **push** (agent không được tự push).
7. Sau khi GitHub Actions phát hành xong, nạp bằng trang web và thử trên máy theo `KIEM-TRA.md`.
8. Phase đạt thì mới sang phase sau. Không đạt thì dán phần lỗi + nhật ký vào **cùng cuộc hội thoại** để agent sửa.

## Thứ tự và điều kiện

| Phase | Điều kiện bắt đầu | Kết quả |
|---|---|---|
| 0 | Đã bật GitHub Actions trên fork | `dcna-v0.1.0` + trang nạp chạy; máy đã chuyển sang CrossPoint; Readest chạy |
| 1 | Phase 0 đạt trên máy thật | `dcna-v0.2.0`: thước dòng, lề, giãn dòng |
| 2 | Phase 1 đạt | `dcna-v0.3.0`: tự đồng bộ |
| 3 | Phase 2 đạt + đã có Access ID/Secret Tuya (phụ lục A trong thiết kế) | `dcna-v0.4.0`: đèn Tuya |
| 4 | Phase 3 đạt | `dcna-v0.5.0`: kéo viền chỉnh đèn nền, OTA từ fork |
| 5 | Phase 4 đạt | `dcna-v1.0.0` |

## Mẹo khi làm với Antigravity

- Mỗi phase một hội thoại mới: tránh agent nhớ lẫn bối cảnh cũ.
- Nếu agent đề xuất sửa file ngoài danh sách trong `KE-HOACH.md`, hỏi lại lý do. Đó thường là dấu hiệu làm lan man.
- Nếu agent nói "đã test" mà không dán kết quả lệnh, yêu cầu dán nguyên văn đầu ra.
- Không cho agent tự chạy lệnh xóa thư mục ngoài repo, đổi cấu hình Git toàn cục hay đăng nhập tài khoản thay bạn.
