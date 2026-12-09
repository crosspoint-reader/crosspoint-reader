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
cmake -S test -B build/test && cmake --build build/test -j && ctest --test-dir build/test -j | tail -3
python3 -m pytest test/dcna -q
(cd flasher && npm ci && npm test)
```

## 6. Nạp thử từ WSL (không bắt buộc)

Cách nạp chuẩn là **trang web** (GitHub Pages). Chỉ khi trang web không dùng được mới nạp bằng `esptool` từ Windows (WSL không thấy cổng USB nếu chưa cài `usbipd-win`). Agent không tự nạp vào máy: chỉ chủ dự án cắm máy và nạp.

## 7. Log serial khi cần chẩn đoán

Bản `metalio_eink4_plus` bật `ENABLE_SERIAL_LOG` và `CROSSPOINT_WAIT_FOR_USB_SERIAL`. Trên Windows có thể xem log bằng trang https://espressif.github.io/esptool-js/ (tab Console, 115200) hoặc PuTTY. Chủ dự án chép log gửi agent khi được yêu cầu.
