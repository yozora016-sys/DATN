/*
 * Chuột không dây nRF54L15: đọc PAW3395, 3 nút, encoder; gửi qua ESB (dongle) hoặc BLE HID.
 *
 * Tổ hợp nút (giữ):
 *   TRÁI + PHẢI + GIỮA 3 s : đổi chế độ 2.4G <-> BLE (lưu rồi khởi động lại)
 *   PHẢI + GIỮA 3 s        : ghép đôi (2.4G: với dongle vừa cắm; BLE: xóa bond, quảng bá lại)
 *   TRÁI + GIỮA 1 s        : chuyển mức DPI kế tiếp
 * LED: xanh = 2.4G, đỏ = BLE (nháy 3 lần lúc khởi động/đổi chế độ, nháy nhanh khi ghép đôi).
 */
#include <zephyr/kernel.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/hwinfo.h> /* TEST-LOG */
#include <zephyr/logging/log_ctrl.h> /* TEST-LOG: LOG_PANIC */
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/poweroff.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/logging/log.h>
#include <app_version.h>
#include "app.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

#define SLEEP_TIMEOUT_MS   (10 * 60 * 1000) /* không dùng 10 phút -> System OFF */
#define ACTIVE_TIMEOUT_MS  1000             /* hết hoạt động 1 s -> chờ ngắt thay vì poll */
#define IDLE_WAKE_MS       250
#define BATTERY_PERIOD_MS  60000
#define COMBO_MODE_MS      3000
#define COMBO_PAIR_MS      3000
#define COMBO_DPI_MS       1000

/* EC10E1220501: 12 xung / 24 nấc -> 2 bước quadrature mỗi nấc */
#define ENC_STEPS_PER_DETENT 2
#define ENC_INVERT           0

/* shortcut: mạch rev hiện tại chưa có cầu chia VBAT; bật khi đã thêm cầu chia 1:2 vào P1.04 */
#define VBAT_MEASURE       0
#define VBAT_DIVIDER_RATIO 2

#define ZUSER DT_PATH(zephyr_user)
#define BTN_L BIT(0)
#define BTN_R BIT(1)
#define BTN_M BIT(2)

static const struct gpio_dt_spec btn[3] = {
	GPIO_DT_SPEC_GET_BY_IDX(ZUSER, btn_gpios, 0),
	GPIO_DT_SPEC_GET_BY_IDX(ZUSER, btn_gpios, 1),
	GPIO_DT_SPEC_GET_BY_IDX(ZUSER, btn_gpios, 2),
};
static const struct gpio_dt_spec enc[2] = {
	GPIO_DT_SPEC_GET_BY_IDX(ZUSER, enc_gpios, 0),
	GPIO_DT_SPEC_GET_BY_IDX(ZUSER, enc_gpios, 1),
};
static const struct gpio_dt_spec led_r = GPIO_DT_SPEC_GET_BY_IDX(ZUSER, led_gpios, 0);
static const struct gpio_dt_spec led_g = GPIO_DT_SPEC_GET_BY_IDX(ZUSER, led_gpios, 1);
static const struct adc_dt_spec vbat = ADC_DT_SPEC_GET(ZUSER);
#if DT_NODE_HAS_PROP(ZUSER, test_gpios)
/* Chỉ có trên DK: giữ nút này thì con trỏ tự chạy vòng, để test link khi chưa nối PAW3395 */
static const struct gpio_dt_spec test_btn = GPIO_DT_SPEC_GET(ZUSER, test_gpios);
#endif

K_SEM_DEFINE(wake_sem, 0, 1);
static struct gpio_callback btn_cb, enc_cb;
static atomic_t wheel_ticks;
static uint8_t enc_state;
static int8_t enc_sub;

static const uint8_t func_bits[BTN_FUNC_COUNT] = {
	[BTN_FUNC_LEFT] = HID_BTN_LEFT,   [BTN_FUNC_RIGHT] = HID_BTN_RIGHT,
	[BTN_FUNC_MIDDLE] = HID_BTN_MIDDLE, [BTN_FUNC_BACK] = HID_BTN_BACK,
	[BTN_FUNC_FORWARD] = HID_BTN_FORWARD,
};

static void btn_isr(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
	k_sem_give(&wake_sem);
}

static uint8_t enc_read(void)
{
	return (gpio_pin_get_dt(&enc[0]) << 1) | gpio_pin_get_dt(&enc[1]);
}

static void enc_isr(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
	/* bảng giải mã quadrature: chỉ số = trạng thái cũ << 2 | trạng thái mới */
	static const int8_t tbl[16] = {0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0};
	uint8_t s = enc_read();

	enc_sub += tbl[(enc_state << 2) | s];
	enc_state = s;
	if (enc_sub >= ENC_STEPS_PER_DETENT || enc_sub <= -ENC_STEPS_PER_DETENT) {
		int dir = enc_sub > 0 ? 1 : -1;

		atomic_add(&wheel_ticks, ENC_INVERT ? -dir : dir);
		enc_sub = 0;
		k_sem_give(&wake_sem);
	}
}

static void leds_set(bool r, bool g)
{
	gpio_pin_set_dt(&led_r, r);
	gpio_pin_set_dt(&led_g, g);
}

static void led_blink(int times, int period_ms)
{
	bool ble = link_mode == LINK_MODE_BLE;

	for (int i = 0; i < times; i++) {
		leds_set(ble, !ble);
		k_msleep(period_ms / 2);
		leds_set(false, false);
		k_msleep(period_ms / 2);
	}
}

static int gpio_setup(void)
{
	int err = 0;

	for (int i = 0; i < 3; i++) {
		err = err ?: gpio_pin_configure_dt(&btn[i], GPIO_INPUT);
		err = err ?: gpio_pin_interrupt_configure_dt(&btn[i], GPIO_INT_EDGE_BOTH);
	}
	/* encoder đã có pull-up 10k ngoài */
	for (int i = 0; i < 2; i++) {
		err = err ?: gpio_pin_configure_dt(&enc[i], GPIO_INPUT);
		err = err ?: gpio_pin_interrupt_configure_dt(&enc[i], GPIO_INT_EDGE_BOTH);
	}
	err = err ?: gpio_pin_configure_dt(&led_r, GPIO_OUTPUT_INACTIVE);
	err = err ?: gpio_pin_configure_dt(&led_g, GPIO_OUTPUT_INACTIVE);
#if DT_NODE_HAS_PROP(ZUSER, test_gpios)
	err = err ?: gpio_pin_configure_dt(&test_btn, GPIO_INPUT);
#endif
	if (err) {
		return err;
	}
	enc_state = enc_read();
	gpio_init_callback(&btn_cb, btn_isr, BIT(btn[0].pin) | BIT(btn[1].pin) | BIT(btn[2].pin));
	gpio_init_callback(&enc_cb, enc_isr, BIT(enc[0].pin) | BIT(enc[1].pin));
	err = gpio_add_callback_dt(&btn[0], &btn_cb);
	return err ?: gpio_add_callback_dt(&enc[0], &enc_cb);
}

static void battery_update(void)
{
	int16_t buf;
	int32_t mv;
	struct adc_sequence seq = {.buffer = &buf, .buffer_size = sizeof(buf)};

	if (!VBAT_MEASURE || adc_sequence_init_dt(&vbat, &seq) || adc_read_dt(&vbat, &seq)) {
		return;
	}
	mv = buf;
	if (adc_raw_to_millivolts_dt(&vbat, &mv)) {
		return;
	}
	mv *= VBAT_DIVIDER_RATIO;
	/* shortcut: nội suy tuyến tính 3.3-4.2 V, đủ để hiển thị; muốn chính xác dùng bảng xả LiPo */
	battery_pct = CLAMP((mv - 3300) * 100 / (4200 - 3300), 0, 100);
	if (link_mode == LINK_MODE_BLE) {
		ble_link_set_battery(battery_pct);
	}
}

static FUNC_NORETURN void go_sleep(void)
{
	LOG_INF("System OFF");
	leds_set(false, false);
	paw_shutdown();
	lis_arm_wake(); /* INT1 đánh thức khi xê dịch chuột */
	for (int i = 0; i < 2; i++) {
		gpio_pin_interrupt_configure_dt(&enc[i], GPIO_INT_DISABLE);
	}
	for (int i = 0; i < 3; i++) {
		gpio_pin_interrupt_configure_dt(&btn[i], GPIO_INT_LEVEL_ACTIVE);
	}
	sys_poweroff();
}

static void apply_config(void)
{
	paw_set_dpi(cfg.dpi[cfg.dpi_idx]);
	paw_set_lod(cfg.lod_mm);
}

static int link_send(const struct hid_mouse_report *r)
{
	return link_mode == LINK_MODE_BLE ? ble_link_send_report(r) : esb_link_send_report(r);
}

/* Báo máy tính nhả hết nút trước khi khởi động lại / ngắt link (tổ hợp nút cũng là nút thật),
 * nếu không máy tính giữ nguyên báo cáo cuối và coi các nút đó đang nhấn mãi */
static void release_all(void)
{
	static const struct hid_mouse_report r0;

	for (int i = 0; i < 20 && link_send(&r0) == -EBUSY; i++) {
		k_msleep(5);
	}
	k_msleep(50); /* chờ BLE notify / ESB ACK đi xong */
}

/* Trả về true nếu tổ hợp đang giữ đủ lâu (mỗi lần nhấn chỉ kích hoạt một lần) */
static bool combo(uint8_t phys, uint8_t mask, uint32_t hold_ms, int64_t now)
{
	static uint8_t cur_mask;
	static int64_t since;
	static bool fired;

	if (phys != cur_mask) {
		cur_mask = phys;
		since = now;
		fired = false;
	}
	if (!fired && phys == mask && now - since >= hold_ms) {
		fired = true;
		return true;
	}
	return false;
}

static void handle_combos(uint8_t phys, int64_t now)
{
	if (combo(phys, BTN_L | BTN_R | BTN_M, COMBO_MODE_MS, now)) {
		LOG_INF("combo L+R+M: switch mode, reboot"); /* TEST-LOG */
		release_all();
		LOG_PANIC();                                /* TEST-LOG: xả log ra UART trước khi reboot */
		config_save_mode(link_mode == LINK_MODE_ESB ? LINK_MODE_BLE : LINK_MODE_ESB);
		sys_reboot(SYS_REBOOT_COLD);
	} else if (combo(phys, BTN_R | BTN_M, COMBO_PAIR_MS, now)) {
		LOG_INF("combo R+M: pair"); /* TEST-LOG */
		release_all();
		led_blink(5, 200);
		if (link_mode == LINK_MODE_BLE) {
			ble_link_pair();
		} else {
			gpio_pin_set_dt(&led_g, 1); /* sáng trong lúc tìm dongle */
			int err = esb_link_pair();

			leds_set(false, false);
			led_blink(err ? 1 : 3, err ? 1000 : 300);
		}
	} else if (combo(phys, BTN_L | BTN_M, COMBO_DPI_MS, now)) {
		cfg.dpi_idx = (cfg.dpi_idx + 1) % DPI_PRESET_COUNT;
		config_save_cfg();
		atomic_set(&cfg_dirty, 1);
		led_blink(cfg.dpi_idx + 1, 200);
		LOG_INF("combo L+M: dpi preset %u = %u", cfg.dpi_idx, cfg.dpi[cfg.dpi_idx]); /* TEST-LOG */
	}
}

int main(void)
{
	int64_t now = k_uptime_get(), last_activity = now, last_batt = -BATTERY_PERIOD_MS;
	int32_t acc_x = 0, acc_y = 0, acc_w = 0;
	uint8_t phys = 0, sent_buttons = 0;
	int64_t btn_t[3] = {0};
	uint32_t period_us = 1000;
	int err;

	err = gpio_setup();
	err = err ?: config_init();
	if (err) {
		LOG_ERR("init failed %d", err);
		return 0;
	}
	if (paw_init(&wake_sem)) {
		LOG_ERR("PAW3395 init failed");
	}
	if (lis_init()) {
		LOG_ERR("LIS2DUX12 init failed");
	}
	bool img_was_confirmed = boot_is_img_confirmed();

	if (!img_was_confirmed) {
		boot_write_img_confirmed(); /* ảnh OTA mới chạy được -> xác nhận, không rollback */
	}
	uint32_t cause = 0; /* TEST-LOG */

	hwinfo_get_reset_cause(&cause);
	hwinfo_clear_reset_cause();
	LOG_INF("reset cause 0x%x%s%s%s", cause, (cause & RESET_SOFTWARE) ? " software" : "",
		(cause & RESET_PIN) ? " pin" : "", (cause & RESET_POR) ? " power-on" : "");
	LOG_INF("fw %s, image %s", APP_VERSION_STRING,
		img_was_confirmed ? "confirmed" : "new, confirmed now");

	if (link_mode == LINK_MODE_BLE) {
		err = bt_enable(NULL);
		err = err ?: settings_load_subtree("bt");
		err = err ?: ble_link_init();
	} else {
		err = esb_link_init();
	}
	if (err) {
		LOG_ERR("link init failed %d", err);
	}
	LOG_INF("mode %s", link_mode == LINK_MODE_BLE ? "BLE" : "2.4G");
	led_blink(3, 300);

	while (1) {
		bool active = now - last_activity < ACTIVE_TIMEOUT_MS;
		struct hid_mouse_report r;
		uint8_t hid_buttons = 0;
		int16_t dx, dy;
		long w;

		k_sem_take(&wake_sem, active ? K_USEC(period_us) : K_MSEC(IDLE_WAKE_MS));
		now = k_uptime_get();

		if (atomic_cas(&cfg_dirty, 1, 0)) {
			apply_config();
			period_us = 1000000 / cfg.poll_hz;
			LOG_INF("config applied: dpi %u (idx %u), poll %u Hz, map %u/%u/%u, debounce %u ms, lod %u", /* TEST-LOG */
				cfg.dpi[cfg.dpi_idx], cfg.dpi_idx, cfg.poll_hz, cfg.btn_map[0], cfg.btn_map[1],
				cfg.btn_map[2], cfg.debounce_ms, cfg.lod_mm);
		}

		if (paw_motion_pending() && paw_read_motion(&dx, &dy) == 0 && (dx || dy)) {
			acc_x += dx;
			acc_y += dy;
			last_activity = now;
		}
#if DT_NODE_HAS_PROP(ZUSER, test_gpios)
		if (gpio_pin_get_dt(&test_btn) == 1) {
			/* đi theo hình bát giác, đổi hướng mỗi 60 ms */
			static const int8_t step[8][2] = {{4, 0},  {3, 3},   {0, 4},  {-3, 3},
							  {-4, 0}, {-3, -3}, {0, -4}, {3, -3}};
			const int8_t *s = step[(now / 60) % 8];

			acc_x += s[0];
			acc_y += s[1];
			last_activity = now;
		}
#endif

		/* chống dội: nhận trạng thái mới ngay, rồi khóa debounce_ms */
		for (int i = 0; i < 3; i++) {
			bool raw = gpio_pin_get_dt(&btn[i]) == 1;

			if (raw != !!(phys & BIT(i)) && now - btn_t[i] >= cfg.debounce_ms) {
				phys ^= BIT(i);
				btn_t[i] = now;
				last_activity = now;
			}
		}
		w = atomic_clear(&wheel_ticks);
		if (w) {
			acc_w += w;
			last_activity = now;
		}

		handle_combos(phys, now);

		for (int i = 0; i < 3; i++) {
			if (phys & BIT(i)) {
				hid_buttons |= func_bits[cfg.btn_map[i]];
			}
		}

		if (acc_x || acc_y || acc_w || hid_buttons != sent_buttons) {
			r.buttons = hid_buttons;
			r.x = CLAMP(acc_x, -32767, 32767);
			r.y = CLAMP(acc_y, -32767, 32767);
			r.wheel = CLAMP(acc_w, -127, 127);
			/* link bận thì giữ lại cộng dồn, gửi ở chu kỳ sau */
			if (link_send(&r) == 0) {
				acc_x -= r.x;
				acc_y -= r.y;
				acc_w -= r.wheel;
				if (hid_buttons != sent_buttons) { /* TEST-LOG */
					LOG_INF("buttons phys 0x%x -> hid 0x%02x", phys, hid_buttons);
				}
				sent_buttons = hid_buttons;
			}
		}

		if (link_mode == LINK_MODE_ESB) {
			esb_link_poll(now);
		}
		if (now - last_batt >= BATTERY_PERIOD_MS) {
			last_batt = now;
			battery_update();
		}
		if (now - last_activity >= SLEEP_TIMEOUT_MS) {
			go_sleep();
		}
	}
}
