/*
 * BLE HID (HOGP) nối thẳng máy tính/điện thoại. Bonding lưu bằng Settings,
 * host đã bond sẽ tự kết nối lại khi chuột quảng bá.
 * Feature report 2 (vendor) dùng cho cấu hình WebHID; dịch vụ SMP (MCUmgr) cho OTA.
 */
#include <string.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/bluetooth/services/bas.h>
#include <zephyr/logging/log.h>
#include <bluetooth/services/hids.h>
#include "app.h"

LOG_MODULE_REGISTER(ble_link, LOG_LEVEL_INF);

BT_HIDS_DEF(hids_obj, HID_MOUSE_REPORT_LEN, HID_CONFIG_REPORT_LEN);

static struct bt_conn *cur_conn;
static volatile bool notify_busy;
static uint8_t feat_rsp[HID_CONFIG_REPORT_LEN];
static struct k_work adv_work;

static const struct bt_data ad[] = {
	BT_DATA_BYTES(BT_DATA_GAP_APPEARANCE, (CONFIG_BT_DEVICE_APPEARANCE >> 0) & 0xff,
		      (CONFIG_BT_DEVICE_APPEARANCE >> 8) & 0xff),
	BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
	BT_DATA_BYTES(BT_DATA_UUID16_ALL, BT_UUID_16_ENCODE(BT_UUID_HIDS_VAL),
		      BT_UUID_16_ENCODE(BT_UUID_BAS_VAL)),
};

static const struct bt_data sd[] = {
	BT_DATA(BT_DATA_NAME_COMPLETE, CONFIG_BT_DEVICE_NAME, sizeof(CONFIG_BT_DEVICE_NAME) - 1),
};

static void adv_handler(struct k_work *work)
{
	int err = bt_le_adv_start(BT_LE_ADV_CONN_FAST_1, ad, ARRAY_SIZE(ad), sd, ARRAY_SIZE(sd));

	if (err && err != -EALREADY) {
		LOG_ERR("adv start %d", err);
	}
}

static void connected(struct bt_conn *conn, uint8_t err)
{
	char a[BT_ADDR_LE_STR_LEN]; /* TEST-LOG */

	bt_addr_le_to_str(bt_conn_get_dst(conn), a, sizeof(a));
	LOG_INF("connected %s (err %u)", a, err); /* TEST-LOG */
	if (err) {
		return;
	}
	cur_conn = bt_conn_ref(conn);
	notify_busy = false;
	bt_hids_connected(&hids_obj, conn);
	bt_conn_set_security(conn, BT_SECURITY_L2);
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	LOG_INF("disconnected (reason 0x%02x)", reason); /* TEST-LOG */
	bt_hids_disconnected(&hids_obj, conn);
	if (cur_conn == conn) {
		bt_conn_unref(cur_conn);
		cur_conn = NULL;
	}
}

static void security_changed(struct bt_conn *conn, bt_security_t level, /* TEST-LOG */
			     enum bt_security_err err)
{
	LOG_INF("security level %u (err %d), bonded %d", level, err,
		bt_le_bond_exists(BT_ID_DEFAULT, bt_conn_get_dst(conn)));
}

static void count_bond(const struct bt_bond_info *info, void *user_data) /* TEST-LOG */
{
	(*(int *)user_data)++;
}

static void recycled(void)
{
	k_work_submit(&adv_work);
}

BT_CONN_CB_DEFINE(conn_cb) = {
	.connected = connected,
	.disconnected = disconnected,
	.recycled = recycled,
	.security_changed = security_changed, /* TEST-LOG */
};

static void feat_handler(struct bt_hids_rep *rep, struct bt_conn *conn, bool write)
{
	if (write) {
		config_handle_cmd(rep->data, rep->size, feat_rsp, 0);
	} else {
		memcpy(rep->data, feat_rsp, MIN(rep->size, sizeof(feat_rsp)));
	}
}

static void notify_done(struct bt_conn *conn, void *user_data)
{
	notify_busy = false;
}

int ble_link_send_report(const struct hid_mouse_report *r)
{
	int err;

	if (!cur_conn || notify_busy) {
		return -EBUSY;
	}
	notify_busy = true;
	err = bt_hids_inp_rep_send_userdata(&hids_obj, cur_conn, 0, (const uint8_t *)r,
					    sizeof(*r), notify_done, NULL);
	if (err) {
		notify_busy = false;
	}
	return err;
}

void ble_link_set_battery(uint8_t pct)
{
	if (pct <= 100) {
		bt_bas_set_battery_level(pct);
	}
}

void ble_link_pair(void)
{
	/* Xóa bond cũ, ngắt kết nối và quảng bá lại để thiết bị mới ghép đôi */
	if (cur_conn) {
		bt_conn_disconnect(cur_conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
	}
	bt_unpair(BT_ID_DEFAULT, NULL);
	LOG_INF("bonds cleared, advertising for new host"); /* TEST-LOG */
	k_work_submit(&adv_work);
}

int ble_link_init(void)
{
	static const uint8_t report_map[] = MOUSE_HID_REPORT_DESC;
	struct bt_hids_init_param p = {0};
	int err;

	p.rep_map.data = report_map;
	p.rep_map.size = sizeof(report_map);
	p.info.bcd_hid = 0x0101;
	p.info.b_country_code = 0x00;
	p.info.flags = BT_HIDS_REMOTE_WAKE | BT_HIDS_NORMALLY_CONNECTABLE;

	p.inp_rep_group_init.reports[0].id = HID_REPORT_ID_MOUSE;
	p.inp_rep_group_init.reports[0].size = HID_MOUSE_REPORT_LEN;
	p.inp_rep_group_init.cnt = 1;

	p.feat_rep_group_init.reports[0].id = HID_REPORT_ID_CONFIG;
	p.feat_rep_group_init.reports[0].size = HID_CONFIG_REPORT_LEN;
	p.feat_rep_group_init.reports[0].handler = feat_handler;
	p.feat_rep_group_init.cnt = 1;

	err = bt_hids_init(&hids_obj, &p);
	if (err) {
		return err;
	}
	k_work_init(&adv_work, adv_handler);
	k_work_submit(&adv_work);
	int bonds = 0; /* TEST-LOG */

	bt_foreach_bond(BT_ID_DEFAULT, count_bond, &bonds);
	LOG_INF("BLE advertising as \"%s\", bonded hosts %d", CONFIG_BT_DEVICE_NAME, bonds);
	return 0;
}
