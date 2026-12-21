/*
 * Side button (P0.30), motor (P0.05 PWM through Q1), RGB heart (15 x WL-ICLED on P0.06
 * through U7, powered by U6 from P0.19) and the USB-plugged pin (P0.31).
 * Pins come from the devicetree overlay in boards/.
 */
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/drivers/led_strip.h>
#include <zephyr/pm/device.h>
#include <zephyr/logging/log.h>
#include "io.h"

LOG_MODULE_REGISTER(io, LOG_LEVEL_INF);

#define USER DT_PATH(zephyr_user)
#define HEART DT_ALIAS(led_strip)
#define NLEDS DT_PROP(HEART, chain_length)

#define GESTURE_END_MS 1500 /* no new press for this long = gesture finished */
#define DEBOUNCE_MS 20

static const struct gpio_dt_spec btn = GPIO_DT_SPEC_GET(USER, btn_gpios);
static const struct gpio_dt_spec usb_det = GPIO_DT_SPEC_GET(USER, usb_det_gpios);
static const struct gpio_dt_spec led_en = GPIO_DT_SPEC_GET(USER, led_en_gpios);
static const struct pwm_dt_spec motor_pwm = PWM_DT_SPEC_GET(USER);
static const struct device *const strip = DEVICE_DT_GET(HEART);
static const struct device *const uart = DEVICE_DT_GET(DT_CHOSEN(zephyr_console));

K_MSGQ_DEFINE(gesture_q, sizeof(struct gesture), 4, 1);

/* ------------------------------------------------------------------ outputs */

static void motor(bool on)
{
	uint32_t pulse = on ? motor_pwm.period / 100 * CONFIG_KEYCHAIN_MOTOR_DUTY : 0;

	pwm_set_pulse_dt(&motor_pwm, pulse);
}

/* whole heart one colour; black cuts the LED supply (each LED draws ~1 mA even when dark) */
static void heart(uint8_t r, uint8_t g, uint8_t b)
{
	static struct led_rgb px[NLEDS];
	static bool powered;
	const uint16_t k = CONFIG_KEYCHAIN_LED_BRIGHTNESS;

	if (!(r | g | b)) {
		gpio_pin_set_dt(&led_en, 0);
		powered = false;
		return;
	}
	if (!powered) {
		gpio_pin_set_dt(&led_en, 1);
		k_msleep(2); /* VLED up, LEDs out of power-on reset */
		powered = true;
	}
	for (int i = 0; i < NLEDS; i++) {
		px[i] = (struct led_rgb){.r = r * k / 255, .g = g * k / 255, .b = b * k / 255};
	}
	led_strip_update_rgb(strip, px, NLEDS);
}

#define PINK 255, 10, 50
#define GREEN 0, 255, 40
#define RED 255, 0, 0
#define OFF 0, 0, 0

static void both(bool on, uint8_t r, uint8_t g, uint8_t b)
{
	motor(on);
	if (on) {
		heart(r, g, b);
	} else {
		heart(OFF);
	}
}

/* slow fade of the pink heart after a message, so it "glows out" */
static void fade_out(void)
{
	for (int v = 255; v > 0; v -= 15) {
		heart(255 * v / 255, 10 * v / 255, 50 * v / 255);
		k_msleep(20);
	}
	heart(OFF);
}

enum { FX_BOOT, FX_SENT, FX_ERROR, FX_BUZZ, FX_TAPS };

struct fx {
	uint8_t kind;
	uint8_t n;
	uint8_t taps[PROTO_MAX_TAPS];
};

K_MSGQ_DEFINE(fx_q, sizeof(struct fx), 4, 1);

static void fx_put(uint8_t kind)
{
	struct fx f = {.kind = kind};

	k_msgq_put(&fx_q, &f, K_NO_WAIT);
}

void fx_boot(void) { fx_put(FX_BOOT); }
void fx_sent(void) { fx_put(FX_SENT); }
void fx_error(void) { fx_put(FX_ERROR); }
void fx_buzz(void) { fx_put(FX_BUZZ); }

void fx_taps(const uint8_t *taps, uint8_t n)
{
	struct fx f = {.kind = FX_TAPS, .n = MIN(n, PROTO_MAX_TAPS)};

	memcpy(f.taps, taps, f.n);
	k_msgq_put(&fx_q, &f, K_NO_WAIT);
}

static void blips(int k, uint8_t r, uint8_t g, uint8_t b)
{
	while (k--) {
		both(true, r, g, b);
		k_msleep(60);
		both(false, OFF);
		k_msleep(140);
	}
}

static void fx_thread(void *a, void *b, void *c)
{
	struct fx f;

	for (;;) {
		k_msgq_get(&fx_q, &f, K_FOREVER);
		switch (f.kind) {
		case FX_BOOT: /* bring-up: R, G, B, white, pink (checks colour order) */
			for (;;) { /* bring-up: loop forever */
				/* resend constantly: WS2812s power up dark, so a late VLED still shows pink */
				heart(PINK); k_msleep(200);
			}
			fade_out();
			break;
		case FX_SENT:
			blips(2, GREEN);
			break;
		case FX_ERROR:
			both(true, RED);
			k_msleep(800);
			both(false, OFF);
			break;
		case FX_BUZZ: /* 1.5 s: three pulses, like v1/v2 */
			for (int i = 0; i < 3; i++) {
				both(true, PINK);
				k_msleep(300);
				both(false, OFF);
				k_msleep(200);
			}
			both(true, PINK);
			motor(false);
			fade_out();
			break;
		case FX_TAPS: /* press, gap, press ... in 10 ms units */
			for (int i = 0; i < f.n; i++) {
				both(!(i & 1), PINK);
				k_msleep(f.taps[i] * 10);
			}
			both(true, PINK);
			motor(false);
			fade_out();
			break;
		}
	}
}

K_THREAD_DEFINE(fx_tid, 1024, fx_thread, NULL, NULL, NULL, 6, 0, 0);

#include <zephyr/shell/shell.h>
#include <stdlib.h>
static int cmd_heart(const struct shell *sh, size_t argc, char **argv)
{
	heart(atoi(argv[1]), atoi(argv[2]), atoi(argv[3]));
	return 0;
}
static int cmd_motor(const struct shell *sh, size_t argc, char **argv)
{
	motor(atoi(argv[1]) != 0);
	return 0;
}
SHELL_CMD_ARG_REGISTER(heart, NULL, "heart <r> <g> <b> (0 0 0 = off)", cmd_heart, 4, 0);
SHELL_CMD_ARG_REGISTER(motor, NULL, "motor <0|1>", cmd_motor, 2, 0);

/* ------------------------------------------------------------------ button */

static K_SEM_DEFINE(btn_sem, 0, 1);
static struct gpio_callback btn_cb, usb_cb;

static void btn_isr(const struct device *d, struct gpio_callback *cb, uint32_t pins)
{
	k_sem_give(&btn_sem);
}

static bool pressed(void)
{
	return gpio_pin_get_dt(&btn) == 1;
}

/* time how long the button stays pressed / released; a gap of max_ms ends the gesture */
static uint32_t measure(bool level, uint32_t max_ms)
{
	int64_t t0 = k_uptime_get();

	for (;;) {
		if (pressed() != level) {
			k_msleep(DEBOUNCE_MS);
			if (pressed() != level) {
				break;
			}
		}
		if (!level && k_uptime_get() - t0 >= max_ms) {
			return max_ms;
		}
		k_msleep(5);
	}
	return MIN(k_uptime_get() - t0, max_ms);
}

static uint8_t to10ms(uint32_t ms)
{
	return CLAMP((ms + 5) / 10, 1, 255);
}

static void gesture_thread(void *a, void *b, void *c)
{
	struct gesture g;

	for (;;) {
		k_sem_take(&btn_sem, K_FOREVER);
		k_msleep(DEBOUNCE_MS);
		if (!pressed()) {
			continue;
		}
		g.n = 0;
		for (;;) {
			g.taps[g.n++] = to10ms(measure(true, 2550));
			if (g.n >= PROTO_MAX_TAPS) {
				break;
			}
			uint32_t gap = measure(false, GESTURE_END_MS);

			if (gap >= GESTURE_END_MS) {
				break;
			}
			g.taps[g.n++] = to10ms(gap);
		}
		LOG_INF("gesture: %u values, first %u0 ms", g.n, g.taps[0]);
		k_msgq_put(&gesture_q, &g, K_NO_WAIT);
		k_sem_reset(&btn_sem);
	}
}

K_THREAD_DEFINE(gesture_tid, 1024, gesture_thread, NULL, NULL, NULL, 5, 0, 0);

/* ------------------------------------------------------------------ USB plugged */

/* The CP2102N is powered from USB only. While USB is out the UART is suspended: its pins
 * go to the disconnected sleep state, so nothing back-powers the CP2102N and the UART's
 * clock doesn't run (~0.5 mA). */
static void usb_work_fn(struct k_work *w)
{
	bool in = gpio_pin_get_dt(&usb_det) == 1;

	pm_device_action_run(uart, in ? PM_DEVICE_ACTION_RESUME : PM_DEVICE_ACTION_SUSPEND);
	LOG_INF("USB %s", in ? "plugged in" : "unplugged");
}

static K_WORK_DELAYABLE_DEFINE(usb_work, usb_work_fn);

static void usb_isr(const struct device *d, struct gpio_callback *cb, uint32_t pins)
{
	k_work_reschedule(&usb_work, K_MSEC(50)); /* debounce the plug */
}

int io_init(void)
{
	if (!gpio_is_ready_dt(&btn) || !pwm_is_ready_dt(&motor_pwm) || !device_is_ready(strip)) {
		LOG_ERR("io devices not ready");
		return -ENODEV;
	}
	gpio_pin_configure_dt(&led_en, GPIO_OUTPUT_INACTIVE);
	gpio_pin_configure_dt(&btn, GPIO_INPUT);
	gpio_pin_configure_dt(&usb_det, GPIO_INPUT);

	gpio_init_callback(&btn_cb, btn_isr, BIT(btn.pin));
	gpio_add_callback_dt(&btn, &btn_cb);
	gpio_pin_interrupt_configure_dt(&btn, GPIO_INT_EDGE_TO_ACTIVE);

	gpio_init_callback(&usb_cb, usb_isr, BIT(usb_det.pin));
	gpio_add_callback_dt(&usb_det, &usb_cb);
	gpio_pin_interrupt_configure_dt(&usb_det, GPIO_INT_EDGE_BOTH);
	k_work_reschedule(&usb_work, K_NO_WAIT);
	return 0;
}
