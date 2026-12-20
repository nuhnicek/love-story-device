#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>

#include <date_time.h>
#include <modem/modem_battery.h>
#include <zephyr/device.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/conn_mgr_connectivity.h>
#include <zephyr/net/net_event.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_mgmt.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>

#include "identity.h"
#include "io.h"
#include "protocol.h"
#include "remote_tracker.h"
#include "sender_state.h"
#include "transport.h"

LOG_MODULE_REGISTER(keychain_main, LOG_LEVEL_INF);

#define LOOP_SLEEP_MS 25
#define RECONNECT_MIN_MS 2000U
#define RECONNECT_MAX_MS 300000U
#define BATTERY_CHECK_MS 30000U
#define DATE_RETRY_MS 5000U
#define NETWORK_RETRY_MS 10000U
#define SETTINGS_BOOT_COUNTER "keychain_boot_counter"

struct app_ctx {
	struct kc_identity identity;
	struct kc_transport transport;
	struct kc_remote_tracker remote;
	struct kc_sender_state sender;
	bool button_pressed;
	bool low_battery;
	bool network_enabled;
	uint32_t backoff_ms;
	uint64_t next_connect_at;
	uint64_t next_battery_at;
	uint64_t next_date_at;
	uint64_t next_network_retry_at;
};

static const struct device *const watchdog = DEVICE_DT_GET(DT_ALIAS(watchdog0));
static int watchdog_channel = -1;
static struct net_mgmt_event_callback l4_callback;
static atomic_t l4_connected = ATOMIC_INIT(0);
static atomic_t network_retry_needed = ATOMIC_INIT(0);
static struct app_ctx app;

static void fatal_halt(const char *what, int err)
{
	LOG_ERR("fatal %s error: %d; halting with heart off", what, err);
	io_heart_set(false);
	for (;;) {
		k_sleep(K_SECONDS(1));
	}
}

static void watchdog_feed(void)
{
	if (watchdog_channel >= 0) {
		(void)wdt_feed(watchdog, watchdog_channel);
	}
}

static int watchdog_init(void)
{
	struct wdt_timeout_cfg cfg = {
		.window = {
			.min = 0U,
			.max = CONFIG_KEYCHAIN_WATCHDOG_MS,
		},
		.callback = NULL,
		.flags = WDT_FLAG_RESET_SOC,
	};
	int channel;
	int err;

	if (!device_is_ready(watchdog)) {
		LOG_ERR("watchdog device is not ready");
		return -ENODEV;
	}

	channel = wdt_install_timeout(watchdog, &cfg);
	if (channel < 0) {
		LOG_ERR("installing watchdog timeout failed: %d", channel);
		return channel;
	}

	err = wdt_setup(watchdog, WDT_OPT_PAUSE_HALTED_BY_DBG);
	if (err != 0) {
		LOG_ERR("starting watchdog failed: %d", err);
		return err;
	}
	watchdog_channel = channel;
	return 0;
}

static int boot_counter_next(uint32_t *out)
{
	uint32_t counter = 0U;
	ssize_t loaded;
	int err;

	loaded = settings_load_one(SETTINGS_BOOT_COUNTER, &counter, sizeof(counter));
	if (loaded < 0) {
		LOG_ERR("loading boot counter failed: %d", (int)loaded);
		return (int)loaded;
	}
	if (loaded != 0 && loaded != (ssize_t)sizeof(counter)) {
		LOG_ERR("boot counter has unexpected size: %d", (int)loaded);
		return -EINVAL;
	}

	if (loaded == (ssize_t)sizeof(counter)) {
		if (counter == UINT32_MAX) {
			LOG_ERR("boot counter exhausted");
			return -EOVERFLOW;
		}
		counter++;
	} else {
		counter = 1U;
	}

	err = settings_save_one(SETTINGS_BOOT_COUNTER, &counter, sizeof(counter));
	if (err != 0) {
		LOG_ERR("saving boot counter failed: %d", err);
		return err;
	}
	*out = counter;
	return 0;
}

static void l4_event_handler(struct net_mgmt_event_callback *cb, uint64_t event,
			     struct net_if *iface)
{
	ARG_UNUSED(cb);
	ARG_UNUSED(iface);

	if (event == NET_EVENT_L4_CONNECTED) {
		atomic_set(&l4_connected, 1);
		atomic_clear(&network_retry_needed);
	} else if (event == NET_EVENT_L4_DISCONNECTED) {
		atomic_clear(&l4_connected);
	} else if (event == NET_EVENT_CONN_IF_TIMEOUT ||
		   event == NET_EVENT_CONN_IF_FATAL_ERROR) {
		atomic_clear(&l4_connected);
		atomic_set(&network_retry_needed, 1);
	}
}

static void start_network(struct app_ctx *ctx, uint64_t now)
{
	int err;

	err = conn_mgr_all_if_up(true);
	if (err != 0 && err != -EALREADY) {
		LOG_WRN("bringing network interfaces up failed: %d", err);
	}

	err = conn_mgr_all_if_connect(true);
	if (err != 0 && err != -EALREADY) {
		LOG_WRN("connecting network interfaces failed: %d", err);
		atomic_clear(&l4_connected);
		ctx->network_enabled = false;
		ctx->next_network_retry_at = now + NETWORK_RETRY_MS;
		return;
	}

	ctx->network_enabled = true;
	LOG_INF("network start requested");
}

static void schedule_reconnect(struct app_ctx *ctx, uint64_t now)
{
	uint32_t base = ctx->backoff_ms;
	uint32_t span;
	uint32_t jitter;
	uint32_t delay;

	if (base < RECONNECT_MIN_MS) {
		base = RECONNECT_MIN_MS;
	}
	if (base > RECONNECT_MAX_MS) {
		base = RECONNECT_MAX_MS;
	}

	span = base / 4U;
	jitter = span > 0U ?
		((k_cycle_get_32() ^ (uint32_t)now) % (span + 1U)) : 0U;
	delay = base + jitter;
	if (delay > RECONNECT_MAX_MS) {
		delay = RECONNECT_MAX_MS;
	}

	ctx->next_connect_at = now + delay;
	ctx->backoff_ms = base > (RECONNECT_MAX_MS / 2U) ? RECONNECT_MAX_MS : base * 2U;
	LOG_INF("reconnecting in %u ms", (unsigned int)delay);
}

static void log_relay_error(const struct kc_frame *frame)
{
	uint8_t code = 0U;
	const uint8_t *message = NULL;
	size_t message_len = 0U;
	char text[KC_PROTOCOL_MAX_ERROR_MESSAGE + 1U];

	if (kc_frame_error_info(frame, &code, &message, &message_len) != KC_PROTO_OK) {
		LOG_WRN("relay sent a malformed ERROR frame");
		return;
	}
	if (message_len > KC_PROTOCOL_MAX_ERROR_MESSAGE) {
		message_len = KC_PROTOCOL_MAX_ERROR_MESSAGE;
	}
	memcpy(text, message, message_len);
	text[message_len] = '\0';
	LOG_WRN("relay ERROR code=%u: %s", (unsigned int)code, text);
}

static void handle_disconnect(struct app_ctx *ctx, const char *reason, uint64_t now)
{
	struct kc_sender_action ignored;
	bool was_connected = ctx->transport.connected;

	kc_transport_close(&ctx->transport);
	kc_sender_set_connected(&ctx->sender, false, now, &ignored);
	kc_remote_init(&ctx->remote, KC_REMOTE_TIMEOUT_MS);
	io_heart_set(false);
	if (was_connected) {
		LOG_WRN("relay connection lost: %s", reason);
	}
	schedule_reconnect(ctx, now);
}

static void enter_low_battery(struct app_ctx *ctx, int millivolts, uint64_t now)
{
	struct kc_sender_action ignored;
	int err;

	LOG_WRN("battery low (%d mV); shutting down network and LEDs", millivolts);
	ctx->low_battery = true;
	io_heart_set(false);
	kc_transport_close(&ctx->transport);
	kc_sender_set_connected(&ctx->sender, false, now, &ignored);
	kc_remote_init(&ctx->remote, KC_REMOTE_TIMEOUT_MS);

	err = conn_mgr_all_if_disconnect(true);
	if (err != 0 && err != -EALREADY) {
		LOG_WRN("network disconnect failed: %d", err);
	}
	err = conn_mgr_all_if_down(true);
	if (err != 0 && err != -EALREADY) {
		LOG_WRN("network down failed: %d", err);
	}

	atomic_clear(&l4_connected);
	atomic_clear(&network_retry_needed);
	ctx->network_enabled = false;
	ctx->next_network_retry_at = 0U;
}

static void send_action(struct app_ctx *ctx, const struct kc_sender_action *action,
			uint64_t now)
{
	enum kc_frame_type type;
	int err;

	if (action->kind == KC_SENDER_ACTION_NONE || !ctx->transport.connected) {
		return;
	}

	switch (action->kind) {
	case KC_SENDER_ACTION_PRESSED:
		type = KC_TYPE_PRESSED;
		break;
	case KC_SENDER_ACTION_RELEASED:
		type = KC_TYPE_RELEASED;
		break;
	case KC_SENDER_ACTION_KEEPALIVE:
		type = KC_TYPE_KEEPALIVE;
		break;
	default:
		return;
	}

	err = kc_transport_send(&ctx->transport, &ctx->identity, type,
				action->session, action->seq);
	if (err != 0) {
		handle_disconnect(ctx, "send failed", now);
	}
}

static bool handle_frame(struct app_ctx *ctx, const struct kc_frame *frame, uint64_t now)
{
	if (frame->type == KC_TYPE_ERROR) {
		log_relay_error(frame);
		return false;
	}

	if (frame->type == KC_TYPE_ACK) {
		if (!kc_bytes_equal(frame->device_id, ctx->identity.device_id, KC_ID_SIZE) ||
		    !kc_bytes_equal(frame->group_id, ctx->identity.group_id, KC_ID_SIZE)) {
			LOG_WRN("ignoring ACK with wrong identity");
			return true;
		}
		(void)kc_sender_on_ack(&ctx->sender, frame->session, frame->seq);
		return true;
	}

	if (frame->type == KC_TYPE_PRESSED || frame->type == KC_TYPE_RELEASED) {
		if (!kc_bytes_equal(frame->group_id, ctx->identity.group_id, KC_ID_SIZE) ||
		    kc_bytes_equal(frame->device_id, ctx->identity.device_id, KC_ID_SIZE)) {
			LOG_WRN("ignoring frame from wrong group or self");
			return true;
		}
		(void)kc_remote_handle_frame(&ctx->remote, frame, now);
		return true;
	}

	LOG_WRN("unexpected relay frame type %u", (unsigned int)frame->type);
	return false;
}

static void drain_frames(struct app_ctx *ctx, uint64_t now)
{
	while (ctx->transport.connected) {
		struct kc_frame frame;
		int rc = kc_transport_poll(&ctx->transport, 0, &frame);

		if (rc == 0) {
			return;
		}
		if (rc < 0) {
			handle_disconnect(ctx, "receive failed", now);
			return;
		}
		if (!handle_frame(ctx, &frame, now)) {
			handle_disconnect(ctx, "relay rejected the session", now);
			return;
		}
	}
}

int main(void)
{
	struct app_ctx *ctx = &app;
	uint32_t boot_counter = 0U;
	uint64_t now;
	int err;

	ctx->transport.fd = -1;

	err = io_init();
	if (err != 0) {
		fatal_halt("I/O init", err);
	}
	io_heart_set(false);

	err = kc_identity_parse(&ctx->identity, CONFIG_KEYCHAIN_DEVICE_ID,
				CONFIG_KEYCHAIN_GROUP_ID, CONFIG_KEYCHAIN_TOKEN);
	if (err != KC_HEX_OK) {
		fatal_halt("identity", err);
	}

	err = settings_subsys_init();
	if (err != 0) {
		fatal_halt("settings init", err);
	}
	err = boot_counter_next(&boot_counter);
	if (err != 0) {
		fatal_halt("boot counter", err);
	}

	err = watchdog_init();
	if (err != 0) {
		fatal_halt("watchdog init", err);
	}
	watchdog_feed();

	err = kc_transport_init();
	if (err != 0) {
		fatal_halt("transport init", err);
	}

	kc_remote_init(&ctx->remote, KC_REMOTE_TIMEOUT_MS);
	kc_sender_init(&ctx->sender, (uint64_t)boot_counter);

	now = (uint64_t)k_uptime_get();
	(void)io_tick(now);
	ctx->button_pressed = io_button_pressed();

	atomic_clear(&l4_connected);
	atomic_clear(&network_retry_needed);
	net_mgmt_init_event_callback(&l4_callback, l4_event_handler,
				     NET_EVENT_L4_CONNECTED | NET_EVENT_L4_DISCONNECTED |
				     NET_EVENT_CONN_IF_TIMEOUT |
				     NET_EVENT_CONN_IF_FATAL_ERROR);
	net_mgmt_add_event_callback(&l4_callback);

	ctx->backoff_ms = RECONNECT_MIN_MS;
	ctx->next_connect_at = 0U;
	ctx->next_battery_at = 0U;
	ctx->next_date_at = 0U;
	ctx->next_network_retry_at = 0U;

	err = boot_write_img_confirmed();
	if (err != 0) {
		LOG_WRN("MCUboot image confirmation failed: %d", err);
	}

	if (sizeof(CONFIG_KEYCHAIN_NAME) > 1U) {
		LOG_INF("keychain %s boot counter %u", CONFIG_KEYCHAIN_NAME,
			(unsigned int)boot_counter);
	} else {
		LOG_INF("keychain boot counter %u", (unsigned int)boot_counter);
	}

	start_network(ctx, now);

	for (;;) {
		struct kc_sender_action action;
		bool button_now;

		watchdog_feed();
		now = (uint64_t)k_uptime_get();

		button_now = io_tick(now);
		if (button_now != ctx->button_pressed) {
			ctx->button_pressed = button_now;
			if (button_now) {
				kc_sender_press(&ctx->sender, now, &action);
			} else {
				kc_sender_release(&ctx->sender, now, &action);
			}
			send_action(ctx, &action, now);
		}

		if (ctx->transport.connected && ctx->network_enabled &&
		    atomic_get(&l4_connected) == 0) {
			handle_disconnect(ctx, "L4 connection lost", now);
		}

		drain_frames(ctx, now);

		if (ctx->transport.connected) {
			bool ack_timeout = kc_sender_tick(&ctx->sender, now,
							  kc_remote_heart_on(&ctx->remote),
							  &action);

			if (ack_timeout) {
				handle_disconnect(ctx, "relay ACK timeout", now);
			} else {
				send_action(ctx, &action, now);
			}
		}

		(void)kc_remote_tick(&ctx->remote, now);
		io_heart_set(kc_remote_heart_on(&ctx->remote));

		if (ctx->low_battery) {
			if (io_usb_present()) {
				LOG_INF("USB present; clearing low-battery latch");
				ctx->low_battery = false;
				ctx->backoff_ms = RECONNECT_MIN_MS;
				ctx->next_connect_at = now;
				ctx->next_battery_at = now + BATTERY_CHECK_MS;
				ctx->next_date_at = now;
				start_network(ctx, now);
			}
		} else {
			if (atomic_cas(&network_retry_needed, 1, 0)) {
				handle_disconnect(ctx, "LTE connection error", now);
				ctx->network_enabled = false;
				ctx->next_network_retry_at = now + NETWORK_RETRY_MS;
			}

			if (!ctx->network_enabled && now >= ctx->next_network_retry_at) {
				start_network(ctx, now);
			}

			if (atomic_get(&l4_connected) != 0) {
				if (!date_time_is_valid() && now >= ctx->next_date_at) {
					err = date_time_update_async(NULL);
					if (err != 0) {
						LOG_WRN("date/time update request failed: %d", err);
					}
					ctx->next_date_at = now + DATE_RETRY_MS;
				}

				if (now >= ctx->next_battery_at) {
					if (!io_usb_present()) {
						int millivolts = 0;

						err = modem_battery_voltage_get(&millivolts);
						if (err == 0 && millivolts > 0 &&
						    millivolts < CONFIG_KEYCHAIN_LOW_BATTERY_MV) {
							enter_low_battery(ctx, millivolts, now);
						} else if (err != 0) {
							LOG_WRN("battery voltage read failed: %d", err);
						}
					}
					ctx->next_battery_at = now + BATTERY_CHECK_MS;
				}

				if (!ctx->low_battery && !ctx->transport.connected &&
				    ctx->network_enabled && date_time_is_valid() &&
				    now >= ctx->next_connect_at) {
					watchdog_feed();
					err = kc_transport_connect(&ctx->transport,
								   &ctx->identity);
					watchdog_feed();
					if (err != 0) {
						LOG_WRN("relay connect failed: %d", err);
						schedule_reconnect(ctx, now);
					} else {
						uint64_t connected_at =
							(uint64_t)k_uptime_get();

						ctx->backoff_ms = RECONNECT_MIN_MS;
						kc_sender_set_connected(&ctx->sender, true,
									connected_at, &action);
						send_action(ctx, &action, connected_at);
					}
				}
			}
		}

		k_sleep(K_MSEC(LOOP_SLEEP_MS));
	}
}
