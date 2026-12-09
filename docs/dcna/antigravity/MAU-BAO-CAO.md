# Mẫu báo cáo cuối phase (agent điền, bằng tiếng Việt)

```markdown
# Báo cáo Phase N — <tên phase>

## 1. Kết quả
- Đã làm: <liệt kê theo các Task trong KE-HOACH.md, mỗi Task: Xong / Chưa xong + lý do>
- Nhánh: dcna/phase-N, các commit: <hash ngắn + tiêu đề>
- Chưa push (chờ chủ dự án cho phép)

## 2. Bằng chứng kiểm tra (dán đầu ra thật, rút gọn phần dài)
| Lệnh | Kết quả |
|---|---|
| pio run -e metalio_eink4_plus_custom | SUCCESS, Flash: x / 6 553 600 byte (trước: y) |
| pio run -e metalio_eink4_plus | SUCCESS |
| ctest | N/N passed |
| pytest test/dcna | N passed |
| node --test flasher/core.test.mjs | N passed |
| clang-format | sạch |
| pio check | không có lỗi mới |

Test mới: <tên từng test> — đã thấy FAIL trước khi code (dán dòng lỗi) → PASS.

## 3. Quyết định tôi tự đưa ra
- <Quyết định> — <lý do> — <ảnh hưởng nếu sai>

## 4. Tự review (4 góc)
- Đúng đắn: …
- Nhúng/bộ nhớ (heap mới, stack, task): …
- Kiến trúc/khả năng merge upstream (file gốc bị sửa và số dòng): …
- Chuỗi dịch/tài liệu: …

## 5. Việc chủ dự án cần làm
1. Đọc lại mục 3.
2. Nói "push" để tôi merge vào m4p-custom và đẩy lên (sẽ phát hành dcna-vX.Y.Z).
3. Sau khi phát hành: nạp bằng trang web, chạy phần "Bạn tự kiểm tra" trong KIEM-TRA.md.

## 6. Rủi ro / điều chưa kiểm được
- <phần chỉ kiểm được trên máy thật, phần chưa chắc>
```
