/*
 * Dongle Pro Micro nRF52840: nhận ESB từ chuột, đóng vai USB HID với máy tính,
 * và làm cầu nối cấu hình WebHID (feature report 2) <-> chuột (ESB ACK payload).
 */
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/usb/class/usbd_hid.h>
#include <zephyr/logging/log.h>
#include <esb.h>

#include "mouse_proto.h"

LOG_MODULE_REGISTER(dongle, LOG_LEVEL_INF);

#define PAIR_WINDOW_MS  60000 /* chỉ nhận ghép cặp trong 60 s đầu sau khi cắm */
#define LINK_TIMEOUT_MS 1000

/* shortcut: VID 0x2FE3 là VID của dự án Zephyr cho thử nghiệm, phải đổi nếu làm sản phẩm */
#define USB_VID 0x2FE3
#define USB_PID 0x0DA7

static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);
static const struct device *const hid_dev = DEVICE_DT_GET_ONE(zephyr_hid_device);
static const uint8_t hid_desc[] = MOUSE_HID_REPORT_DESC;
static const uint8_t channels[] = ESB_CHANNELS;

static struct k_spinlock lock;
static struct {
	uint8_t buttons;
	int32_t x, y, wheel;
} acc; /* cộng dồn chuyển động giữa 2 lần USB poll */
K_SEM_DEFINE(report_sem, 0, 1);
static volatile bool usb_ready;

static int64_t last_rx_ms = -LINK_TIMEOUT_MS;
static struct mouse_status status = {
	.mode = LINK_MODE_ESB, .battery_pct = 0xFF, .fw_version = FW_VERSION,
};
static uint8_t cfg_rsp[HID_CONFIG_REPORT_LEN];
static uint8_t ch_idx;
static uint8_t my_base[4], my_prefix;
static struct k_work_delayable hop_work, pair_end_work;

static bool link_up(void)
{
	return k_uptime_get() - last_rx_ms < LINK_TIMEOUT_MS;
}

static int16_t clamp16(int32_t v)
{
	return CLAMP(v, -32767, 32767);
}

static void queue_pair_rsp(void)
{
	struct esb_payload ack = {.pipe = 1, .length = 6};

	ack.data[0] = ACK_PAIR_RSP;
	memcpy(&ack.data[1], my_base, 4);
	ack.data[5] = my_prefix;
	(void)esb_write_payload(&ack); /* FIFO đầy thì bỏ qua, chuột sẽ hỏi lại */
}

static void handle_packet(const struct esb_payload *p)
{
	struct hid_mouse_report r;
	k_spinlock_key_t key;

	if (p->length < 1) {
		return;
	}
	if (p->pipe == 1) {
		if (p->data[0] == PKT_PAIR_REQ && k_uptime_get() < PAIR_WINDOW_MS) {
			queue_pair_rsp();
			LOG_INF("pair req from mouse -> reply addr %02x%02x%02x%02x/%02x", /* TEST-LOG */
				my_base[0], my_base[1], my_base[2], my_base[3], my_prefix);
		} else if (p->data[0] == PKT_PAIR_REQ) { /* TEST-LOG */
			LOG_INF("pair req ignored (pair window closed)");
		}
		return;
	}

	if (!link_up()) { /* TEST-LOG */
		LOG_INF("mouse link up on own addr (pipe 0), rssi -%u dBm, ch %u", p->rssi,
			status.channel);
	}
	last_rx_ms = k_uptime_get();
	status.rssi_dbm = -p->rssi;

	switch (p->data[0]) {
	case PKT_MOUSE:
		if (p->length < 1 + sizeof(r)) {
			break;
		}
		memcpy(&r, &p->data[1], sizeof(r));
		key = k_spin_lock(&lock);
		acc.buttons = r.buttons;
		acc.x += r.x;
		acc.y += r.y;
		acc.wheel += r.wheel;
		k_spin_unlock(&lock, key);
		k_sem_give(&report_sem);
		break;
	case PKT_STATUS:
		if (p->length >= 3) {
			status.battery_pct = p->data[1];
			status.loss_pct = p->data[2];
		}
		break;
	case PKT_CFG_RSP:
		if (p->length >= 1 + HID_CONFIG_REPORT_LEN) {
			key = k_spin_lock(&lock);
			memcpy(cfg_rsp, &p->data[1], HID_CONFIG_REPORT_LEN);
			k_spin_unlock(&lock, key);
			LOG_INF("cfg rsp from mouse: cmd %u st %u", p->data[1], p->data[2]); /* TEST-LOG */
		}
		break;
	case PKT_HOP:
		if (p->length >= 2 && p->data[1] < ESB_CHANNEL_COUNT) {
			ch_idx = p->data[1];
			/* đổi kênh sau khi ACK đã phát xong */
			k_work_reschedule(&hop_work, K_MSEC(1));
		}
		break;
	default:
		break;
	}
}

static void esb_event(const struct esb_evt *evt)
{
	struct esb_payload p;

	if (evt->evt_id == ESB_EVENT_RX_RECEIVED) {
		while (esb_read_rx_payload(&p) == 0) {
			handle_packet(&p);
		}
	}
}

static void hop_handler(struct k_work *work)
{
	esb_stop_rx();
	esb_set_rf_channel(channels[ch_idx]);
	esb_start_rx();
	status.channel = channels[ch_idx];
	LOG_INF("hop -> ch %u", channels[ch_idx]);
}

static void pair_end_handler(struct k_work *work)
{
	gpio_pin_set_dt(&led, 0);
}

static int esb_setup(void)
{
	struct esb_config cfg = ESB_DEFAULT_CONFIG;
	const uint8_t pair_base[4] = ESB_PAIR_BASE;
	uint8_t prefixes[2];
	uint8_t id[8] = {0};
	int err;

	/* Địa chỉ riêng của dongle lấy từ device ID duy nhất của chip */
	hwinfo_get_device_id(id, sizeof(id));
	memcpy(my_base, id, 4);
	my_prefix = id[4] ^ id[5] ^ id[6] ^ id[7];
	if (my_prefix == ESB_PAIR_PREFIX) {
		my_prefix ^= 0x01;
	}
	prefixes[0] = my_prefix;
	prefixes[1] = ESB_PAIR_PREFIX;

	cfg.protocol = ESB_PROTOCOL_ESB_DPL;
	cfg.bitrate = ESB_BITRATE_2MBPS;
	cfg.mode = ESB_MODE_PRX;
	cfg.event_handler = esb_event;
	cfg.selective_auto_ack = true;

	err = esb_init(&cfg);
	err = err ?: esb_set_base_address_0(my_base);
	err = err ?: esb_set_base_address_1(pair_base);
	err = err ?: esb_set_prefixes(prefixes, ARRAY_SIZE(prefixes));
	err = err ?: esb_set_rf_channel(channels[0]);
	err = err ?: esb_start_rx();
	status.channel = channels[0];
	return err;
}

/* ---------------- USB HID ---------------- */

static void hid_iface_ready(const struct device *dev, const bool ready)
{
	usb_ready = ready;
}

static int hid_get_report(const struct device *dev, const uint8_t type, const uint8_t id,
			  const uint16_t len, uint8_t *const buf)
{
	k_spinlock_key_t key;

	if (type != HID_REPORT_TYPE_FEATURE || id != HID_REPORT_ID_CONFIG ||
	    len < HID_CONFIG_REPORT_LEN + 1) {
		return -ENOTSUP;
	}
	buf[0] = id;
	key = k_spin_lock(&lock);
	memcpy(&buf[1], cfg_rsp, HID_CONFIG_REPORT_LEN);
	k_spin_unlock(&lock, key);
	return HID_CONFIG_REPORT_LEN + 1;
}

static int hid_set_report(const struct device *dev, const uint8_t type, const uint8_t id,
			  const uint16_t len, const uint8_t *const buf)
{
	struct esb_payload ack = {.pipe = 0, .length = 1 + HID_CONFIG_REPORT_LEN};
	const uint8_t *cmd = buf;
	uint16_t n = len;
	uint8_t st;
	k_spinlock_key_t key;

	if (type != HID_REPORT_TYPE_FEATURE || id != HID_REPORT_ID_CONFIG) {
		return -ENOTSUP;
	}
	if (n == HID_CONFIG_REPORT_LEN + 1 && cmd[0] == id) { /* bỏ byte report ID */
		cmd++;
		n--;
	}
	if (n < 1 || n > HID_CONFIG_REPORT_LEN) {
		return -EINVAL;
	}

	key = k_spin_lock(&lock);
	memset(cfg_rsp, 0, sizeof(cfg_rsp));
	cfg_rsp[0] = cmd[0];
	if (cmd[0] == CFG_CMD_GET_STATUS) {
		/* trạng thái link do dongle tự trả, không cần hỏi chuột */
		status.link_up = link_up();
		cfg_rsp[1] = CFG_ST_OK;
		memcpy(&cfg_rsp[2], &status, sizeof(status));
		k_spin_unlock(&lock, key);
		return 0;
	}
	cfg_rsp[1] = CFG_ST_BUSY;
	k_spin_unlock(&lock, key);

	LOG_INF("cfg cmd %u from host -> %s", cmd[0], link_up() ? "mouse" : "NO_LINK"); /* TEST-LOG */
	if (!link_up()) {
		st = CFG_ST_NO_LINK;
	} else {
		ack.data[0] = ACK_CFG_CMD;
		memcpy(&ack.data[1], cmd, n);
		st = esb_write_payload(&ack) ? CFG_ST_ERROR : CFG_ST_BUSY;
	}
	key = k_spin_lock(&lock);
	cfg_rsp[1] = st;
	k_spin_unlock(&lock, key);
	return 0;
}

static const struct hid_device_ops hid_ops = {
	.iface_ready = hid_iface_ready,
	.get_report = hid_get_report,
	.set_report = hid_set_report,
};

USBD_DEVICE_DEFINE(usbd, DEVICE_DT_GET(DT_NODELABEL(zephyr_udc0)), USB_VID, USB_PID);
USBD_DESC_LANG_DEFINE(usb_lang);
USBD_DESC_MANUFACTURER_DEFINE(usb_mfr, "DATN");
USBD_DESC_PRODUCT_DEFINE(usb_product, "DATN Wireless Mouse Receiver");
USBD_DESC_CONFIG_DEFINE(fs_cfg_desc, "FS Configuration");
USBD_CONFIGURATION_DEFINE(fs_config, 0, 100, &fs_cfg_desc);

static int usb_setup(void)
{
	int err;

	err = hid_device_register(hid_dev, hid_desc, sizeof(hid_desc), &hid_ops);
	err = err ?: usbd_add_descriptor(&usbd, &usb_lang);
	err = err ?: usbd_add_descriptor(&usbd, &usb_mfr);
	err = err ?: usbd_add_descriptor(&usbd, &usb_product);
	err = err ?: usbd_add_configuration(&usbd, USBD_SPEED_FS, &fs_config);
	err = err ?: usbd_register_all_classes(&usbd, USBD_SPEED_FS, 1, NULL);
	if (!err) {
		/* composite HID + CDC ACM (log) dùng IAD -> lớp Miscellaneous */
		usbd_device_set_code_triple(&usbd, USBD_SPEED_FS, USB_BCC_MISCELLANEOUS, 0x02, 0x01);
	}
	err = err ?: usbd_init(&usbd);
	err = err ?: usbd_enable(&usbd);
	return err;
}

UDC_STATIC_BUF_DEFINE(report_buf, 1 + HID_MOUSE_REPORT_LEN);

int main(void)
{
	struct hid_mouse_report r;
	k_spinlock_key_t key;
	int err;

	gpio_pin_configure_dt(&led, GPIO_OUTPUT_ACTIVE); /* sáng = đang mở cửa sổ ghép cặp */
	k_work_init_delayable(&hop_work, hop_handler);
	k_work_init_delayable(&pair_end_work, pair_end_handler);
	k_work_schedule(&pair_end_work, K_MSEC(PAIR_WINDOW_MS));

	err = usb_setup();
	if (err) {
		LOG_ERR("USB init failed %d", err);
		return 0;
	}
	err = esb_setup();
	if (err) {
		LOG_ERR("ESB init failed %d", err);
		return 0;
	}
	LOG_INF("dongle ready, addr %02x%02x%02x%02x/%02x", my_base[0], my_base[1], my_base[2],
		my_base[3], my_prefix);

	while (1) {
		if (k_sem_take(&report_sem, K_MSEC(LINK_TIMEOUT_MS)) != 0) {
			if (link_up() || !acc.buttons) {
				continue;
			}
			/* mất link khi chuột đang giữ nút: nhả hết, nếu không máy tính giữ nút mãi */
			key = k_spin_lock(&lock);
			acc.buttons = 0;
			k_spin_unlock(&lock, key);
			LOG_INF("mouse link lost, release buttons"); /* TEST-LOG */
		}

		key = k_spin_lock(&lock);
		r.buttons = acc.buttons;
		r.x = clamp16(acc.x);
		r.y = clamp16(acc.y);
		r.wheel = CLAMP(acc.wheel, -127, 127);
		acc.x -= r.x;
		acc.y -= r.y;
		acc.wheel -= r.wheel;
		if (acc.x || acc.y || acc.wheel) {
			k_sem_give(&report_sem); /* còn dư thì gửi tiếp ở lần poll sau */
		}
		k_spin_unlock(&lock, key);

		if (!usb_ready) {
			continue;
		}
		report_buf[0] = HID_REPORT_ID_MOUSE;
		memcpy(&report_buf[1], &r, sizeof(r));
		/* chặn đến khi host poll xong (1 ms); gói ESB đến trong lúc này được cộng dồn */
		err = hid_device_submit_report(hid_dev, 1 + HID_MOUSE_REPORT_LEN, report_buf);
		if (err) {
			LOG_WRN("submit %d", err);
		}
	}
}
