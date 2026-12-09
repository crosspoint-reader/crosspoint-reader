# Ghi chú kỹ thuật Phase 0

## 1. Cách đặt số phiên bản

- Env gốc `metalio_eink4_plus` định nghĩa `-DCROSSPOINT_VERSION=\"${crosspoint.version}-metalio_eink4_plus\"` trong `build_flags` (`platformio.ini`, khối `[env:metalio_eink4_plus]`).
- Env `metalio_eink4_plus_custom` kế thừa toàn bộ, rồi pre-script `scripts/dcna/dcna_version.py` đăng ký một **build middleware**: với mỗi file nguồn có chữ `CROSSPOINT_VERSION`, script clone env, **xóa** mọi định nghĩa cũ và thêm `2.1.0-dcna.<DCNA_VERSION>`. Cách làm giống `scripts/git_branch.py` của upstream.
- Các file dùng macro: 9 file trong `src/`, `lib/hal/HalSystem.cpp:188`, `freeink-sdk/libs/network/Opds/src/OpdsImplicitAuth.cpp:74`. Reviewer Giai đoạn 0 cho rằng builder của thư viện thừa hưởng middleware; **Task 0.2 kiểm chứng điều này bằng `strings`**.
- Nếu một file thư viện vẫn nhận định nghĩa cũ: cách chắc chắn là sửa thêm `CPPDEFINES` trong env của library builder qua `env.AddPreAction`/`env.Replace` ở post-script, hoặc giữ middleware và thêm `build_unflags` đúng dạng chuỗi. Viết test pytest cho hàm thuần trước.

## 2. Bộ nạp và offset

| File | Offset | Ghi khi |
|---|---|---|
| bootloader.bin | 0x2000 | Cài đầy đủ |
| partitions.bin | 0x8000 | Cài đầy đủ |
| boot_app0.bin (otadata) | 0xe000 | Cài đầy đủ + Cập nhật |
| firmware.bin | 0x10000 | Cài đầy đủ + Cập nhật |

- Cài đầy đủ = `eraseFlash()` toàn bộ rồi ghi 4 file. Cập nhật = ghi 2 file, nhưng chỉ khi bảng phân vùng **và** bootloader trên máy trùng với bản phát hành (`updateBlockReason` trong `flasher/core.js`).
- Mọi file được tải và kiểm SHA-256 **trước** khi xóa flash. Mỗi lần ghi được kiểm MD5 (`calculateMD5Hash`); bản sao lưu được so MD5 với máy (`flashMd5sum`).

## 3. Workflow phát hành

- Kích hoạt: push lên `m4p-custom` có thay đổi `docs/dcna/CHANGELOG.md`, hoặc `workflow_dispatch`. Lưu ý: chạy tay chỉ hiện trên GitHub khi file workflow có trên **nhánh mặc định** (`develop`), nên thực tế dùng cách sửa CHANGELOG.
- Version lấy từ mục `## X.Y.Z` đầu tiên của CHANGELOG.
- Thứ tự: build → test host → đóng gói → cập nhật gh-pages → tạo Release (bỏ qua nếu đã có).
- Chạy lại an toàn: chỉ bỏ qua khi tag **và** `gh-pages/firmware/index.json` đều đã có version.
- Chưa kiểm chứng trên GitHub, cần xem trong lần chạy đầu:
  1. push gh-pages từ `git worktree` có nhận credential của `actions/checkout@v6` không;
  2. push bằng `GITHUB_TOKEN` có kích hoạt build Pages không. Nếu không, chủ dự án bấm "Save" lại ở Settings → Pages, hoặc thêm bước gọi `gh api repos/:owner/:repo/pages/builds -X POST`.

## 4. Chế độ nạp của ESP32-S31

- esptool-js tự reset vào ROM bootloader qua cổng USB Serial/JTAG nếu firmware đang chạy để cổng đó hoạt động. CrossPink/CrossPoint có thể dùng USB OTG (TinyUSB, cho chế độ USB Drive) thay vì USB Serial/JTAG. Khi đó cần vào chế độ nạp bằng tay.
- Phím BOOT là GPIO61 (phím Xác nhận). Nguồn máy do chip công tắc nguồn quản lý (`freeink-sdk/docs/metalio-eink4-plus-support.md`, mục power). Cách tắt/bật khi giữ BOOT phải **thử trên máy thật** và ghi lại.

## 5. Readest

- Plugin chính thức: `crosspoint-plugin-hub/release-assets/readest/<ver>/` (`device.json` duyệt `https://web.readest.com/api/crosspoint/books`, tải về `/Readest`).
- Đăng nhập chỉ làm trên trang web của máy (File Transfer → Plugins → Readest → Sign in). Plugin tự trỏ KOReader Sync về `/api/crosspoint` của Readest, đặt Document Matching = Binary.
- Hạn chế đã biết: vị trí đẩy từ máy lên Readest lệch 1–3 dòng cho tới khi upstream có PR #3424.
