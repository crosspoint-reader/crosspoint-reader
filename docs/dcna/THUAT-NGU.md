# Thuật ngữ và văn phong tiếng Việt (DCNA)

Dùng cho: chuỗi giao diện trên máy (`STR_DCNA_*` trong `lib/I18n/translations/vietnamese.yaml`), trang nạp web (`flasher/`), tài liệu người dùng (`docs/dcna/*.md`), báo cáo của agent.

Bảng dưới khớp với bản dịch tiếng Việt **có sẵn** của CrossPoint, để chữ của bản DCNA không lệch với phần còn lại của giao diện. Script `scripts/dcna/check_i18n.py` đọc cột "Không dùng" và báo lỗi nếu chuỗi `STR_DCNA_*` tiếng Việt chứa các từ đó (so khớp nguyên từ, phân biệt hoa thường).

## Bảng thuật ngữ

| Dùng (VI) | Không dùng | EN | Ghi chú |
|---|---|---|---|
| tệp | file, tập tin | file | như "Duyệt tệp", "Truyền tệp" |
| Wi-Fi | WiFi, Wifi, wifi | Wi-Fi | như "Mạng Wi-Fi" |
| đồng bộ | đồng bộ hóa, đồng bộ hoá, sync | sync | tên tính năng giữ nguyên "CrossPoint Sync" |
| cài đặt | thiết lập, setting, settings | settings | |
| cập nhật | update, nâng cấp firmware | update | |
| tải | download, load | download / load | "Đang tải..." |
| lề | margin, căn lề trang | margin | "Lề trái/phải", "Lề trên/dưới" |
| giãn dòng | khoảng cách dòng, line spacing | line spacing | như mục "Giãn dòng" có sẵn |
| khoảng cách chữ | giãn chữ | character spacing | như mục có sẵn |
| khoảng cách từ | giãn từ | word spacing | như mục có sẵn |
| thước dòng | line guide, kẻ dòng | line guide | tính năng F1 |
| đèn nền | ánh sáng nền, frontlight | frontlight | đèn của màn hình máy đọc |
| đèn | bóng đèn Tuya | lights | màn hình F3: "Đèn"; tên từng đèn do người dùng đặt |
| chế độ ngủ | ngủ đông, standby | sleep | "Đồng bộ khi vào chế độ ngủ" |
| màn hình chính | màn hình chủ, homepage | home | |
| sách | ebook, e-book | book | |
| tiến độ đọc | progress | reading progress | |
| trang nạp web | flasher, trang flash | web flasher | |
| sao lưu | backup | backup | |
| khôi phục | restore | restore | |

Tên riêng giữ nguyên: CrossPoint, CrossPoint Sync, Readest, KOReader, Tuya, Smart Life, Plugin, Plugin Hub, GitHub.

## Văn phong chuỗi trên máy (màn e-ink, chữ to, dòng hẹp)

1. **Viết hoa chữ đầu câu**, phần còn lại viết thường: "Lề trái/phải", không viết "Lề Trái/Phải". Riêng trạng thái Bật/Tắt dùng sẵn `STR_STATE_ON`/`STR_STATE_OFF` ("BẬT"/"TẮT"), **không** tạo chuỗi mới.
2. **Nhãn cài đặt ≤ 40 ký tự**, tốt nhất ≤ 24 để không bị cắt. Câu thông báo dài dùng khóa đuôi `_MSG`, `_HINT`, `_HELP`, tối đa khoảng 120 ký tự.
3. Dấu ba chấm viết `...` (giống chuỗi có sẵn), không dùng `…`. Không có dấu chấm cuối ở nhãn; câu thông báo trọn vẹn thì có dấu chấm.
4. Không emoji, không ký tự đặc biệt ngoài bảng font. Mũi tên "»", "«" chỉ dùng như chuỗi có sẵn ("« Quay lại").
5. Thông báo lỗi = **chuyện gì xảy ra + làm gì tiếp**: "Không kết nối được Wi-Fi. Kiểm tra mạng rồi thử lại."
6. Trạng thái đang làm: "Đang ..." + "..." ("Đang kết nối...").
7. Chuỗi tiếng Anh tương ứng: viết hoa chữ đầu câu, ngắn gọn, cùng nghĩa (không dịch máy từng chữ).

## Văn phong tài liệu và báo cáo

- Tài liệu cho chủ dự án: tiếng Việt, câu ngắn, bước đánh số, mỗi bước có **kết quả mong đợi**.
- Mã nguồn, bình luận code, commit, tên khóa: tiếng Anh.
- Số liệu luôn kèm đơn vị: KB, ms, giây, %.
