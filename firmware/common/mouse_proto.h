/*
 * Định nghĩa dùng chung cho chuột (nRF54L15), dongle (nRF52840) và trang web.
 * Mọi định dạng gói ESB, HID report descriptor và mã lệnh cấu hình chỉ nằm ở đây.
 * web/index.html phải khớp với file này.
 */
#ifndef MOUSE_PROTO_H_
#define MOUSE_PROTO_H_

#include <stdint.h>

#define FW_VERSION 1

/* ---------------- HID ---------------- */

#define HID_REPORT_ID_MOUSE  1
#define HID_REPORT_ID_CONFIG 2
#define HID_MOUSE_REPORT_LEN 6   /* không tính report ID */
#define HID_CONFIG_REPORT_LEN 31 /* không tính report ID */

/* Collection 1: chuột (5 nút, X/Y 16-bit, wheel 8-bit).
 * Collection 2: vendor page 0xFF00, feature report 31 byte cho WebHID
 * (tách top-level collection riêng để OS không khóa như với chuột).
 */
#define MOUSE_HID_REPORT_DESC {                                              \
	0x05, 0x01, 0x09, 0x02, 0xA1, 0x01,                                  \
	0x85, HID_REPORT_ID_MOUSE,                                           \
	0x09, 0x01, 0xA1, 0x00,                                              \
	0x05, 0x09, 0x19, 0x01, 0x29, 0x05, 0x15, 0x00, 0x25, 0x01,          \
	0x95, 0x05, 0x75, 0x01, 0x81, 0x02,                                  \
	0x95, 0x01, 0x75, 0x03, 0x81, 0x01,                                  \
	0x05, 0x01, 0x09, 0x30, 0x09, 0x31,                                  \
	0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75, 0x10, 0x95, 0x02,          \
	0x81, 0x06,                                                          \
	0x09, 0x38, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x01,          \
	0x81, 0x06,                                                          \
	0xC0, 0xC0,                                                          \
	0x06, 0x00, 0xFF, 0x09, 0x01, 0xA1, 0x01,                            \
	0x85, HID_REPORT_ID_CONFIG,                                          \
	0x09, 0x02, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08,                \
	0x95, HID_CONFIG_REPORT_LEN, 0xB1, 0x02,                             \
	0xC0 }

/* Bit nút trong HID report */
#define HID_BTN_LEFT    0x01
#define HID_BTN_RIGHT   0x02
#define HID_BTN_MIDDLE  0x04
#define HID_BTN_BACK    0x08
#define HID_BTN_FORWARD 0x10

struct __attribute__((packed)) hid_mouse_report {
	uint8_t buttons;
	int16_t x;
	int16_t y;
	int8_t wheel;
};

/* ---------------- Cấu hình (feature report 2) ----------------
 * Web gửi:    [cmd, payload...]           (31 byte)
 * Web đọc về: [cmd, status, payload...]   (31 byte)
 * Ở 2.4G dongle chuyển lệnh sang chuột qua ESB ACK payload rồi trả về
 * khi chuột trả lời; trong lúc chờ status = CFG_ST_BUSY.
 */
enum cfg_cmd {
	CFG_CMD_GET_CONFIG = 0x01,
	CFG_CMD_SET_CONFIG = 0x02, /* payload: struct mouse_config, lưu luôn vào flash */
	CFG_CMD_RESET_DEFAULT = 0x03,
	CFG_CMD_GET_STATUS = 0x04, /* trả struct mouse_status */
};

enum cfg_status {
	CFG_ST_OK = 0,
	CFG_ST_BUSY = 1,
	CFG_ST_ERROR = 2,
	CFG_ST_NO_LINK = 3,
};

/* Chức năng gán cho nút vật lý */
enum btn_func {
	BTN_FUNC_NONE = 0,
	BTN_FUNC_LEFT,
	BTN_FUNC_RIGHT,
	BTN_FUNC_MIDDLE,
	BTN_FUNC_BACK,
	BTN_FUNC_FORWARD,
	BTN_FUNC_COUNT,
};

#define DPI_PRESET_COUNT 4

struct __attribute__((packed)) mouse_config {
	uint16_t dpi[DPI_PRESET_COUNT]; /* 50..26000, bước 50 */
	uint8_t dpi_idx;
	uint16_t poll_hz;               /* 125/250/500/1000 (chỉ 2.4G) */
	uint8_t btn_map[3];             /* nút vật lý TRÁI, PHẢI, GIỮA -> enum btn_func */
	uint8_t debounce_ms;            /* 1..30 */
	uint8_t lod_mm;                 /* 1 hoặc 2 */
};

#define MOUSE_CONFIG_DEFAULT {                                               \
	.dpi = {400, 800, 1600, 3200}, .dpi_idx = 1, .poll_hz = 1000,        \
	.btn_map = {BTN_FUNC_LEFT, BTN_FUNC_RIGHT, BTN_FUNC_MIDDLE},          \
	.debounce_ms = 4, .lod_mm = 1 }

enum link_mode {
	LINK_MODE_ESB = 0,
	LINK_MODE_BLE = 1,
};

struct __attribute__((packed)) mouse_status {
	uint8_t link_up;     /* 2.4G: dongle thấy gói trong 1 s gần nhất */
	uint8_t mode;        /* enum link_mode */
	uint8_t battery_pct; /* 0xFF = không đo được */
	int8_t rssi_dbm;     /* 0 = không có */
	uint8_t loss_pct;    /* tỉ lệ gói phải truyền lại trên sóng */
	uint8_t channel;     /* kênh ESB hiện tại */
	uint8_t fw_version;
};

/* ---------------- ESB ---------------- */

/* Kênh né Wi-Fi 1/6/11 (2400 + n MHz) */
#define ESB_CHANNELS {25, 50, 76, 80, 4}
#define ESB_CHANNEL_COUNT 5

/* Địa chỉ công khai chỉ dùng để ghép cặp (pipe 1 của dongle) */
#define ESB_PAIR_BASE   {0x8C, 0x4E, 0x1B, 0x61}
#define ESB_PAIR_PREFIX 0x5D

/* Byte đầu của mọi gói chuột -> dongle */
enum esb_pkt_type {
	PKT_MOUSE = 1,    /* + struct hid_mouse_report */
	PKT_STATUS = 2,   /* + battery_pct, loss_pct (keepalive) */
	PKT_CFG_RSP = 3,  /* + 31 byte trả lời cấu hình */
	PKT_PAIR_REQ = 4, /* gửi tới địa chỉ ghép cặp */
	PKT_HOP = 5,      /* + chỉ số kênh mới */
};

/* Byte đầu của ACK payload dongle -> chuột */
enum esb_ack_type {
	ACK_CFG_CMD = 0x81,  /* + 31 byte lệnh cấu hình */
	ACK_PAIR_RSP = 0x82, /* + base[4], prefix */
};

#endif /* MOUSE_PROTO_H_ */
