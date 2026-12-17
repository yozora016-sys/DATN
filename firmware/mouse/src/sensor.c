/*
 * PAW3395 (cảm biến quang) và LIS2DUX12 (gia tốc, chỉ dùng để đánh thức)
 * trên chung bus SPIM00, SPI mode 3.
 */
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/logging/log.h>
#include "app.h"

LOG_MODULE_REGISTER(sensor, LOG_LEVEL_INF);

#define SPI_OP (SPI_OP_MODE_MASTER | SPI_WORD_SET(8) | SPI_TRANSFER_MSB | SPI_MODE_CPOL | \
		SPI_MODE_CPHA)

/* ---------------- PAW3395 ----------------
 * Địa chỉ thanh ghi theo datasheet PAW3395DM-T6QU. Datasheet thuộc NDA của PixArt nên
 * HÃY ĐỐI CHIẾU LẠI các giá trị dưới đây, nhất là LOD và bảng khởi tạo.
 */
#define PAW_PRODUCT_ID      0x00
#define PAW_PRODUCT_ID_VAL  0x51
#define PAW_MOTION          0x02
#define PAW_MOTION_BURST    0x16
#define PAW_POWER_UP_RESET  0x3A
#define PAW_SHUTDOWN        0x3B
#define PAW_SET_RESOLUTION  0x47
#define PAW_RES_X_LOW       0x48
#define PAW_RES_X_HIGH      0x49
#define PAW_RES_Y_LOW       0x4A
#define PAW_RES_Y_HIGH      0x4B
#define PAW_LIFT_CONFIG     0x0C /* TODO đối chiếu datasheet: thanh ghi lift cutoff */

/* Đảo trục cho đúng hướng lắp cảm biến trên PCB */
#define PAW_INVERT_X 0
#define PAW_INVERT_Y 0

/* Bảng "Power-up Initialization Register Setting" trong datasheet (cặp {thanh ghi, giá trị}).
 * PixArt không công khai bảng này: chép nguyên từ datasheet bạn có vào đây.
 * Thiếu bảng này cảm biến vẫn trả product ID nhưng tracking sẽ không đúng.
 */
static const uint8_t paw_init_table[][2] = {
	/* {0x7F, 0x05}, ... */
};

static const struct spi_dt_spec paw = SPI_DT_SPEC_GET(DT_NODELABEL(paw3395), SPI_OP);
static const struct gpio_dt_spec paw_motion = GPIO_DT_SPEC_GET(DT_NODELABEL(paw3395), irq_gpios);
static const struct gpio_dt_spec paw_reset = GPIO_DT_SPEC_GET(DT_NODELABEL(paw3395), reset_gpios);
static struct spi_config paw_hold_cfg; /* giữ CS giữa byte địa chỉ và dữ liệu */
static struct gpio_callback motion_cb;
static struct k_sem *motion_sem;

static int paw_write(uint8_t reg, uint8_t val)
{
	uint8_t tx[2] = {reg | 0x80, val};
	const struct spi_buf b = {.buf = tx, .len = 2};
	const struct spi_buf_set s = {.buffers = &b, .count = 1};
	int err = spi_write_dt(&paw, &s);

	k_busy_wait(5); /* tSWW/tSWR */
	return err;
}

static int paw_read(uint8_t reg, uint8_t *buf, size_t len)
{
	uint8_t addr = reg & 0x7F;
	const struct spi_buf tb = {.buf = &addr, .len = 1};
	const struct spi_buf rb = {.buf = buf, .len = len};
	const struct spi_buf_set ts = {.buffers = &tb, .count = 1};
	const struct spi_buf_set rs = {.buffers = &rb, .count = 1};
	int err;

	err = spi_write(paw.bus, &paw_hold_cfg, &ts);
	k_busy_wait(2); /* tSRAD / tSRAD_MOTBR */
	err = err ?: spi_read(paw.bus, &paw_hold_cfg, &rs);
	spi_release(paw.bus, &paw_hold_cfg);
	k_busy_wait(2); /* tSRR */
	return err;
}

static void motion_isr(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
	k_sem_give(motion_sem);
}

int paw_set_dpi(uint16_t dpi)
{
	uint16_t v = dpi / 50; /* TODO đối chiếu datasheet: bước 50 CPI */
	int err;

	err = paw_write(PAW_RES_X_LOW, v & 0xFF);
	err = err ?: paw_write(PAW_RES_X_HIGH, v >> 8);
	err = err ?: paw_write(PAW_RES_Y_LOW, v & 0xFF);
	err = err ?: paw_write(PAW_RES_Y_HIGH, v >> 8);
	err = err ?: paw_write(PAW_SET_RESOLUTION, 0x01);
	return err;
}

int paw_set_lod(uint8_t mm)
{
	/* TODO đối chiếu datasheet: giá trị cho 1 mm / 2 mm */
	return paw_write(PAW_LIFT_CONFIG, mm == 2 ? 0x01 : 0x00);
}

bool paw_motion_pending(void)
{
	return gpio_pin_get_dt(&paw_motion) == 1;
}

int paw_read_motion(int16_t *dx, int16_t *dy)
{
	uint8_t b[12];
	int err = paw_read(PAW_MOTION_BURST, b, sizeof(b));

	if (err || !(b[0] & 0x80)) { /* bit MOT */
		*dx = *dy = 0;
		return err;
	}
	*dx = (int16_t)(b[3] << 8 | b[2]);
	*dy = (int16_t)(b[5] << 8 | b[4]);
	if (PAW_INVERT_X) {
		*dx = -*dx;
	}
	if (PAW_INVERT_Y) {
		*dy = -*dy;
	}
	return 0;
}

void paw_shutdown(void)
{
	paw_write(PAW_SHUTDOWN, 0xB6);
}

int paw_init(struct k_sem *sem)
{
	uint8_t id = 0, dummy[5];
	int err;

	if (!spi_is_ready_dt(&paw) || !gpio_is_ready_dt(&paw_motion)) {
		return -ENODEV;
	}
	paw_hold_cfg = paw.config;
	paw_hold_cfg.operation |= SPI_HOLD_ON_CS | SPI_LOCK_ON;
	motion_sem = sem;

	gpio_pin_configure_dt(&paw_reset, GPIO_OUTPUT_INACTIVE);
	gpio_pin_configure_dt(&paw_motion, GPIO_INPUT);
	k_msleep(50);

	/* Trình tự power-up theo datasheet */
	err = paw_write(PAW_POWER_UP_RESET, 0x5A);
	k_msleep(5);
	for (size_t i = 0; i < ARRAY_SIZE(paw_init_table) && !err; i++) {
		err = paw_write(paw_init_table[i][0], paw_init_table[i][1]);
	}
	for (uint8_t r = PAW_MOTION; r <= PAW_MOTION + 4 && !err; r++) {
		err = paw_read(r, &dummy[r - PAW_MOTION], 1);
	}
	err = err ?: paw_read(PAW_PRODUCT_ID, &id, 1);
	if (err || id != PAW_PRODUCT_ID_VAL) {
		LOG_ERR("PAW3395 not found (err %d id 0x%02x)", err, id);
		return err ?: -EIO;
	}
	if (ARRAY_SIZE(paw_init_table) == 0) {
		LOG_WRN("PAW3395 init table is empty, copy it from the datasheet");
	}

	gpio_init_callback(&motion_cb, motion_isr, BIT(paw_motion.pin));
	gpio_add_callback_dt(&paw_motion, &motion_cb);
	return gpio_pin_interrupt_configure_dt(&paw_motion, GPIO_INT_EDGE_TO_ACTIVE);
}

/* ---------------- LIS2DUX12 ----------------
 * Thanh ghi theo datasheet LIS2DUX12 / hal_st lis2dux12_reg.h. SPI: bit 7 = 1 là đọc,
 * tự tăng địa chỉ do CTRL1.IF_ADD_INC (mặc định bật).
 */
#define LIS_WHO_AM_I          0x0F
#define LIS_WHO_AM_I_VAL      0x47
#define LIS_CTRL1             0x10
#define LIS_CTRL5             0x14
#define LIS_INTERRUPT_CFG     0x17
#define LIS_WAKE_UP_THS       0x1C
#define LIS_WAKE_UP_DUR       0x1D
#define LIS_MD1_CFG           0x1F
#define LIS_ALL_INT_SRC       0x24
#define LIS_EN_DEVICE_CONFIG  0x3E

#define LIS_CTRL1_WAKE_XYZ    0x17 /* WU_X/Y/Z_EN | IF_ADD_INC */
#define LIS_CTRL5_25HZ_ULP_2G 0x30 /* ODR 25 Hz ultra-low-power, ±2 g */
#define LIS_INT_EN_LATCHED    0x03 /* INTERRUPTS_ENABLE | LIR (chốt tới khi đọc ALL_INT_SRC) */
#define LIS_MD1_INT1_WU       0x20 /* wake-up -> INT1 */
#define LIS_WAKE_THS          2    /* x31,25 mg (FS/64 ở ±2 g) ~ 62 mg */

static const struct spi_dt_spec lis = SPI_DT_SPEC_GET(DT_NODELABEL(lis2dux12), SPI_OP);
static const struct gpio_dt_spec lis_int1 = GPIO_DT_SPEC_GET(DT_NODELABEL(lis2dux12), irq_gpios);

static int lis_write(uint8_t reg, uint8_t val)
{
	uint8_t tx[2] = {reg & 0x7F, val};
	const struct spi_buf b = {.buf = tx, .len = 2};
	const struct spi_buf_set s = {.buffers = &b, .count = 1};

	return spi_write_dt(&lis, &s);
}

static int lis_read(uint8_t reg, uint8_t *val)
{
	uint8_t tx[2] = {reg | 0x80, 0}, rx[2];
	const struct spi_buf tb = {.buf = tx, .len = 2};
	const struct spi_buf rb = {.buf = rx, .len = 2};
	const struct spi_buf_set ts = {.buffers = &tb, .count = 1};
	const struct spi_buf_set rs = {.buffers = &rb, .count = 1};
	int err = spi_transceive_dt(&lis, &ts, &rs);

	*val = rx[1];
	return err;
}

int lis_init(void)
{
	uint8_t id = 0, tmp;
	int err;

	if (!spi_is_ready_dt(&lis)) {
		return -ENODEV;
	}
	gpio_pin_configure_dt(&lis_int1, GPIO_INPUT);
	/* Cấp nguồn xong LIS2DUX12 nằm ở deep power-down, phải ghi SOFT_PD rồi chờ 25 ms (AN5909) */
	err = lis_write(LIS_EN_DEVICE_CONFIG, 0x01);
	k_msleep(25);
	err = err ?: lis_read(LIS_WHO_AM_I, &id);
	if (err || id != LIS_WHO_AM_I_VAL) {
		LOG_ERR("LIS2DUX12 not found (err %d id 0x%02x)", err, id);
		return err ?: -EIO;
	}
	/* Lúc thức không cần: tắt ngắt, về power-down, xóa ngắt đã chốt từ lần ngủ trước */
	err = lis_write(LIS_INTERRUPT_CFG, 0x00);
	err = err ?: lis_write(LIS_CTRL5, 0x00);
	err = err ?: lis_read(LIS_ALL_INT_SRC, &tmp);
	return err;
}

int lis_arm_wake(void)
{
	uint8_t tmp;
	int err;

	/* Wake-up của LIS2DUX12 dùng bộ lọc slope (hiệu hai mẫu) nên trọng lực tự bị loại */
	err = lis_write(LIS_CTRL1, LIS_CTRL1_WAKE_XYZ);
	err = err ?: lis_write(LIS_WAKE_UP_THS, LIS_WAKE_THS);
	err = err ?: lis_write(LIS_WAKE_UP_DUR, 0x00);
	err = err ?: lis_write(LIS_MD1_CFG, LIS_MD1_INT1_WU);
	err = err ?: lis_write(LIS_INTERRUPT_CFG, LIS_INT_EN_LATCHED);
	err = err ?: lis_write(LIS_CTRL5, LIS_CTRL5_25HZ_ULP_2G);
	k_msleep(100); /* bỏ qua vài mẫu đầu */
	err = err ?: lis_read(LIS_ALL_INT_SRC, &tmp);
	err = err ?: gpio_pin_interrupt_configure_dt(&lis_int1, GPIO_INT_LEVEL_ACTIVE);
	return err;
}
