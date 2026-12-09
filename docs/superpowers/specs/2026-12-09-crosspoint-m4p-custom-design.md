# Tài liệu thiết kế — Firmware CrossPoint tùy biến cho Metalio eInk 4 Plus

- Ngày: 09/12/2026 · Phiên bản: 1.0 (chờ duyệt)
- Chủ sản phẩm: Thương Đậu (người dùng duy nhất) · Tech lead: Claude
- Nền tảng: CrossPoint Reader, nhánh `feat-metalio-eink4plus` (commit `82b59e2`, 06/12/2026), môi trường build `metalio_eink4_plus`

---

## 1. Mục đích và bối cảnh

Hiện máy đọc **Metalio eInk 4 Plus (M4P, chip ESP32-S31, màn 4.7")** đang chạy **CrossPink 9.12.12-light**, một bản fork đóng của CrossPoint. Không có mã nguồn nên không thể thêm tính năng.

Mục tiêu là chuyển sang **CrossPoint mã nguồn mở**, giữ những tiện ích đọc mà người dùng thực sự dùng, và bổ sung các tính năng riêng:

1. Tải sách từ thư viện **Readest Cloud** và đồng bộ tiến độ đọc với Readest.
2. **Thước dòng**: chấm mờ dưới chân chữ, giống CrossPink.
3. Chỉnh **lề** và **giãn dòng** chi tiết hơn.
4. **Tự đồng bộ tiến độ** khi vào chế độ ngủ, khi thức dậy và khi mở sách.
5. Một màn hình **bật/tắt vài bóng đèn Tuya**.

Thành công nghĩa là: người dùng đọc hằng ngày trên bản mới mà không muốn quay về CrossPink. Đọc dở trên điện thoại (Readest) rồi mở máy là đến đúng trang, và tắt/bật đèn phòng ngay trên máy đọc.

## 2. Mục tiêu, ngoài phạm vi, điều cấm

**Mục tiêu (phải có ở bản 1.0)**
- G1. Đọc EPUB ổn định ngang CrossPoint gốc trên M4P.
- G2. Readest: duyệt và tải sách, đồng bộ tiến độ (giao thức KOReader, về tài khoản Readest), highlight 2 chiều.
- G3. Thước dòng giống ảnh tham chiếu (mục 6.1).
- G4. Lề trái/phải tách riêng với lề trên/dưới; giãn dòng theo %.
- G5. Tự đồng bộ khi ngủ, khi thức dậy và khi mở sách.
- G6. Màn hình đèn Tuya, gọi thẳng Tuya Cloud, không cần server trung gian.
- G7. Kéo lên/xuống ở viền trái/phải màn hình để chỉnh độ sáng/độ ấm đèn nền khi đọc (bổ sung 09/12/2026).
- G8. Cập nhật OTA ngay trên máy, chỉ lấy bản DCNA từ fork (bổ sung 09/12/2026).

**Ngoài phạm vi bản 1.0** (có thể làm sau)
- Dashboard lịch âm, màn hình thống kê và streak của CrossPink.
- Dùng máy làm remote lật trang (nghiêng máy).
- Hiệu ứng lật trang, preset ấm/lạnh cho đèn nền (chỉnh đèn bằng kéo viền đã được đưa vào phạm vi: F7).
- Đẩy sách từ máy lên Readest Cloud.
- Điều khiển Tuya ngoài bật/tắt: độ sáng, màu, cảnh.
- Biểu tượng đèn nền trên thanh trạng thái.

**Điều cấm** (làm được nhưng vẫn coi là thất bại)
- A1. Tự đồng bộ làm **chậm việc mở sách**: trang phải hiện ngay, sync chạy ngầm.
- A2. Tự đồng bộ **kéo lùi** vị trí mà người dùng không hay biết.
- A3. Sửa lan man vào lõi CrossPoint khiến **không merge được** khi nhánh M4P cập nhật.
- A4. Lộ khóa Tuya qua trang web quản lý file của máy.
- A5. Hao pin rõ rệt khi không dùng tính năng mạng.

## 3. Ràng buộc

| # | Ràng buộc | Hệ quả |
|---|---|---|
| C1 | Nhánh M4P **chưa merge** vào CrossPoint chính, dùng toolchain **RC** (pioarduino 61.04.00-RC1, Arduino-ESP32 4.0 RC1, PlatformIO ≥ 6.2) | Có thể gặp lỗi build hoặc lỗi chạy không do mình gây ra → Giai đoạn 0 dùng để kiểm chứng |
| C2 | Bảng phân vùng: CrossPoint dùng slot app **6.25 MB** (0x640000). File CrossPink dài **7.26 MB** nên đang dùng bảng phân vùng khác | Lần cài đầu **phải nạp đầy đủ qua USB** (bootloader + bảng phân vùng + app), không cập nhật qua thẻ SD được. Ảnh app mới phải ≤ 6.25 MB |
| C3 | Không có máy thật ở môi trường build | Tech lead build, chạy unit test và kiểm tra tĩnh. Người dùng nạp và thử trên máy theo checklist từng giai đoạn |
| C4 | Readest chỉ dùng được qua **plugin chính thức** trên thẻ SD (đã có sẵn). Plugin yêu cầu CrossPoint ≥ 2.0; nhánh M4P đang là **2.1.0**, có sẵn hệ thống plugin và chế độ Smart sync (đã kiểm tra) | Không viết code Readest trong firmware |
| C5 | Chữ ký Tuya cần **giờ hệ thống chính xác** (timestamp tính bằng mili giây) | Phải có giờ chuẩn (SNTP) trước khi gọi Tuya |
| C6 | Mỗi lần nhánh M4P cập nhật, fork phải merge lại được | Thay đổi gom vào file mới; chỉ chèn "móc" nhỏ vào file gốc (xem mục 5) |

## 4. Các phương án đã cân nhắc

| Chủ đề | Các phương án | Đã chọn | Lý do |
|---|---|---|---|
| Nền firmware | (a) Xin mã nguồn CrossPink · (b) **CrossPoint nhánh M4P** | **(b)** | CrossPink không công khai mã nguồn; CrossPoint có hỗ trợ M4P, cập nhật đều và có hệ thống plugin |
| Readest | (a) Tự viết client Readest trong firmware · (b) **Plugin Readest chính thức** | **(b)** | Plugin do Readest phát hành, có đủ thư viện, tiến độ, highlight, thống kê; không tốn code |
| Đồng bộ tiến độ | (a) Server KOSync riêng · (b) API riêng của Readest · (c) **Giao thức KOReader trỏ về Readest** | **(c)** | Plugin cấu hình sẵn; chỉ một tài khoản; tận dụng KOReader Sync của CrossPoint |
| Đèn Tuya | (a) Plugin thẻ SD + server trung gian · (b) Tuya Local trong mạng LAN · (c) **Tuya Cloud API gọi thẳng từ firmware** | **(c)** (người dùng chọn) | Không cần máy chạy 24/7; plugin thẻ SD không ký được HMAC; Tuya Local khó (giao thức 3.3/3.4/3.5) |
| Tự đồng bộ khi mở sách | (a) Mở màn hình sync toàn trang · (b) **Kéo tiến độ ngầm trong trình đọc** | **(b)** | Đáp ứng điều cấm A1 (trang hiện ngay). Phương án dự phòng (a) nếu thiếu RAM (mục 9) |
| Khi máy chủ đọc xa hơn | (a) Hỏi trước khi nhảy · (b) **Tự nhảy tới, không bao giờ tự lùi** | **(b)** (người dùng đồng ý) | Giống plugin Readest trên KOReader |

## 5. Kiến trúc và nguyên tắc fork

- **Repo**: fork `crosspoint-reader` thành repo riêng của người dùng, nhánh `m4p-custom` tách từ `feat-metalio-eink4plus`. Mỗi lần upstream cập nhật thì merge lại.
- **Cờ build**: mọi tính năng mới bọc trong `#if CUSTOM_DCNA_FEATURES` hoặc cờ riêng từng tính năng (`FEATURE_LINE_GUIDE`, `FEATURE_TUYA`, `FEATURE_AUTO_SYNC_OPEN`), chỉ bật trong môi trường mới `metalio_eink4_plus_custom` (kế thừa `metalio_eink4_plus`). Môi trường gốc vẫn build như upstream.
- **Code mới nằm ở file mới**:
  - `src/activities/tuya/TuyaActivity.{h,cpp}`
  - `src/network/TuyaClient.{h,cpp}`
  - `src/sync/AutoSyncOnOpen.{h,cpp}`
  - `lib/Epub/Epub/LineGuide.{h,cpp}`
- File gốc chỉ nhận "móc" ngắn (≤ 30 dòng mỗi file).
- **Cài đặt**: thêm trường vào `CrossPointSettings` (lưu JSON), có hàm chuyển đổi từ cài đặt cũ. Chuỗi giao diện đi qua hệ thống I18n (`lib/I18n/translations`), có tiếng Việt và tiếng Anh.

## 6. Đặc tả từng tính năng

### 6.1 F1 — Thước dòng (line guide)

**Hành vi** (theo ảnh tham chiếu người dùng gửi ngày 09/12)
- Dưới **mỗi dòng chữ** có một hàng **chấm nhỏ màu xám**, nằm dưới chân chữ một khoảng vừa đủ để **không chạm dấu nặng, dấu ngã hay các chữ có phần đuôi** (g, p, y, ạ, ợ…).
- Hàng chấm **chỉ dài bằng phần có chữ của dòng**: từ mép trái chữ đầu tiên (kể cả khi dòng thụt đầu đoạn) đến mép phải chữ cuối cùng. Dòng cuối đoạn ngắn thì hàng chấm ngắn theo.
- Khoảng trống giữa các đoạn, ảnh và dòng chỉ có khoảng trắng: **không có chấm**.
- Áp dụng cho văn bản thường, tiêu đề và chú thích trong EPUB. TXT: có, nếu TXT dùng chung đường vẽ `TextBlock` (thợ build xác minh; không có thì ghi lại và để sau).

**Cài đặt** (Cài đặt → Chữ → Thước dòng)

| Cài đặt | Giá trị | Mặc định |
|---|---|---|
| Thước dòng | Tắt / Chấm / Gạch đứt | Tắt |
| Vị trí | Dịch xuống từ 0 đến 12 px, bước 1, tính từ vị trí chuẩn (chân chữ + độ sâu phần đuôi chữ của font) | 2 |
| Độ đậm | Nhạt / Vừa | Nhạt |

- "Chấm": điểm 1×1 px (font ≥ 28 px dùng 2×1), cách nhau 4 px. "Gạch đứt": đoạn 3 px, cách 3 px.
- "Nhạt": vẽ bằng mức xám của renderer (`Color::LightGray`), hoặc chấm đen thưa nếu đang ở chế độ chỉ đen trắng. "Vừa": `DarkGray`.
- Bản xem trước trong màn hình cài đặt chữ (`TextSettingsPreview`) phải hiện thước dòng.

**Kỹ thuật**
- Vẽ sau khi vẽ chữ của dòng, trong `PageLine::render`/`TextBlock::render`. Toạ độ x lấy từ `xposArr` của từ đầu và cuối cộng độ rộng từ cuối. Toạ độ y bằng `y + lineAscent + descent + offset`, kẹp lại để **không vượt quá nửa khoảng cách sang dòng kế**.
- Thước dòng **không làm đổi bố cục**, nên **không** đưa vào `ReaderRenderSpec` và không làm mất cache section.
- Phải vẽ đúng ở mọi lượt vẽ (BW và các lượt khử răng cưa xám), không bị nhấp nháy khi lật trang bằng chế độ refresh nhanh.

**Nghiệm thu**
- [ ] So với ảnh tham chiếu: chấm nằm dưới chân chữ, không đè dấu tiếng Việt ở các cỡ chữ nhỏ nhất, mặc định và lớn nhất.
- [ ] Dòng ngắn cuối đoạn và dòng thụt đầu đoạn có độ dài thước đúng.
- [ ] Bật/tắt thước dòng **không** làm hiện "Indexing…" (không dựng lại cache).
- [ ] Thời gian vẽ một trang tăng ≤ 10% so với khi tắt (đo bằng log `renderMs`).

### 6.2 F2 — Lề và giãn dòng

**Hiện trạng CrossPoint**: một giá trị lề chung `screenMargin` (5–40 px, bước 5). Giãn dòng có 7 mức (×1.0, 1.1, 1.2, 1.3, 1.45, 1.6, 1.75). Đã có sẵn giãn đoạn, thụt đầu dòng, căn lề và giãn chữ.

**Thay đổi**

| Cài đặt | Giá trị | Mặc định / chuyển đổi |
|---|---|---|
| Lề trái/phải | 0–80 px, bước 2 | lấy từ `screenMargin` cũ |
| Lề trên/dưới | 0–80 px, bước 2 | lấy từ `screenMargin` cũ |
| Giãn dòng | 100–200%, bước 5 | đổi từ mức cũ: ×1.2 → 120%, ×1.45 → 145%, … |

- Lề trên/dưới là phần thêm vào **ngoài** chỗ dành cho thanh trạng thái, giữ đúng cách tính hiện có ở `EpubReaderActivity` (khoảng dòng 1775–1790).
- Vì kích thước vùng đọc và hệ số giãn dòng đã nằm trong `ReaderRenderSpec`, đổi lề hoặc giãn dòng sẽ **tự dựng lại cache**. Đây là hành vi đã có.
- Tất cả chỗ đang dùng `SETTINGS.screenMargin` (trình đọc EPUB, XTC/TXT nếu có, vùng chọn clipping, xem trước) chuyển sang hai giá trị mới qua hàm trợ giúp `SETTINGS.marginH()` / `SETTINGS.marginV()`.
- Bộ chọn giãn dòng: Trái/Phải tăng giảm 5%, giữ Trái/Phải để nhảy 25%.

**Nghiệm thu**
- [ ] Nâng cấp từ cài đặt cũ không làm đổi bố cục trang đang đọc.
- [ ] Lề trái/phải 0 px vẫn không cắt mất chữ ở mép màn hình (vùng an toàn của panel do `getOrientedViewableTRBL` lo).
- [ ] Giãn dòng 100% và 200% hiển thị đúng; trang đã dựng lại hết khi thoát màn hình cài đặt.
- [ ] Xoay màn hình: lề trái/phải và trên/dưới áp đúng theo hướng mới.

### 6.3 F3 — Màn hình đèn Tuya

**Hành vi**
- Lối vào:
  - Home → **"Đèn"** (một mục mới trên màn hình chính).
  - Gán vào **phím tắt cạnh máy** hoặc nút Home qua thao tác mới **"Mở bảng đèn"**. Gán được ở cả 3 kiểu bấm: chạm, chạm đúp, giữ.
  - Mở từ trình đọc; thoát ra thì về đúng trang đang đọc.
- Màn hình là danh sách tối đa **8 đèn**. Mỗi dòng: tên đèn + trạng thái **Bật / Tắt / …** (đang tải) / **!** (lỗi).
- Điều khiển:
  - Lên/Xuống chọn; **Xác nhận = đảo trạng thái**; chạm vào dòng cũng đảo.
  - Back để thoát.
  - Giữ Xác nhận để làm mới trạng thái tất cả đèn.
- Luồng chạy:
  1. Hiện danh sách ngay từ file cấu hình, trạng thái "…".
  2. Tự kết nối WiFi đã lưu.
  3. Chờ giờ chuẩn (SNTP), tối đa 5 giây.
  4. Lấy token Tuya.
  5. Đọc trạng thái các đèn.
- Bật/tắt: đổi trạng thái trên màn hình ngay lập tức. Nếu Tuya báo lỗi thì trả về trạng thái cũ, hiện "!" và một dòng lỗi ngắn ở chân màn hình. Chỉ làm mới phần màn hình thay đổi (partial refresh).
- Thoát màn hình → tắt WiFi. Không có thao tác trong **3 phút** → tắt WiFi, trạng thái về "…"; bấm phím bất kỳ thì kết nối lại.
- Thiếu hoặc lỗi file cấu hình → màn hình giải thích ngắn bằng tiếng Việt, nêu đường dẫn file cần tạo.

**Cấu hình** — file `/.crosspoint/tuya.json` trên thẻ SD:
```json
{
  "endpoint": "https://openapi.tuyaus.com",
  "access_id": "xxxxxxxxxxxxxxxxxxxx",
  "access_secret": "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx",
  "devices": [
    { "name": "Đèn phòng khách", "id": "bf12ab34cd56ef7890abcd", "code": "switch_led" },
    { "name": "Đèn ngủ",          "id": "bf98cd76ab54ef3210dcba", "code": "switch_1" }
  ]
}
```
- `code` là mã điểm dữ liệu (DP) kiểu bật/tắt. Mặc định `switch_led`; ổ cắm hoặc công tắc thường dùng `switch_1`.
- Thêm đường dẫn này vào danh sách bảo vệ (`src/network/ProtectedPaths.h`), để trang web quản lý file của máy **không đọc, tải hay xóa được** file (điều cấm A4).

**Kỹ thuật** — `TuyaClient` (HTTPS dùng `freeink::SecureHttpClient` có sẵn, HMAC-SHA256 dùng mbedTLS)
- Chữ ký Tuya Cloud: `sign = UPPER(HEX(HMAC-SHA256(secret, client_id + [access_token] + t + nonce + stringToSign)))`. Với lệnh lấy token thì không có `access_token`.
- `stringToSign = METHOD + "\n" + SHA256_hex(body) + "\n" + "" + "\n" + path_with_sorted_query`.
- Header gửi kèm: `client_id`, `sign`, `t` (ms), `sign_method: HMAC-SHA256`, `access_token` (trừ lệnh lấy token), `nonce` (có thể để trống).
- Các API dùng:
  - `GET /v1.0/token?grant_type=1`: lấy token, có `expire_time` (thường 7200 giây). Token giữ trong RAM, lấy lại khi còn < 60 giây hoặc khi Tuya báo token hỏng (mã `1010`).
  - `GET /v1.0/iot-03/devices/{id}/status`: trạng thái. Có thể gộp nhiều thiết bị trong một lệnh nếu API cho phép; thợ build xác minh.
  - `POST /v1.0/iot-03/devices/{id}/commands`, body `{"commands":[{"code":"<code>","value":true|false}]}`.
- Timeout mỗi request 8 giây. Giữ một phiên TLS cho cả màn hình (giống `PluginCatalogActivity`), để tránh bắt tay TLS lặp lại làm phân mảnh heap.
- Không ghi log `access_secret` hay token, kể cả ở mức DEBUG.

**Nghiệm thu**
- [ ] Từ lúc mở màn hình đến lúc thấy trạng thái thật: ≤ 8 giây với WiFi đã lưu.
- [ ] Bật/tắt một đèn: đèn đổi trạng thái ≤ 3 giây sau khi bấm (khi WiFi đã sẵn).
- [ ] Rút mạng hoặc sai khóa → báo lỗi dễ hiểu, không treo, Back vẫn thoát được.
- [ ] `tuya.json` không tải được qua trang File Transfer.
- [ ] Mở từ trình đọc rồi thoát → về đúng trang.

### 6.4 F4 — Tự đồng bộ tiến độ khi ngủ, khi thức dậy và khi mở sách

**Hiện trạng CrossPoint**
- Có **"Sync on Sleep"**: lúc máy vào giấc ngủ, đẩy vị trí lên máy chủ, nhưng **không ghi đè** nếu máy chủ đang xa hơn.
- Có **"Smart sync"** trong lần đồng bộ thủ công: tự quyết đẩy lên hay kéo về theo `ProgressComparison`.

**Thay đổi**
1. **Khi ngủ**: dùng nguyên "Sync on Sleep". Đặt **mặc định Bật** trong bản tùy biến; người dùng vẫn tắt được.
2. **Khi mở sách và khi thức dậy**: thêm **"Tự đồng bộ khi mở sách"** (Cài đặt → Kết nối → KOReader Sync, mặc định **Bật**). Do máy ngủ sâu, thức dậy là khởi động lại và mở lại cuốn đang đọc, nên dùng chung đường mở sách.

**Luồng khi mở sách** (`AutoSyncOnOpen`)
1. Trình đọc hiện trang lưu trên máy như bình thường (**không chờ mạng**, điều cấm A1).
2. Ngay sau lần vẽ đầu tiên, nếu đủ các điều kiện sau thì khởi chạy kéo tiến độ ngầm:
   - đã có tài khoản KOReader Sync,
   - đã có WiFi lưu,
   - pin ≥ 15%,
   - cuốn sách **chưa tự đồng bộ trong phiên mở này**.
3. Kết nối WiFi đã lưu (không hiện màn chọn WiFi), gọi `syncEngine::pull(path, smart=true)`, so sánh bằng `compareProgress`:
   - **Máy chủ xa hơn** → nhảy tới vị trí đó, hiện thông báo nhỏ **"Đã đồng bộ từ Readest"** khoảng 3 giây.
   - **Máy xa hơn** → đẩy lên (lần ngủ trước gửi hụt thì bù lại).
   - **Bằng nhau, hoặc không xác định được** → không làm gì, không báo.
4. Tổng thời gian tối đa **10 giây**. Hết giờ, mất mạng hay lỗi → bỏ qua **im lặng** (chỉ ghi log). Xong thì tắt WiFi.
5. **Không bao giờ tự lùi** (điều cấm A2). Muốn lùi thì dùng đồng bộ thủ công như hiện nay.
6. Trong lúc chạy, thanh trạng thái hiện một ký hiệu nhỏ (ví dụ "⟳"). Người dùng vẫn lật trang được. Nếu đã lật trang trước khi có kết quả thì **bỏ kết quả**, không nhảy.

**Kỹ thuật**
- Chạy trên một task nền. Phần mạng chạy không giữ render lock, như đồng bộ thủ công trên S3/S31. Áp kết quả qua cơ chế "deferred reposition" sẵn có của `EpubReaderActivity`.
- Cờ "đã tự đồng bộ trong phiên này" gắn với đường dẫn sách. Quay về trình đọc từ footnote, cài đặt, màn hình đèn hay đồng bộ thủ công thì **không** kích hoạt lại.
- Nếu đo thấy heap không đủ cho TLS khi Epub còn mở → chuyển sang phương án dự phòng: mở `KOReaderSyncActivity` ở chế độ "auto" với màn hình trạng thái gọn (xem rủi ro R4).

**Nghiệm thu**
- [ ] Đọc tới trang N trên Readest điện thoại → đánh thức máy đọc → trong ≤ 10 giây máy tự nhảy tới đúng vị trí (sai số ≤ 3 dòng, do hạn chế đã biết của XPointer, xem 6.5).
- [ ] Đọc trên máy rồi để máy ngủ → mở Readest trên điện thoại thấy vị trí mới.
- [ ] Không có WiFi → sách mở bình thường, không thông báo lỗi.
- [ ] Thời gian từ bấm mở sách đến lúc trang hiện: tăng ≤ 100 ms so với khi tắt tính năng.
- [ ] Máy chủ đang ở trang thấp hơn → máy **không** lùi.

### 6.5 F5 — Readest (cấu hình, không viết code)

Dùng **plugin Readest chính thức** (Plugin Hub, bản 0.12.26 trở lên). Các bước cho người dùng:
1. Cài đặt → Kết nối → **Plugins = Bật**.
2. Home → Plugins → **Plugin Hub** → Cài **Readest**. Hoặc chép thư mục `readest/` vào `/.crosspoint/plugins/` trên thẻ SD.
3. Mở **File Transfer** trên máy, vào địa chỉ máy hiện ra bằng trình duyệt trên điện thoại → Plugins → thẻ Readest → **Sign in** → duyệt mã trên Readest → **Link Reader**. Để tick "Sync reading progress".
4. Kiểm tra: Cài đặt → KOReader Sync đã trỏ về Readest, Document Matching = **Binary**. Đặt **Sync behavior = Smart** để F4 hoạt động.
5. Sách tải về nằm ở `/Readest/`. Bật **Sync Clippings** nếu muốn highlight 2 chiều.

**Hạn chế đã biết** (theo README plugin): vị trí đẩy từ máy lên Readest có thể **lệch 1–3 dòng** cho tới khi upstream có PR #3424. Thợ build kiểm tra nhánh M4P đã gồm PR này chưa; nếu chưa và PR gọn thì cherry-pick.

**Nghiệm thu**
- [ ] Duyệt, tìm và tải 1 sách EPUB từ Readest Cloud về `/Readest/`.
- [ ] Đồng bộ thủ công 2 chiều chạy đúng.
- [ ] Highlight tạo trên máy hiện trong Readest, và ngược lại.

### 6.7 F7 — Kéo viền chỉnh đèn nền (bổ sung 09/12/2026)

**Hành vi**
- Trong trình đọc, kéo lên/xuống ở **viền trái** để chỉnh **độ sáng**, ở **viền phải** để chỉnh **độ ấm**.
- Vùng viền rộng `max(40 px, 12% chiều rộng)`; bỏ 15% trên và 15% dưới (dành cho cử chỉ menu/Home).
- Chỉ nhận là kéo khi đi dọc ≥ 16 px và dọc ≥ 2 lần ngang. Chạm nhẹ vào viền vẫn lật trang. Vuốt ngang không bị ảnh hưởng.
- Đèn đổi ngay khi kéo. Ô nhỏ "Sáng 65%" / "Ấm 40%" vẽ bằng làm mới một phần, tối đa 4 lần/giây, biến mất 1,5 s sau khi nhả.
- Kéo hết 70% chiều cao màn hình = 100 điểm %. Độ sáng 0 = tắt đèn.
- Lưu `SETTINGS.frontlight*` một lần khi nhả tay. Đồng bộ với bảng đèn có sẵn.

**Cài đặt** — "Kéo viền chỉnh đèn": Tắt / Trái sáng – Phải ấm (mặc định) / Trái ấm – Phải sáng. Ẩn trên máy không có đèn nền.

**Nghiệm thu**
- [ ] Kéo dọc chỉnh đúng đại lượng, đèn đổi ngay; chạm nhẹ vẫn lật trang; không bao giờ lật trang hay mở menu sau một lần kéo.
- [ ] Ghi phần cứng ≤ 1 lần/40 ms; lưu cài đặt 1 lần mỗi lần kéo.

### 6.8 F8 — Cập nhật OTA từ fork (bổ sung 09/12/2026)

**Hành vi**
- Cài đặt → Cập nhật: máy tải `https://tuongsupra.github.io/crosspoint-reader/firmware/ota.json`, gồm version, url, size, sha256 của firmware, bootloader và bảng phân vùng.
- So phiên bản DCNA (`…-dcna.X.Y.Z`):
  - mới hơn **và** bootloader + bảng phân vùng trên máy trùng với bản mới → cho cập nhật;
  - mới hơn nhưng khác bootloader/bảng phân vùng → từ chối, hướng sang **Cài đầy đủ** trên trang web.
- Tải vào phân vùng OTA không đang chạy, băm SHA-256 trên luồng, giữ kiểm tra board tag. Sai → `esp_ota_abort`, máy vẫn chạy bản cũ.
- Cần pin ≥ 30% hoặc đang sạc.
- Thay phần "tắt OTA" của giai đoạn 1. Env gốc vẫn OTA theo upstream.
- Workflow phát hành sinh `firmware/ota.json` (chỉ bản mới nhất; không ghi đè bằng bản cũ hơn).

**Nghiệm thu**
- [ ] Từ 0.5.0 cập nhật OTA lên 0.5.1, giữ nguyên cài đặt.
- [ ] Mất mạng giữa chừng → máy vẫn chạy bản cũ.
- [ ] Bản cần bootloader mới → bị từ chối kèm hướng dẫn.

## 7. Lộ trình và bàn giao

| Giai đoạn | Nội dung | Bàn giao | Cổng nghiệm thu (người dùng thử trên máy) |
|---|---|---|---|
| **0** | Fork, build nguyên bản nhánh M4P; hướng dẫn nạp USB lần đầu và sao lưu CrossPink; cài plugin Readest (F5) | File `.bin` đầy đủ + `firmware.bin` + hướng dẫn nạp | Máy khởi động; đọc 1 cuốn EPUB; WiFi kết nối được; Readest tải sách và sync thủ công OK |
| **1** | F2 lề/giãn dòng + F1 thước dòng | `firmware.bin` (từ đây cập nhật qua thẻ SD được) | Tiêu chí 6.1 + 6.2; ảnh chụp so với ảnh tham chiếu |
| **2** | F4 tự đồng bộ | `firmware.bin` | Tiêu chí 6.4 |
| **3** | F3 Tuya; song song hướng dẫn người dùng tạo project Tuya IoT (phụ lục A) | `firmware.bin` + `tuya.json` mẫu | Tiêu chí 6.3 |
| **4** | F7 kéo viền chỉnh đèn nền + F8 OTA từ fork (`0.5.0`, thử OTA bằng `0.5.1`) | `firmware.bin` + `ota.json` | Tiêu chí 6.7, 6.8 |
| **5** | Merge upstream mới nhất, sửa lỗi nhỏ còn nợ, rà soát toàn bộ, bản 1.0 | `firmware.bin` 1.0 + ghi chú phát hành | Dùng thực tế 3 ngày không lỗi chặn |

**Thứ tự** ưu tiên những gì người dùng dùng hằng ngày (đọc) trước. Tuya để cuối vì phụ thuộc vào việc người dùng tạo tài khoản Tuya IoT, và việc đó làm song song được.

## 8. Kiểm thử

- **Tại môi trường build** (mỗi giai đoạn):
  - build `metalio_eink4_plus_custom` không cảnh báo mới;
  - build cả `metalio_eink4_plus` gốc để chắc không phá upstream;
  - `pio check`;
  - unit test mới trong `test/` cho: chuyển đổi cài đặt cũ sang mới, chữ ký Tuya (so với ví dụ chuẩn của Tuya và một vector tính bằng Python), hàm cắt độ dài thước dòng, logic quyết định tự đồng bộ.
- **Trên máy** (người dùng, theo checklist từng giai đoạn ở mục 6): bật log serial khi cần để gửi về chẩn đoán.
- **Kiểm tra độc lập**: trước khi bàn giao mỗi giai đoạn, một agent review riêng (không tham gia viết code) rà diff.

## 9. Rủi ro và cách giảm

| # | Rủi ro | Khả năng | Ảnh hưởng | Cách giảm |
|---|---|---|---|---|
| R1 | Toolchain RC hoặc nhánh M4P lỗi, build hoặc khởi động không được | Trung bình | Cao | Giai đoạn 0 kiểm chứng trước khi viết code; giữ file CrossPink để nạp lại |
| R2 | Khác bảng phân vùng → nạp qua thẻ SD làm máy không khởi động | Cao nếu làm sai | Cao | Lần đầu bắt buộc nạp USB đầy đủ, có hướng dẫn từng bước và cách quay về CrossPink |
| R3 | Cache và cài đặt CrossPink trên thẻ SD (`/.crosspoint`) xung đột định dạng | Trung bình | Thấp | Hướng dẫn sao lưu rồi xóa `/.crosspoint` trước lần chạy đầu (sách giữ nguyên) |
| R4 | Không đủ heap để TLS chạy ngầm khi sách đang mở | Thấp (S31 có PSRAM) | Trung bình | Đo ở giai đoạn 2; dự phòng bằng màn hình sync rút gọn |
| R5 | Data center Tuya của tài khoản không phải `tuyaus` | Trung bình | Thấp | `endpoint` cấu hình được; phụ lục A hướng dẫn xem đúng data center trong Tuya IoT |
| R6 | Gói Tuya IoT Core miễn phí phải gia hạn định kỳ → hết hạn thì đèn báo lỗi | Cao (theo thời gian) | Trung bình | Màn hình hiện rõ lỗi "hết quyền API"; phụ lục A ghi cách gia hạn |
| R7 | Lệch 1–3 dòng khi đẩy tiến độ lên Readest | Đã biết | Thấp | Kiểm tra hoặc cherry-pick PR #3424 |
| R8 | Upstream đổi mạnh các file có "móc", merge khó | Trung bình | Trung bình | Móc nhỏ, code ở file riêng, merge upstream ở giai đoạn 4 và định kỳ |

## 10. Quyết định do tech lead tự chốt (người dùng kiểm tra lại)

1. Thước dòng: 3 cài đặt (kiểu, vị trí, độ đậm), mặc định **Tắt**.
2. Lề 0–80 px bước 2; giãn dòng 100–200% bước 5. **Không** làm thêm giãn từ (giãn chữ đã có sẵn).
3. Tuya: tối đa 8 đèn, chỉ bật/tắt, WiFi tự tắt sau 3 phút không thao tác, file cấu hình trên thẻ SD được bảo vệ khỏi trang web.
4. Tự đồng bộ: mặc định **Bật** cả khi ngủ lẫn khi mở sách; pin dưới 15% thì bỏ qua; tối đa 10 giây; lỗi thì im lặng.
5. Repo fork riêng, môi trường build riêng, mọi tính năng có cờ để tắt.

## 11. Còn để lại cho thợ build

- Cách vẽ màu xám cụ thể theo từng lượt vẽ của renderer.
- API trạng thái Tuya có gộp nhiều thiết bị được không.
- TXT có dùng chung `TextBlock` không.
- Vị trí đặt mục "Đèn" trên Home theo giao diện M4P.
- Ký hiệu đang đồng bộ trên thanh trạng thái.

---

## Phụ lục A — Chuẩn bị Tuya (người dùng làm song song)

1. Đăng ký tài khoản tại **iot.tuya.com** → Cloud → Development → **Create Cloud Project**:
   - loại *Smart Home*;
   - **Data Center** chọn trùng nơi tài khoản app Smart Life/Tuya Smart đang dùng;
   - ghi lại endpoint tương ứng.
2. Trong project: tab **Devices → Link App Account** → quét QR bằng app Smart Life/Tuya Smart để liên kết các bóng đèn.
3. Ghi lại **Access ID** và **Access Secret** (tab Overview), và **Device ID** của từng đèn (tab Devices).
4. Kiểm tra **Service API** đã có *IoT Core* (gói dùng thử miễn phí; ghi lại ngày hết hạn để gia hạn).
5. Điền vào `tuya.json` (mẫu ở mục 6.3) và chép vào `/.crosspoint/tuya.json` trên thẻ SD.

## Phụ lục B — Tham chiếu mã nguồn đã khảo sát

- Lề: `src/activities/reader/EpubReaderActivity.cpp` (614, 686, 734, 1775–1790, 2529); `TextSettingsActivity.cpp` (460–496); `TextSettingsPreview.cpp` (85–103).
- Giãn dòng: `src/ReaderLineSpacing.h`, `CrossPointSettings.cpp` (240, 353, 374).
- Cache theo spec: `lib/Epub/Epub/ReaderRenderSpec.h`.
- Vẽ dòng: `lib/Epub/Epub/Page.h` (`PageLine`), `blocks/TextBlock.cpp` (`TextBlock::render`, dòng 234).
- Sync: `src/sync/SyncEngine.h`, `SyncOnSleep.cpp`, `src/activities/reader/KOReaderSyncActivity.cpp` (smart sync, dòng 257–280), `EpubReaderActivity::prepareForSleep` (≈3559).
- Nút tắt: `src/HomeButtonSettings.h` (Home và phím tắt cạnh M4P).
- Plugin: `docs/sd-plugins.md`; plugin Readest: `crosspoint-plugin-hub/release-assets/readest/0.12.26/`.
