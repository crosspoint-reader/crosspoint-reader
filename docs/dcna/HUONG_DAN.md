# Hướng dẫn: CrossPoint DCNA cho Metalio E-Ink4-Plus

Trang nạp firmware: **https://tuongsupra.github.io/crosspoint-reader/**. Mở bằng Chrome hoặc Edge trên máy tính.

## 0. Bật GitHub Actions và GitHub Pages (làm một lần)

Repo fork tắt GitHub Actions cho đến khi chủ repo bật lên:

1. Vào repo `tuongsupra/crosspoint-reader` → tab **Actions** → bấm **I understand my workflows, go ahead and enable them**.

Sau lần phát hành đầu tiên (nhánh `gh-pages` đã có):

2. Vào **Settings** → **Pages**.
3. Mục **Source** chọn **Deploy from a branch**, nhánh **gh-pages**, thư mục **/ (root)** → **Save**.
4. Chờ 1–2 phút rồi mở địa chỉ trang nạp ở trên.

## 1. Lần đầu chuyển từ CrossPink sang

1. **Sạc máy trên 50%.**
2. **Sao lưu thẻ SD**: cắm thẻ vào máy tính và chép thư mục `.crosspoint` ra chỗ khác (thư mục này ẩn, cần bật hiện file ẩn). Sau đó **xóa** `.crosspoint` trên thẻ. Sách không bị ảnh hưởng; cache và cài đặt của CrossPink khác định dạng nên cần xóa.
3. Cắm thẻ lại vào máy. Cắm máy vào máy tính bằng cáp USB-C có truyền dữ liệu.
4. Trên trang nạp, bấm **Sao lưu toàn bộ** và chọn cổng của máy. Việc này mất khoảng 3–6 phút; đừng rút cáp. Cất kỹ file `backup-m4p-….bin` tải về: đây là cách quay về CrossPink.
5. Bấm **Cài đầy đủ**, xác nhận. Máy tự khởi động lại vào CrossPoint.
6. Nếu trang báo không kết nối được: tắt máy (giữ nút nguồn), giữ **phím Xác nhận (BOOT)** trong lúc bật máy hoặc cắm cáp, rồi thử lại.

**Quay về CrossPink**: trên trang nạp bấm **Khôi phục từ file sao lưu**, chọn file `backup-m4p-….bin`. Chép lại thư mục `.crosspoint` cũ vào thẻ SD.

## 2. Các lần cập nhật sau

Trên trang nạp, chọn bản mới nhất → **Cập nhật**. Cài đặt và WiFi được giữ nguyên. Nếu trang báo máy đang chạy firmware khác, dùng **Cài đầy đủ**.

## 3. Kết nối Readest

1. Trên máy: **Cài đặt → Kết nối → Plugins = Bật**, rồi kết nối WiFi.
2. **Home → Plugins → Plugin Hub → Readest → Cài**. Hoặc chép thư mục `readest/` (tải từ [Readest releases](https://github.com/readest/readest/releases/latest)) vào `/.crosspoint/plugins/` trên thẻ SD.
3. Trên máy mở **File Transfer**. Trên điện thoại mở địa chỉ máy hiện ra → **Plugins** → thẻ **Readest** → **Sign in**. Mở link, kiểm tra mã khớp, bấm **Link Reader**. Để tick **Sync reading progress**.
4. Kiểm tra **Cài đặt → KOReader Sync**: máy chủ là Readest, **Document Matching = Binary**. Đặt **Sync behavior = Smart**.
5. Sách tải về nằm ở thư mục `/Readest/`. Muốn highlight đồng bộ 2 chiều thì bật **Sync Clippings**.
6. Đồng bộ thủ công: khi đang đọc, mở menu → **Sync Progress**.

## 4. Checklist nghiệm thu Giai đoạn 0

- [ ] Sao lưu ra file đúng 16 MB.
- [ ] Cài đầy đủ từ CrossPink thành công, máy khởi động vào CrossPoint.
- [ ] Mở và đọc được 1 cuốn EPUB.
- [ ] WiFi kết nối được.
- [ ] Readest: duyệt, tìm và tải 1 sách về `/Readest/`.
- [ ] Readest: đồng bộ tiến độ thủ công đúng cả 2 chiều.
- [ ] Highlight tạo trên máy hiện trong Readest, và ngược lại (nếu bật Sync Clippings).
- [ ] (Giai đoạn 1) Cập nhật giữ nguyên cài đặt.

Gặp lỗi: chụp màn hình trang nạp (mở **Nhật ký chi tiết**) hoặc màn hình máy, gửi lại để xử lý.
