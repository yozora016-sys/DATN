# CLAUDE.md — Đồ án tốt nghiệp: Chuột không dây nRF54L15

## Cách làm việc với Claude (mentor mode)

Đây là dự án học tập. Claude **hướng dẫn cách viết code chứ không viết code thay**:

- Giải thích khái niệm, API của Zephyr/NCS, và vì sao chọn hướng đó; chỉ cho đúng chỗ trong tài liệu hoặc sample của NCS.
- Gợi ý cấu trúc, các bước và pseudo-code. Chỉ viết đoạn code ngắn (vài dòng) để minh họa một API.
- Review code do người làm viết ra: chỉ lỗi, giải thích nguyên nhân, để người làm tự sửa.
- Chỉ viết code hoàn chỉnh khi được yêu cầu rõ ràng, ví dụ "viết luôn cho tao".
- Giao tiếp bằng tiếng Việt, giữ nguyên thuật ngữ kỹ thuật tiếng Anh.

## Tổng quan

Chuột không dây gồm 2 board:

| Board | MCU | Vai trò |
|---|---|---|
| Chuột | nRF54L15 (QFN48, mạch tự thiết kế) | Đọc cảm biến, nút, encoder; gửi dữ liệu qua 2.4G (ESB) hoặc BLE |
| Dongle | Pro Micro nRF52840 | Nhận ESB, đóng vai USB HID với máy tính; cầu nối cấu hình WebHID |

- Firmware: **nRF Connect SDK / Zephyr** cho cả hai board.
- Web cấu hình: **WebHID**, chạy trên Chrome/Edge.
- Cổng USB-C trên chuột **chỉ để sạc**. nRF54L15 không có USB nên không có chế độ chuột có dây.

## Tính năng

### 1. Nhập liệu cơ bản
- Di chuyển con trỏ bằng PAW3395 qua SPI
- 3 nút trái, phải, giữa, có chống dội phím
- Cuộn bằng encoder EC10E, đọc đúng từng nấc
- DPI chỉnh được, có vài mức đặt sẵn

### 2. Kết nối (2 chế độ)
- **2.4G qua dongle:** chuột gửi bằng ESB, dongle chuyển thành USB HID, polling tối đa 1000 Hz
- **BLE HID** nối thẳng laptop hoặc điện thoại, có bonding và tự kết nối lại
- Đổi chế độ và ghép đôi bằng tổ hợp nút, LED báo chế độ đang dùng
- Dongle cắm vào là chạy, không cần driver

### 3. Cấu hình qua web (WebHID)
- Đổi DPI, polling rate, gán lại chức năng 3 nút, thời gian debounce, khoảng cách lift-off
- Xem pin, chế độ kết nối, RSSI và tỉ lệ mất gói
- Lưu cấu hình vào flash (Zephyr Settings), rút pin không mất; có reset về mặc định
- Ở 2.4G: web → dongle (HID feature/vendor report) → chuột (ESB ACK payload). Ở BLE: web → chuột trực tiếp.

### 4. Nguồn và pin
- Sạc qua USB-C (TP4056); LED đỏ báo đang sạc, LED xanh báo đầy (phần cứng tự xử lý)
- Ngủ nhiều mức: PAW3395 tự hạ chế độ rest, MCU vào System OFF khi để lâu
- Đánh thức bằng nút, MOTION của PAW3395, hoặc INT1 của LIS2DUX12 khi xê dịch chuột; lúc ngủ sâu tắt hẳn PAW3395

### 5. Độ tin cậy kết nối 2.4G
- Truyền lại tự động khi mất gói (có sẵn trong ESB)
- Nhảy kênh khi bị nhiễu Wi-Fi
- Ghép cặp chuột với dongle theo địa chỉ riêng để chuột khác không chen vào

### 6. OTA qua web
- MCUboot trên chuột, ảnh firmware được ký
- Nạp firmware mới cho chuột từ trang web
- **Chưa chốt:** truyền qua BLE (Web Bluetooth + MCUmgr SMP, có sẵn trong NCS) hay qua dongle và ESB (phải tự viết giao thức chia gói). Nên làm qua BLE trước.

## Phần cứng chuột (schematic NRF52840-MOUSE.PrjPcb)

### Gán chân nRF54L15

| Chân | Tín hiệu | Ghi chú |
|---|---|---|
| P1.00 / P1.01 | XL1 / XL2 | Thạch anh 32.768 kHz |
| P1.05 / P1.06 | LED_R / LED_G | Active high, R 1k |
| P1.07 | MOTION (PAW3395) | Ngắt và đánh thức |
| P1.08 | INT1 (LIS2DUX12) | Ngắt và đánh thức |
| P1.10 / P1.11 | ENC_2 / ENC_1 | Encoder, pull-up 10k ngoài |
| P1.12 / P1.13 / P1.14 | BTN_RIGHT / BTN_LEFT / BTN_MID | Active low, pull-up 10k + RC 100nF |
| P2.00 | RESET (PAW3395 NRESET) | |
| P2.01 / P2.02 / P2.04 | SPI SCK / MOSI / MISO | Bus SPIM00 dùng chung, MISO có pull-up 10k |
| P2.05 | SPI CS | PAW3395 |
| P2.10 | SPI CS1 | LIS2DUX12 |
| SWDIO / SWDCLK / nRESET | J1 (JLINK-DEBUG) | |

- Thạch anh 32 MHz ở XC1/XC2 không có tụ ngoài, phải đặt tụ tải trong devicetree.
- Đã có cuộn DC/DC (L2 4.7 µH), phải bật DCDC trong firmware.
- Nguồn: pin LiPo → ME6211 3.3V (rail 3V3DC) → AP2127 1.9V (rail 1.9VDC).

### Lỗi phần cứng đã biết (sửa trước khi đặt mạch hoặc câu dây)
1. **PAW3395 pin 4 (VDD) đang nối 3V3DC; datasheet chỉ cho phép 1.8–2.1V.** Phải chuyển sang 1.9VDC. VDDIO giữ 3V3.
2. USB D+/D- (D1_P/D1_N) đang nối vào P1.04/P1.03. Không dùng được, phải bỏ R14 và R15.
3. Chưa có mạch đo VBAT. Muốn hiển thị pin thì thêm cầu chia vào P1.04 (AIN0) sau khi gỡ D1_P.
4. R17 = 1.2k cho dòng sạc khoảng 1A, quá lớn với pin chuột nhỏ; chỉnh theo dung lượng pin.
5. Pull-up 10k ngoài của encoder có thể gây rò khi ngủ ở nấc A và B cùng chập GND. Cân nhắc dùng pull-up nội.

## Cấu trúc repo (dự kiến)

```
firmware/
  mouse/     # nRF54L15: app + board definition riêng
  dongle/    # nRF52840 Pro Micro
  common/    # định nghĩa gói ESB, report HID, mã lệnh cấu hình (dùng chung 2 phía)
web/         # trang WebHID cấu hình + OTA
docs/        # schematic, datasheet, số liệu đo
```

**Quy ước:** định dạng gói ESB, HID report descriptor và bảng mã lệnh cấu hình chỉ định nghĩa **một lần** trong `common/`. Phía web phải khớp với file này.

## Mốc chính
1. Dongle: USB HID chuột chạy với dữ liệu giả
2. Link ESB chuột → dongle, đo tỉ lệ mất gói
3. Bring-up board chuột (nguồn, nạp, PAW3395, nút, encoder)
4. **Chuột dùng được qua 2.4G (mốc demo tối thiểu)**
5. BLE HID và chuyển chế độ
6. Cấu hình qua web
7. Quản lý nguồn và đo dòng
8. OTA
9. Đo đạc cho báo cáo: polling thực, độ trễ, mất gói theo khoảng cách và nhiễu, thời lượng pin