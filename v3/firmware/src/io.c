#include "io.h"

#include <stddef.h>

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/led_strip.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(keychain_io, LOG_LEVEL_INF);

#define USER_NODE DT_PATH(zephyr_user)
#define HEART_NODE DT_ALIAS(led_strip)
#define HEART_LED_COUNT DT_PROP(HEART_NODE, chain_length)

#define BUTTON_DEBOUNCE_MS 30U
#define HEART_POWER_UP_MS 2

#define HEART_PINK_R 255U
#define HEART_PINK_G 20U
#define HEART_PINK_B 70U

BUILD_ASSERT(HEART_LED_COUNT > 0, "LED strip must contain at least one pixel");

static const struct gpio_dt_spec button = GPIO_DT_SPEC_GET(USER_NODE, btn_gpios);
static const struct gpio_dt_spec usb_detect = GPIO_DT_SPEC_GET(USER_NODE, usb_det_gpios);
static const struct gpio_dt_spec led_enable = GPIO_DT_SPEC_GET(USER_NODE, led_en_gpios);
static const struct device *const led_strip = DEVICE_DT_GET(HEART_NODE);

static struct led_rgb pixels[HEART_LED_COUNT];
static bool raw_button;
static bool stable_button;
static uint64_t raw_button_since;
static bool heart_on;

int io_init(void)
{
	int err;
	int level;

	if (!gpio_is_ready_dt(&button) || !gpio_is_ready_dt(&usb_detect) ||
	    !gpio_is_ready_dt(&led_enable) || !device_is_ready(led_strip)) {
		LOG_ERR("required I/O devices are not ready");
		return -ENODEV;
	}

	err = gpio_pin_configure_dt(&led_enable, GPIO_OUTPUT_INACTIVE);
	if (err != 0) {
		LOG_ERR("configuring LED power failed: %d", err);
		return err;
	}
	(void)gpio_pin_set_dt(&led_enable, 0);
	heart_on = false;

	err = gpio_pin_configure_dt(&button, GPIO_INPUT);
	if (err != 0) {
		LOG_ERR("configuring button failed: %d", err);
		return err;
	}
	err = gpio_pin_configure_dt(&usb_detect, GPIO_INPUT);
	if (err != 0) {
		LOG_ERR("configuring USB detect failed: %d", err);
		return err;
	}

	level = gpio_pin_get_dt(&button);
	raw_button = level > 0;
	stable_button = raw_button;
	raw_button_since = (uint64_t)k_uptime_get();
	return 0;
}

bool io_tick(uint64_t now_ms)
{
	bool current = gpio_pin_get_dt(&button) > 0;

	if (current != raw_button) {
		raw_button = current;
		raw_button_since = now_ms;
	}
	if (raw_button != stable_button &&
	    now_ms - raw_button_since >= BUTTON_DEBOUNCE_MS) {
		stable_button = raw_button;
	}
	return stable_button;
}

bool io_button_pressed(void)
{
	return stable_button;
}

bool io_usb_present(void)
{
	return gpio_pin_get_dt(&usb_detect) > 0;
}

static void fill_heart(void)
{
	uint8_t red = (uint8_t)((HEART_PINK_R * CONFIG_KEYCHAIN_LED_BRIGHTNESS) / 255U);
	uint8_t green = (uint8_t)((HEART_PINK_G * CONFIG_KEYCHAIN_LED_BRIGHTNESS) / 255U);
	uint8_t blue = (uint8_t)((HEART_PINK_B * CONFIG_KEYCHAIN_LED_BRIGHTNESS) / 255U);

	for (size_t idx = 0U; idx < (size_t)HEART_LED_COUNT; idx++) {
		pixels[idx].r = red;
		pixels[idx].g = green;
		pixels[idx].b = blue;
	}
}

void io_heart_set(bool on)
{
	int err;

	if (!on) {
		if (heart_on) {
			(void)gpio_pin_set_dt(&led_enable, 0);
			heart_on = false;
		}
		return;
	}
	if (heart_on) {
		return;
	}

	err = gpio_pin_set_dt(&led_enable, 1);
	if (err != 0) {
		LOG_ERR("turning LED power on failed: %d", err);
		heart_on = false;
		return;
	}

	k_msleep(HEART_POWER_UP_MS);
	fill_heart();
	err = led_strip_update_rgb(led_strip, pixels, HEART_LED_COUNT);
	if (err != 0) {
		LOG_ERR("LED strip update failed: %d", err);
		(void)gpio_pin_set_dt(&led_enable, 0);
		heart_on = false;
		return;
	}
	heart_on = true;
}
