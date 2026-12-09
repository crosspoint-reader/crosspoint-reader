# Ghi chú kỹ thuật Phase 1

## 1. Ảnh tham chiếu thước dòng (chủ dự án gửi ngày 09/12/2026, từ CrossPink)

- Mỗi dòng chữ có một hàng **chấm nhỏ màu xám** nằm ngay dưới phần đuôi chữ (g, p, y) và dấu nặng (ạ, ợ, ụ). Chấm không chạm dấu.
- Hàng chấm bắt đầu ở mép trái chữ đầu tiên. Dòng thụt đầu đoạn thì chấm cũng bắt đầu từ chỗ thụt. Hàng chấm dừng ở mép phải chữ cuối. Dòng cuối đoạn ngắn ("khinh thường nói.") có hàng chấm ngắn tương ứng.
- Văn bản căn đều hai bên: hàng chấm trải đủ chiều rộng của dòng.
- Giữa các đoạn văn không có chấm.
- Chấm cách nhau khoảng 3–4 px ở cỡ chữ lớn. Màu xám nhạt hơn chữ rõ rệt.

## 2. Vì sao cache không bị ảnh hưởng

`ReaderRenderSpec` (`lib/Epub/Epub/ReaderRenderSpec.h`) là khóa kiểm tra cache section. Spec chứa `lineCompression`, `viewportWidth`, `viewportHeight` và các thông số khác. Do đó:
- Đổi **lề** làm đổi viewport, nên cache tự dựng lại (đúng mong muốn).
- Đổi **giãn dòng** làm đổi `lineCompression`, nên cache tự dựng lại (đúng mong muốn).
- **Thước dòng** chỉ vẽ thêm, không đổi bố cục, nên **không** được đưa vào spec.

Lưu ý: `readerRenderSpecSignature` cũng là chữ ký neo clipping. Đổi lề hoặc giãn dòng sẽ làm clipping cũ mất neo theo số thứ tự từ, giống hành vi upstream khi đổi lề. Chấp nhận được; ghi vào báo cáo.

## 3. Vẽ màu xám trên màn M4P

- `GfxRenderer` có `RenderMode { BW, GRAYSCALE_LSB, GRAYSCALE_MSB }`: trang có khử răng cưa được vẽ nhiều lượt (đen trắng rồi 2 bit xám).
- `fillRectDither(x, y, w, h, Color::LightGray)` là cách upstream dùng để vẽ vùng xám. Hàm này tự xử lý theo `renderMode` hiện tại. Kiểm tra cách upstream vẽ đường xám ở chỗ khác (grep `LightGray` trong `src/components` hoặc `src/activities`) và làm theo y hệt.
- M4P dùng panel EPDiy có 16 mức xám (`docs/gray16-tuning.md`). Nếu dither ở 1 px trông lốm đốm, có thể dùng `drawPixel` đen thưa hơn cho "Nhạt". Quyết định dựa trên ảnh chụp thật của chủ dự án.
- Phải vẽ ở **mọi** lượt `TextBlock::render` được gọi. Không vẽ riêng ở một lượt, vì lượt khử răng cưa có thể xóa mất.

## 4. Đo độ rộng từ cuối

`TextBlock` có `wordXpos(i)`, `wordCount()`, và cách lấy text của từ i (xem các hàm quanh dòng 160–175 trong `TextBlock.h`). Dùng `renderer.getTextAdvanceX(fontId, text, style, tracking)` giống đoạn ruby trong `render()`. Font và kiểu chữ của từ cuối có thể khác font của section (`blockFontId`, `wordStyle(i)`).

## 5. Lề và hướng màn hình

`renderer.getOrientedViewableTRBL` trả vùng an toàn theo hướng. Lề người dùng cộng thêm vào đó. Khi xoay ngang: "trái/phải" là theo hướng đọc hiện tại (hai cạnh song song với dòng chữ đầu/cuối), không theo cạnh vật lý.

## 6. Chuyển đổi giãn dòng cũ

`LINE_SPACING_MULTIPLIERS = {1.0, 1.1, 1.2, 1.3, 1.45, 1.6, 1.75}` (`src/ReaderLineSpacing.h`). Chuyển sang % phải giữ đúng giá trị: 1.45 thành 145, nên trang đang đọc không bị dựng lại sau khi nâng cấp. Test 1.2 kiểm điều này.
