#include <string.h>
#include <zephyr/settings/settings.h>
#include <zephyr/logging/log.h>
#include "app.h"

LOG_MODULE_REGISTER(config, LOG_LEVEL_INF);

static const struct mouse_config cfg_default = MOUSE_CONFIG_DEFAULT;
struct mouse_config cfg = MOUSE_CONFIG_DEFAULT;
uint8_t link_mode = LINK_MODE_ESB;
uint8_t battery_pct = 0xFF;
atomic_t cfg_dirty = ATOMIC_INIT(1);

static uint8_t esb_addr[5];
static bool esb_paired;

static bool cfg_valid(const struct mouse_config *c)
{
	for (int i = 0; i < DPI_PRESET_COUNT; i++) {
		if (c->dpi[i] < 50 || c->dpi[i] > 26000 || c->dpi[i] % 50) {
			return false;
		}
	}
	for (int i = 0; i < 3; i++) {
		if (c->btn_map[i] >= BTN_FUNC_COUNT) {
			return false;
		}
	}
	return c->dpi_idx < DPI_PRESET_COUNT &&
	       (c->poll_hz == 125 || c->poll_hz == 250 || c->poll_hz == 500 ||
		c->poll_hz == 1000) &&
	       c->debounce_ms >= 1 && c->debounce_ms <= 30 && (c->lod_mm == 1 || c->lod_mm == 2);
}

static int set_cb(const char *key, size_t len, settings_read_cb read_cb, void *arg)
{
	struct mouse_config tmp;

	if (!strcmp(key, "cfg") && len == sizeof(tmp)) {
		if (read_cb(arg, &tmp, sizeof(tmp)) == sizeof(tmp) && cfg_valid(&tmp)) {
			cfg = tmp;
		}
	} else if (!strcmp(key, "mode") && len == 1) {
		read_cb(arg, &link_mode, 1);
		link_mode = link_mode == LINK_MODE_BLE ? LINK_MODE_BLE : LINK_MODE_ESB;
	} else if (!strcmp(key, "addr") && len == sizeof(esb_addr)) {
		esb_paired = read_cb(arg, esb_addr, sizeof(esb_addr)) == sizeof(esb_addr);
	}
	return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(mouse, "mouse", NULL, set_cb, NULL, NULL);

int config_init(void)
{
	int err = settings_subsys_init();

	return err ?: settings_load_subtree("mouse");
}

int config_save_cfg(void)
{
	return settings_save_one("mouse/cfg", &cfg, sizeof(cfg));
}

int config_save_mode(uint8_t mode)
{
	return settings_save_one("mouse/mode", &mode, 1);
}

bool config_get_esb_addr(uint8_t addr[5])
{
	memcpy(addr, esb_addr, sizeof(esb_addr));
	return esb_paired;
}

int config_save_esb_addr(const uint8_t addr[5])
{
	memcpy(esb_addr, addr, sizeof(esb_addr));
	esb_paired = true;
	return settings_save_one("mouse/addr", esb_addr, sizeof(esb_addr));
}

void config_handle_cmd(const uint8_t *cmd, size_t len, uint8_t rsp[HID_CONFIG_REPORT_LEN],
		       uint8_t loss_pct)
{
	struct mouse_config tmp;
	struct mouse_status st;

	memset(rsp, 0, HID_CONFIG_REPORT_LEN);
	if (len < 1) {
		rsp[1] = CFG_ST_ERROR;
		return;
	}
	rsp[0] = cmd[0];
	rsp[1] = CFG_ST_OK;
	if (cmd[0] != CFG_CMD_GET_STATUS) { /* TEST-LOG: GET_STATUS 2 s/lần, bỏ qua cho đỡ rối */
		LOG_INF("cfg cmd %u", cmd[0]);
	}

	switch (cmd[0]) {
	case CFG_CMD_SET_CONFIG:
		if (len < 1 + sizeof(tmp)) {
			rsp[1] = CFG_ST_ERROR;
			return;
		}
		memcpy(&tmp, &cmd[1], sizeof(tmp));
		if (!cfg_valid(&tmp)) {
			rsp[1] = CFG_ST_ERROR;
			return;
		}
		cfg = tmp;
		goto save;
	case CFG_CMD_RESET_DEFAULT:
		cfg = cfg_default;
		goto save;
	case CFG_CMD_GET_CONFIG:
		break;
	case CFG_CMD_GET_STATUS:
		st = (struct mouse_status){
			.link_up = 1, .mode = link_mode, .battery_pct = battery_pct,
			.loss_pct = loss_pct, .fw_version = FW_VERSION,
		};
		memcpy(&rsp[2], &st, sizeof(st));
		return;
	default:
		rsp[1] = CFG_ST_ERROR;
		return;
	}
	memcpy(&rsp[2], &cfg, sizeof(cfg));
	return;

save:
	atomic_set(&cfg_dirty, 1);
	if (config_save_cfg()) {
		rsp[1] = CFG_ST_ERROR;
	}
	LOG_INF("cfg saved to flash, st %u", rsp[1]); /* TEST-LOG */
	memcpy(&rsp[2], &cfg, sizeof(cfg));
}
