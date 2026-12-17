/*
 * Link 2.4G: chuột là PTX, dongle là PRX.
 * - Mất gói: ESB tự truyền lại; hết lượt thì chuột quét sang kênh kế tiếp để tìm dongle.
 * - Nhiễu: tỉ lệ truyền lại cao thì chuột gửi PKT_HOP, cả hai cùng sang kênh mới.
 * - Cấu hình: lệnh tới bằng ACK payload, trả lời bằng gói PKT_CFG_RSP.
 */
#include <string.h>
#include <zephyr/logging/log.h>
#include <esb.h>
#include "app.h"

LOG_MODULE_REGISTER(esb_link, LOG_LEVEL_INF);

#define KEEPALIVE_MS     250
#define LOSS_WINDOW      200 /* số gói cho mỗi lần tính tỉ lệ truyền lại */
#define HOP_LOSS_PCT     30
#define PAIR_TIMEOUT_MS  30000

static const uint8_t channels[] = ESB_CHANNELS;
static uint8_t ch_idx;
static bool paired;

static volatile bool tx_busy;
static volatile uint8_t tx_type;
static volatile bool tx_failed;
static volatile int8_t hop_to = -1;
static uint32_t win_pkts, win_attempts;
static uint8_t loss_pct;
static int64_t last_tx_ms;

K_MSGQ_DEFINE(cmd_q, HID_CONFIG_REPORT_LEN, 2, 1);
static uint8_t cfg_rsp[HID_CONFIG_REPORT_LEN];
static bool rsp_pending;

static uint8_t pair_addr[5];
K_SEM_DEFINE(pair_sem, 0, 1);

static void esb_event(const struct esb_evt *evt)
{
	struct esb_payload p;

	switch (evt->evt_id) {
	case ESB_EVENT_TX_SUCCESS:
		win_pkts++;
		win_attempts += evt->tx_attempts;
		if (tx_type == PKT_HOP) {
			hop_to = (ch_idx + 1) % ESB_CHANNEL_COUNT;
		}
		tx_busy = false;
		break;
	case ESB_EVENT_TX_FAILED:
		win_pkts++;
		win_attempts += evt->tx_attempts;
		esb_flush_tx();
		tx_failed = true;
		tx_busy = false;
		break;
	case ESB_EVENT_RX_RECEIVED:
		while (esb_read_rx_payload(&p) == 0) {
			if (p.data[0] == ACK_CFG_CMD && p.length >= 2) {
				uint8_t cmd[HID_CONFIG_REPORT_LEN] = {0};

				memcpy(cmd, &p.data[1], MIN(p.length - 1, sizeof(cmd)));
				k_msgq_put(&cmd_q, cmd, K_NO_WAIT);
			} else if (p.data[0] == ACK_PAIR_RSP && p.length >= 6) {
				memcpy(pair_addr, &p.data[1], 5);
				k_sem_give(&pair_sem);
			}
		}
		break;
	default:
		break;
	}
}

static void set_channel(uint8_t idx)
{
	ch_idx = idx;
	esb_set_rf_channel(channels[ch_idx]);
}

static int set_address(const uint8_t base[4], uint8_t prefix)
{
	int err = esb_set_base_address_0(base);

	return err ?: esb_set_prefixes(&prefix, 1);
}

static int send(uint8_t type, const void *data, size_t len)
{
	struct esb_payload p = {.pipe = 0, .length = 1 + len};
	int err;

	if (tx_busy) {
		return -EBUSY;
	}
	/* chỉ đổi kênh khi ESB rảnh */
	if (hop_to >= 0) {
		set_channel(hop_to);
		hop_to = -1;
		LOG_INF("hop -> ch %u", channels[ch_idx]);
	} else if (tx_failed) {
		set_channel((ch_idx + 1) % ESB_CHANNEL_COUNT); /* đi tìm dongle */
	}
	tx_failed = false;

	p.data[0] = type;
	memcpy(&p.data[1], data, len);
	tx_type = type;
	tx_busy = true;
	err = esb_write_payload(&p);
	if (err) {
		tx_busy = false;
	} else {
		last_tx_ms = k_uptime_get();
	}
	return err;
}

int esb_link_send_report(const struct hid_mouse_report *r)
{
	return paired ? send(PKT_MOUSE, r, sizeof(*r)) : -ENOTCONN;
}

uint8_t esb_link_loss(void)
{
	return loss_pct;
}

void esb_link_poll(int64_t now)
{
	uint8_t cmd[HID_CONFIG_REPORT_LEN];

	if (!paired) {
		return;
	}

	if (win_pkts >= LOSS_WINDOW) {
		loss_pct = win_attempts ? 100 * (win_attempts - win_pkts) / win_attempts : 0;
		win_pkts = win_attempts = 0;
		if (loss_pct > HOP_LOSS_PCT) {
			uint8_t next = (ch_idx + 1) % ESB_CHANNEL_COUNT;

			send(PKT_HOP, &next, 1);
			return;
		}
	}

	if (!rsp_pending && k_msgq_get(&cmd_q, cmd, K_NO_WAIT) == 0) {
		config_handle_cmd(cmd, sizeof(cmd), cfg_rsp, loss_pct);
		rsp_pending = true;
	}
	if (rsp_pending) {
		if (send(PKT_CFG_RSP, cfg_rsp, sizeof(cfg_rsp)) == 0) {
			rsp_pending = false;
		}
		return;
	}

	/* keepalive: để dongle biết link còn sống và có dịp gửi ACK payload */
	if (now - last_tx_ms >= KEEPALIVE_MS) {
		uint8_t st[2] = {battery_pct, loss_pct};

		send(PKT_STATUS, st, sizeof(st));
	}
}

int esb_link_pair(void)
{
	const uint8_t pair_base[4] = ESB_PAIR_BASE;
	const uint8_t req = 0;
	uint8_t addr[5];
	int64_t end = k_uptime_get() + PAIR_TIMEOUT_MS;
	int ret = -ETIMEDOUT;

	while (tx_busy) {
		k_msleep(1);
	}
	k_sem_reset(&pair_sem);
	set_address(pair_base, ESB_PAIR_PREFIX);

	while (k_uptime_get() < end && ret) {
		for (int i = 0; i < 3 && ret; i++) {
			tx_failed = false;
			hop_to = -1;
			send(PKT_PAIR_REQ, &req, 0);
			if (k_sem_take(&pair_sem, K_MSEC(5)) == 0) {
				ret = 0;
			}
		}
		if (ret) {
			while (tx_busy) {
				k_msleep(1);
			}
			set_channel((ch_idx + 1) % ESB_CHANNEL_COUNT);
		}
	}

	while (tx_busy) {
		k_msleep(1);
	}
	if (!ret) {
		config_save_esb_addr(pair_addr);
		paired = true;
		LOG_INF("paired, dongle addr %02x%02x%02x%02x/%02x", pair_addr[0], pair_addr[1], /* TEST-LOG */
			pair_addr[2], pair_addr[3], pair_addr[4]);
	}
	paired = config_get_esb_addr(addr);
	set_address(addr, addr[4]);
	return ret;
}

int esb_link_init(void)
{
	struct esb_config c = ESB_DEFAULT_CONFIG;
	uint8_t addr[5];
	int err;

	c.protocol = ESB_PROTOCOL_ESB_DPL;
	c.bitrate = ESB_BITRATE_2MBPS;
	c.mode = ESB_MODE_PTX;
	c.event_handler = esb_event;
	c.selective_auto_ack = true;
	c.retransmit_delay = 500; /* esb.c bắt buộc >= 435 us (RETRANSMIT_DELAY_MIN) */
	c.retransmit_count = 3;

	paired = config_get_esb_addr(addr);
	err = esb_init(&c);
	err = err ?: set_address(addr, addr[4]);
	if (!err) {
		set_channel(0);
	}
	if (!paired) {
		LOG_WRN("not paired with a dongle");
	} else { /* TEST-LOG */
		LOG_INF("paired (from flash), dongle addr %02x%02x%02x%02x/%02x", addr[0], addr[1],
			addr[2], addr[3], addr[4]);
	}
	return err;
}
