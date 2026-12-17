#ifndef APP_H_
#define APP_H_

#include <stdbool.h>
#include <stddef.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include "mouse_proto.h"

/* config.c: cấu hình lưu flash (Zephyr Settings) */
extern struct mouse_config cfg;
extern uint8_t link_mode;      /* enum link_mode */
extern uint8_t battery_pct;    /* 0xFF = không đo */
extern atomic_t cfg_dirty;     /* main loop áp DPI/LOD/polling khi = 1 */
int config_init(void);
int config_save_cfg(void);
int config_save_mode(uint8_t mode);
bool config_get_esb_addr(uint8_t addr[5]);
int config_save_esb_addr(const uint8_t addr[5]);
void config_handle_cmd(const uint8_t *cmd, size_t len, uint8_t rsp[HID_CONFIG_REPORT_LEN],
		       uint8_t loss_pct);

/* sensor.c: PAW3395 + LIS2DUX12 trên SPIM00 */
int paw_init(struct k_sem *motion_sem);
int paw_set_dpi(uint16_t dpi);
int paw_set_lod(uint8_t mm);
bool paw_motion_pending(void);
int paw_read_motion(int16_t *dx, int16_t *dy);
void paw_shutdown(void);
int lis_init(void);
int lis_arm_wake(void);

/* esb_link.c: 2.4G tới dongle */
int esb_link_init(void);
int esb_link_send_report(const struct hid_mouse_report *r);
void esb_link_poll(int64_t now);
int esb_link_pair(void);
uint8_t esb_link_loss(void);

/* ble_link.c: BLE HID */
int ble_link_init(void);
int ble_link_send_report(const struct hid_mouse_report *r);
void ble_link_pair(void);
void ble_link_set_battery(uint8_t pct);

#endif /* APP_H_ */
