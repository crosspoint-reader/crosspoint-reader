# Môi trường build và test (máy Windows của chủ dự án)

Toolchain ESP32-S31 (pioarduino 61.04.00-RC1) và bộ test gtest chạy ổn nhất trên Linux. Trên Windows dùng **WSL2 + Ubuntu 24.04**. Agent làm theo các bước dưới **một lần**, ghi kết quả vào báo cáo Phase 0.

## 1. WSL2 (chủ dự án làm, cần quyền quản trị)

PowerShell (Run as Administrator):

```powershell
wsl --install -d Ubuntu-24.04
```

Khởi động lại máy, mở "Ubuntu 24.04", tạo user Linux. Trong Antigravity mở repo **bên trong WSL** (`\\wsl$\Ubuntu-24.04\home\<user>\crosspoint-reader`) hoặc dùng terminal WSL cho mọi lệnh build.

## 2. Gói hệ thống (trong Ubuntu)

```bash
sudo apt update
sudo apt install -y git python3 python3-pip python3-venv cmake g++ ninja-build nodejs npm clang-format zip
node --version   # cần >= 20; nếu thấp hơn: curl -fsSL https://deb.nodesource.com/setup_20.x | sudo -E bash - && sudo apt install -y nodejs
```

Repo dùng clang-format 21 (`.github/workflows/ci.yml`). Nếu `clang-format --version` < 21, cài bằng `pip install --user "clang-format==21.*"`.

## 3. Clone repo (nếu chưa có trong WSL)

```bash
cd ~
git clone -b m4p-custom https://github.com/tuongsupra/crosspoint-reader
cd crosspoint-reader
git submodule update --init --recursive
```

## 4. PlatformIO (giống hệt CI)

```bash
python3 -m venv ~/.venv-pio && source ~/.venv-pio/bin/activate
pip install -U uv
uv pip install -U https://github.com/pioarduino/platformio-core/archive/refs/tags/v6.2.0.zip
uv pip install -U "littlefs-python>=0.16.0" "fatfs-ng>=0.1.14" "pyyaml>=6.0.2" \
  "rich-click>=1.8.6" "zopfli>=0.2.2" "intelhex>=2.3.0" "rich>=14.0.0" "urllib3<2" \
  "cryptography>=45.0.3" "certifi>=2025.8.3" "ecdsa>=0.19.1" "bitstring>=4.3.1" \
  "reedsolo>=1.5.3,<1.8" "esp-idf-size>=2.0.0" "esp-coredump>=1.14.0" pytest
pio pkg install -e metalio_eink4_plus_custom
uv pip install --python ~/.platformio/penv/bin/python "pioarduino==6.2.0"
```

Mỗi lần mở terminal mới: `source ~/.venv-pio/bin/activate`.

## 5. Kiểm tra môi trường

```bash
DCNA_VERSION=0.0.1 pio run -e metalio_eink4_plus_custom 2>&1 | tail -20
# Kỳ vọng: "DCNA build version: 2.1.0-dcna.0.0.1", "[SUCCESS]", dòng "Flash: [...]"
cmake -S test -B build/test && cmake --build build/test -j2 && ctest --test-dir build/test -j2 | tail -3
python3 -m pytest test/dcna -q
(cd flasher && npm ci && npm test)
```

## 6. Nạp thử từ WSL (không bắt buộc)

Cách nạp chuẩn là **trang web** (GitHub Pages). Chỉ khi trang web không dùng được mới nạp bằng `esptool` từ Windows (WSL không thấy cổng USB nếu chưa cài `usbipd-win`). Agent không tự nạp vào máy: chỉ chủ dự án cắm máy và nạp.

## 7. Log serial khi cần chẩn đoán

Bản `metalio_eink4_plus` bật `ENABLE_SERIAL_LOG` và `CROSSPOINT_WAIT_FOR_USB_SERIAL`. Trên Windows có thể xem log bằng trang https://espressif.github.io/esptool-js/ (tab Console, 115200) hoặc PuTTY. Chủ dự án chép log gửi agent khi được yêu cầu.

## 8. Sửa lỗi: Antigravity không kết nối được WSL

Triệu chứng: hộp lỗi *Could not establish connection to WSL distro "Ubuntu-24.04"*; Output → *Remote - WSL* có `Error resolving authority` / `Failed parsing install script output` và nhiều ký tự `NUL`.

1. Đóng Antigravity. Trong PowerShell chạy:
   ```powershell
   wsl --update
   wsl --shutdown
   wsl -l -v                          # Ubuntu-24.04, VERSION 2
   wsl -d Ubuntu-24.04 -- echo OK     # phải in OK
   ```
   Mở lại Antigravity và chọn workspace `crosspoint-reader [WSL: Ubuntu-24.04]`. Cách này đã sửa được lỗi trên máy chủ dự án (09/12/2026).
2. Nếu vẫn lỗi: `wsl --set-default Ubuntu-24.04` và `setx WSL_UTF8 1`, đóng hẳn PowerShell và Antigravity rồi mở lại.
3. Nếu vẫn lỗi: mở thư mục `\\wsl.localhost\Ubuntu-24.04\home\<user>\crosspoint-reader` không qua Remote-WSL. Mọi lệnh build/test/git chạy trong Ubuntu bằng
   `wsl -d Ubuntu-24.04 --cd ~/crosspoint-reader -- bash -lc "source ~/.venv-pio/bin/activate 2>/dev/null; <lệnh>"`.

## 9. Sửa lỗi: "Lost connection to the language server" khi đang build

Nguyên nhân thường gặp: WSL hết RAM vì chạy nhiều lệnh nặng cùng lúc (`ctest`, `npm ci`, `pio`), Linux tắt bớt tiến trình, kéo theo server của Antigravity trong WSL.

1. **Xác nhận** (trong terminal Ubuntu):
   ```bash
   free -h
   sudo dmesg | grep -iE "out of memory|oom-kill" | tail -5
   ```
   Có dòng `Out of memory` / `oom-kill` thì đúng là hết RAM.
2. **Cấp thêm RAM và swap cho WSL.** Tạo file `C:\Users\<tên>\.wslconfig` (mở Notepad, lưu với "All files" để không thành `.txt`):
   ```ini
   [wsl2]
   memory=8GB
   swap=8GB
   processors=4
   ```
   Máy 8 GB RAM thì đặt `memory=5GB`; máy 16 GB đặt `8GB`; máy 32 GB đặt `12GB`.
   Rồi PowerShell: `wsl --shutdown`, mở lại Antigravity.
3. **Chạy lệnh nặng tuần tự, giới hạn `-j2`** (rule `dcna-00-core` đã yêu cầu agent làm vậy).
4. Mở lại hội thoại cũ và bảo agent: "Kết nối vừa bị ngắt. Kiểm tra bước nào đã xong (`git status`, thư mục `build/`, `.pio/`), chạy tiếp từ bước dở dang, mỗi lần một lệnh nặng."
