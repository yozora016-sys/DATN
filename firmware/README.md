# Firmware

Cần NCS v3.3.1 (`E:/ncs`). Trong Git Bash: `source firmware/ncs-env.sh`, rồi `cd /e/ncs/v3.3.1`.

| Board | Lệnh build |
|---|---|
| Dongle (Pro Micro nRF52840) | `west build -p -b promicro_nrf52840/nrf52840 -d E:/DATN/firmware/dongle/build E:/DATN/firmware/dongle` |
| Chuột (nRF54L15) | `west build -p -b datn_mouse/nrf54l15/cpuapp -d E:/DATN/firmware/mouse/build E:/DATN/firmware/mouse -- -DBOARD_ROOT=E:/DATN/firmware/mouse` |

Nạp: `west flash -d <thư mục build>` (J-Link qua J1 cho chuột).
Dongle bản `promicro_nrf52840/nrf52840` nạp qua SWD; nếu dùng bootloader UF2 thì build với `promicro_nrf52840/nrf52840/uf2` và chép `zephyr.uf2`.

Chuột cần khóa ký `firmware/mouse/keys/mouse_sign.pem` (không commit). Tạo mới:
`python E:/ncs/v3.3.1/bootloader/mcuboot/scripts/imgtool.py keygen -k firmware/mouse/keys/mouse_sign.pem -t ed25519`.
Mất khóa này thì không OTA được nữa, phải nạp lại bằng J-Link.

## Sử dụng
- Lần đầu: cắm dongle (LED sáng 60 s = đang nhận ghép cặp), giữ PHẢI + GIỮA 3 s trên chuột.
- Giữ TRÁI + PHẢI + GIỮA 3 s: đổi 2.4G <-> BLE. Ở BLE, PHẢI + GIỮA 3 s xóa bond và quảng bá lại.
- Giữ TRÁI + GIỮA 1 s: đổi mức DPI.
- Web cấu hình/OTA: mở `web/index.html` bằng Chrome/Edge (WebHID và Web Bluetooth cần `localhost` hoặc https, ví dụ `python -m http.server` trong thư mục `web/`).
