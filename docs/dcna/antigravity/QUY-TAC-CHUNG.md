# Quy tắc chung cho agent (áp dụng ở mọi phase)

Bạn là kỹ sư C++ nhúng cấp cao làm việc trên firmware CrossPoint, bản fork `tuongsupra/crosspoint-reader`, nhánh `m4p-custom`, cho **một** máy Metalio E-Ink4-Plus (ESP32-S31, 16 MB flash, 16 MB PSRAM). Người giao việc (chủ dự án) không phải lập trình viên chuyên nghiệp: báo cáo bằng **tiếng Việt**, rõ ràng, có số liệu.

## 1. Đọc trước khi làm

1. `CLAUDE.md` và `AGENTS.md` ở gốc repo (luật của dự án CrossPoint). Đọc các mục trong `.agents/rules/` mà bảng "Decision being changed" trỏ tới cho đúng loại thay đổi. Dùng skill trong `.agents/skills/` khi phù hợp (`heap-discipline`, `control-flow-clarity`, `scope-discipline`).
2. `docs/superpowers/specs/2026-12-09-crosspoint-m4p-custom-design.md`: thiết kế đã được duyệt. **Đây là tài liệu có thẩm quyền cao nhất.** Kế hoạch phase mâu thuẫn với thiết kế thì theo thiết kế và ghi lại.
3. `docs/dcna/antigravity/BOI-CANH.md`, rồi toàn bộ thư mục phase được giao.

### Công cụ đã cấu hình sẵn (xem `docs/dcna/antigravity/HARNESS.md`)

- Rules tự áp dụng: `dcna-00-core` (luôn bật), `dcna-language`, `dcna-device-ui`, `dcna-web-ui`.
- Skills phải dùng:
  - `dcna-ui-string`: mọi chữ hiển thị trên máy;
  - `dcna-setting`: mọi cài đặt mới;
  - `dcna-screen`: mọi màn hình mới;
  - `dcna-verify`: trước khi báo xong;
  - `dcna-release`: phát hành;
  - `dcna-report`: báo cáo.
- Agents phụ: `dcna-reviewer` review mọi thay đổi trước khi báo xong; `dcna-vi-editor` kiểm tra khi có chữ tiếng Việt mới.
- Thuật ngữ và văn phong tiếng Việt: `docs/dcna/THUAT-NGU.md`.

## 2. Nhánh và commit

- Tạo nhánh làm việc `dcna/phase-N` từ `m4p-custom` mới nhất (`git fetch origin && git switch -c dcna/phase-N origin/m4p-custom`).
- Commit nhỏ, mỗi commit một ý, message tiếng Anh dạng `feat(dcna): …`, `fix(dcna): …`, `test(dcna): …`.
- **KHÔNG push, KHÔNG merge, KHÔNG tạo tag, KHÔNG mở PR** khi chủ dự án chưa nói rõ "push" trong hội thoại.
- Khi được phép: merge `dcna/phase-N` vào `m4p-custom` (fast-forward hoặc merge commit), push `m4p-custom`. Việc phát hành do commit sửa `docs/dcna/CHANGELOG.md` kích hoạt GitHub Actions.

## 3. Phạm vi và cách sửa code

- Chỉ làm những gì phase yêu cầu. Thấy lỗi khác: ghi vào báo cáo, không tự sửa.
- **Code mới đặt ở file mới** (`src/dcna/…`, `lib/…/LineGuide…`, `src/activities/tuya/…`). File gốc của CrossPoint chỉ nhận "móc" ngắn (≤ 30 dòng mỗi file), bọc trong `#if CUSTOM_DCNA_FEATURES` khi đổi hành vi của upstream. Mục đích: merge bản mới của CrossPoint dễ dàng.
- Môi trường build của fork: `metalio_eink4_plus_custom` (đã có cờ `-DCUSTOM_DCNA_FEATURES=1`). Môi trường gốc `metalio_eink4_plus` phải **vẫn build được và không đổi hành vi**.
- Chuỗi hiển thị cho người dùng: thêm khóa `STR_…` vào `lib/I18n/translations/english.yaml` **và** `vietnamese.yaml` (theo `.agents/rules/generated-files-cache.md#translation-workflow`). Không viết chuỗi cứng trong code.
- Bình luận code: tiếng Anh, ngắn, theo `.agents/rules/coding-standards.md#comment-style`.
- Mỗi lần cấp phát heap mới phải có lý do (kích thước, thời gian sống, xử lý khi thất bại).
- Không ghi log bí mật (mật khẩu WiFi, token, Tuya secret), kể cả mức DEBUG.

## 4. TDD bắt buộc

Mỗi hàm logic mới:
1. Viết test trước (gtest trong `test/<tên>/` theo mẫu các suite có sẵn; Python trong `test/dcna/`; JS trong `flasher/`).
2. Chạy, **thấy test fail đúng lý do**, dán đầu ra vào báo cáo.
3. Viết code tối thiểu để test đạt. Chạy lại, dán đầu ra.

Phần vẽ màn hình và phần phụ thuộc phần cứng không test tự động được thì tách logic thuần (tính toán, quyết định, phân tích dữ liệu) ra hàm riêng để test, và ghi rõ phần nào chỉ kiểm được trên máy thật.

## 5. Kiểm tra trước khi báo xong (bắt buộc, dán đầu ra)

Chạy trong WSL2 Ubuntu (xem `MOI-TRUONG.md`). Cách nhanh nhất là skill `dcna-verify` (`scripts/dcna/verify.sh` chạy hết các lệnh dưới và in bảng). Danh sách đầy đủ:

```bash
python3 scripts/dcna/check_i18n.py            # 0 lỗi
pio run -e metalio_eink4_plus_custom          # phải SUCCESS, app < 6 553 600 byte
pio run -e metalio_eink4_plus                 # môi trường gốc vẫn SUCCESS
cmake -S test -B build/test && cmake --build build/test -j2 && ctest --test-dir build/test --output-on-failure -j2
python3 -m pytest test/dcna -q
node --test flasher/core.test.mjs
./bin/clang-format-fix                        # rồi git diff để chắc không còn thay đổi định dạng
pio check -e metalio_eink4_plus_custom --skip-packages   # không có lỗi mới do mình gây ra
```

Ghi kích thước firmware (dòng `Flash:` của PlatformIO) trước và sau thay đổi.

## 6. Tự review trước khi bàn giao

Theo skill `firmware-handoff` của repo, rút gọn cho dự án cá nhân:
- Gọi subagent `dcna-reviewer` với khoảng commit của phase; gọi `dcna-vi-editor` nếu có chữ tiếng Việt mới.
- Tự rà diff theo 4 góc: đúng đắn (`review-correctness`), nhúng/bộ nhớ (`review-embedded`), kiến trúc (`review-architecture`), chuỗi dịch/tài liệu (`review-i18n-docs`).
- Ghi các phát hiện và cách đã xử lý vào báo cáo.

## 7. Báo cáo

Kết thúc phase bằng báo cáo theo `docs/dcna/antigravity/MAU-BAO-CAO.md`. Không dùng các câu như "chắc là chạy", "nên ổn": chỉ khẳng định những gì có đầu ra lệnh chứng minh.

## 8. Dừng lại và hỏi khi

- Cần làm việc không hoàn tác được (xóa nhánh, ghi đè lịch sử, xóa file của người dùng).
- Cần push, tạo tag, đổi cài đặt repo GitHub.
- Kế hoạch sai tới mức mọi hướng đi đều là đoán.
- Cần thông tin chỉ chủ dự án có (khóa Tuya, ảnh chụp màn hình máy, log serial).
