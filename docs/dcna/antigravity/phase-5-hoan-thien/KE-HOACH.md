# Kế hoạch Phase 5 — Hoàn thiện → dcna-v1.0.0

**Nhánh:** `dcna/phase-5` từ `origin/m4p-custom`.

---

### Task 4.1 — Khảo sát upstream (không sửa code)

- [ ] `git remote add upstream https://github.com/crosspoint-reader/crosspoint-reader` (nếu chưa có), rồi `git fetch upstream feat-metalio-eink4plus develop`.
- [ ] Kiểm tra nhánh M4P đã vào `develop` chưa: `git branch -r --contains <commit M4P mới nhất>`, hoặc đọc PR liên quan. Chọn nguồn merge và ghi lý do.
- [ ] `git log --oneline origin/m4p-custom..upstream/<nguồn> | wc -l` và danh sách tóm tắt.
- [ ] `git merge-tree` hoặc thử merge trên nhánh nháp để liệt kê file xung đột.
- [ ] Tìm tính năng trùng: grep upstream cho `marginH|lineGuide|guideDot|autoSync|syncOnOpen|Tuya`. Có trùng → **dừng, báo chủ dự án**.
- [ ] Kiểm tra lại ổn định thiết bị: upstream có cập nhật toolchain (pioarduino) hoặc bootloader không? Nếu có, bản 1.0.0 cần **Cài đầy đủ** thay vì Cập nhật (trang nạp tự chặn Cập nhật nhờ so bootloader). Ghi vào ghi chú phát hành.

### Task 4.2 — Merge upstream

- [ ] `git merge upstream/<nguồn>` trên `dcna/phase-5`. Giải quyết xung đột theo `GHI-CHU-KY-THUAT.md` mục 1.
- [ ] Build 2 env + toàn bộ test. Sửa lỗi phát sinh, mỗi sửa một commit.
- [ ] Kiểm tra lại cài đặt của bản 0.5.0 nạp vào bản mới không mất. Lấy `settings.json` mẫu từ máy chủ dự án, hoặc viết test chuyển đổi với JSON mẫu.

### Task 4.3 — Sửa 8 lỗi nhỏ còn nợ (mỗi lỗi: test trước → sửa → commit)

| # | Lỗi | Test / cách kiểm |
|---|---|---|
| 1 | Cập nhật ghi otadata trước firmware | pytest: `manifest["update"]` có thứ tự `firmware.bin` rồi `boot_app0.bin`; node test: `runPlan(update)` ghi `0x10000` trước `0xe000` |
| 2 | Khôi phục chỉ kiểm kích thước | node test `checkRestoreImage(bytes)`: byte `0x2000 == 0xE9` và chip id tại `0x200C..0x200D == 32`, sai thì lỗi tiếng Việt; chỉ cần đọc 16 byte đầu tại 0x2000 từ `File.slice` |
| 3 | `selectRelease` không xử lý lỗi; chọn phiên bản được khi đang nạp | tách hàm thuần nếu được; kiểm bằng Playwright: manifest 404 → báo lỗi, nút hành động khóa; radio bị disable khi busy |
| 4 | `boot_app0.bin` tìm bằng `find \| head` | workflow lấy đường dẫn từ `pio pkg list -e … ` hoặc từ thư mục framework của env (`~/.platformio/packages/framework-arduinoespressif32*`) và kiểm tra đúng 1 kết quả |
| 5 | Workflow thiếu `permissions: contents: read` cấp workflow | `yaml.safe_load` + kiểm tra khóa; job publish vẫn `contents: write` |
| 6 | Danh sách phiên bản dựng bằng `innerHTML` | dùng `createElement`/`textContent`; Playwright: ghi chú có `<b>` hiển thị như văn bản |
| 7 | Báo sao lưu xong ngay khi `a.click()`; chưa revoke URL | đổi thông báo thành "Đã tạo file sao lưu, kiểm tra thư mục Tải về (đúng 16 384 KB)"; `URL.revokeObjectURL` sau khi tải |
| 8 | CHANGELOG version không kiểm tra mới hơn | pytest: `is_newer("0.4.9", ["0.5.0"]) is False`; workflow dừng với lỗi rõ nếu version không mới hơn bản mới nhất trên gh-pages |

### Task 4.4 — Hồi quy và tài liệu

- [ ] Chạy toàn bộ `QUY-TAC-CHUNG.md` mục 5. Ghi kích thước firmware 0.5.0 → 1.0.0.
- [ ] Thử OTA trên máy: từ 0.5.0, Cài đặt → Kiểm tra cập nhật → lên 1.0.0, giữ nguyên cài đặt.
- [ ] Viết lại `docs/dcna/HUONG_DAN.md` thành bản hoàn chỉnh. Mỗi tính năng: dùng thế nào, cài đặt nằm đâu, lỗi thường gặp.
- [ ] `docs/dcna/README.md`: cách merge upstream lần sau (các file có móc DCNA, lệnh kiểm tra).
- [ ] CHANGELOG `## 1.0.0`: tóm tắt toàn bộ tính năng, và ghi rõ cần **Cài đầy đủ** hay **Cập nhật**.

### Task 4.5 — Phát hành và nghiệm thu

- [ ] Báo cáo; chờ "push"; theo dõi workflow; kiểm tra trang nạp hiện 1.0.0.
- [ ] Hướng dẫn chủ dự án chạy toàn bộ checklist `KIEM-TRA.md` mục B (bản 1.0 dùng thực tế 3 ngày).
