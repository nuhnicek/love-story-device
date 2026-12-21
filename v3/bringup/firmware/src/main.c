/*
 * GSM touch keychain v3: nRF9151 (LTE-M / NB-IoT), same relay server and line protocol
 * as v1/v2 (firmware/keychain/protocol.h, server/relay.py).
 *
 *   short press (< 0.5 s)        -> "BUZZ": partner vibrates + heart glows
 *   long press or tap sequence   -> "TAP":  partner replays the exact rhythm
 *
 * One TCP connection to the relay stays open. The modem sits in RRC idle with eDRX
 * between transfers, so the server can push to us; a PING every
 * CONFIG_KEYCHAIN_HEARTBEAT_MIN minutes keeps the operator's NAT mapping open.
 */
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/socket.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/dfu/mcuboot.h>
#include <modem/lte_lc.h>
#include <modem/nrf_modem_lib.h>
#include <nrf_modem_at.h>
#include <stdio.h>
#include "io.h"

LOG_MODULE_REGISTER(keychain, LOG_LEVEL_INF);

#define REPLY_MS 20000
#define POLL_MS 250 /* how often the loop looks at the gesture queue */

static int sock = -1;
static bool connected, denied;
static char rxline[PROTO_LINE_MAX];
static size_t rxlen;
static bool rx_overflow;
static uint8_t last_type;
static uint16_t last_id, last_played = 0xFFFF, seq;

/* ------------------------------------------------------------------ TCP lines */

static void drop(void)
{
	if (sock >= 0) {
		zsock_close(sock);
	}
	sock = -1;
	connected = false;
}

static bool send_line(const char *s)
{
	size_t n = strlen(s);

	while (n) {
		ssize_t k = zsock_send(sock, s, n, 0);

		if (k <= 0) {
			LOG_WRN("send failed: %d", errno);
			return false;
		}
		s += k;
		n -= k;
	}
	return true;
}

static void on_line(const char *line)
{
	proto_msg_t m;
	uint8_t t = proto_parse(line, &m);
	char ack[16];

	switch (t) {
	case MSG_BUZZ:
	case MSG_TAP:
		if (m.id != last_played) { /* the server resends if our ACK got lost */
			last_played = m.id;
			if (t == MSG_BUZZ) {
				fx_buzz();
			} else {
				fx_taps(m.taps, m.n);
			}
		}
		snprintf(ack, sizeof(ack), "ACK %u\n", m.id);
		send_line(ack);
		break;
	case MSG_NONE:
		LOG_WRN("unknown line: %s", line);
		break;
	default:
		last_type = t;
		last_id = m.id;
		denied |= (t == MSG_DENIED);
	}
}

/* read whatever arrived within timeout_ms; returns -1 if the connection is gone */
static int pump(int timeout_ms)
{
	struct zsock_pollfd p = {.fd = sock, .events = ZSOCK_POLLIN};
	char buf[64];
	int r = zsock_poll(&p, 1, timeout_ms);

	if (r <= 0) {
		return r;
	}
	ssize_t n = zsock_recv(sock, buf, sizeof(buf), ZSOCK_MSG_DONTWAIT);

	if (n <= 0) {
		LOG_WRN("connection closed (%d)", n < 0 ? errno : 0);
		return -1;
	}
	for (ssize_t i = 0; i < n; i++) {
		char c = buf[i];

		if (c == '\r') {
			continue;
		}
		if (c == '\n') {
			rxline[rxlen] = 0;
			if (rxlen && !rx_overflow) {
				on_line(rxline);
			}
			rxlen = 0;
			rx_overflow = false;
		} else if (rxlen < sizeof(rxline) - 1) {
			rxline[rxlen++] = c;
		} else {
			rx_overflow = true;
		}
	}
	return 1;
}

static bool wait_reply(uint8_t type, uint16_t id)
{
	int64_t end = k_uptime_get() + REPLY_MS;

	while (k_uptime_get() < end) {
		if (last_type == type && (type != MSG_OK || last_id == id)) {
			return true;
		}
		if (denied || pump(end - k_uptime_get()) < 0) {
			return false;
		}
	}
	return false;
}

/* ------------------------------------------------------------------ connection */

static bool server_connect(void)
{
	struct zsock_addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
	struct zsock_addrinfo *res;
	char port[8], hello[80];

	drop();
	if (lte_lc_connect()) { /* returns at once if already registered */
		LOG_WRN("no LTE network");
		return false;
	}
	snprintf(port, sizeof(port), "%d", CONFIG_KEYCHAIN_SERVER_PORT);
	if (zsock_getaddrinfo(CONFIG_KEYCHAIN_SERVER_HOST, port, &hints, &res)) {
		LOG_WRN("DNS failed for %s", CONFIG_KEYCHAIN_SERVER_HOST);
		return false;
	}
	sock = zsock_socket(res->ai_family, SOCK_STREAM, IPPROTO_TCP);
	bool ok = sock >= 0 && zsock_connect(sock, res->ai_addr, res->ai_addrlen) == 0;

	zsock_freeaddrinfo(res);
	if (!ok) {
		LOG_WRN("TCP connect failed: %d", errno);
		drop();
		return false;
	}
	rxlen = 0;
	last_type = MSG_NONE;
	snprintf(hello, sizeof(hello), "HELLO %d %s\n", CONFIG_KEYCHAIN_DEVICE_ID,
		 CONFIG_KEYCHAIN_TOKEN);
	if (!send_line(hello) || !wait_reply(MSG_WELCOME, 0)) {
		LOG_WRN("%s", denied ? "server DENIED our token" : "no WELCOME");
		drop();
		return false;
	}
	LOG_INF("connected to %s:%d", CONFIG_KEYCHAIN_SERVER_HOST, CONFIG_KEYCHAIN_SERVER_PORT);
	connected = true;
	return true;
}

static int battery_mv(void)
{
	int mv = 0;

	nrf_modem_at_scanf("AT%XVBAT", "%%XVBAT: %d", &mv);
	return mv;
}

static void heartbeat(void)
{
	char ping[24];

	snprintf(ping, sizeof(ping), "PING %d\n", battery_mv());
	last_type = MSG_NONE;
	if (!send_line(ping) || !wait_reply(MSG_PONG, 0)) {
		LOG_WRN("no PONG, reconnecting");
		drop();
	}
}

static void send_gesture(const struct gesture *g)
{
	char line[PROTO_LINE_MAX];

	if (denied) {
		fx_error();
		return;
	}
	if (++seq > PROTO_MAX_ID) {
		seq = 1;
	}
	if (proto_is_buzz(g->taps, g->n)) {
		snprintf(line, sizeof(line), "BUZZ %u\n", seq);
	} else if (!proto_format_tap(line, sizeof(line), seq, g->taps, g->n)) {
		return;
	}
	for (int attempt = 0; attempt < 2; attempt++) {
		if (!connected && !server_connect()) {
			continue;
		}
		last_type = MSG_NONE;
		if (send_line(line) && wait_reply(MSG_OK, seq)) {
			fx_sent();
			return;
		}
		drop();
	}
	fx_error();
}

/* ------------------------------------------------------------------ watchdog */

/* resets the chip if the loop ever stops; longer than the worst blocking call
 * (LTE search, CONFIG_LTE_NETWORK_TIMEOUT = 10 min) */
static const struct device *const wdt = DEVICE_DT_GET(DT_ALIAS(watchdog0));
static int wdt_ch = -1;

static void wdt_start(void)
{
	struct wdt_timeout_cfg cfg = {
		.window.max = 15 * 60 * 1000,
		.flags = WDT_FLAG_RESET_SOC,
	};

	if (device_is_ready(wdt)) {
		wdt_ch = wdt_install_timeout(wdt, &cfg);
		wdt_setup(wdt, WDT_OPT_PAUSE_HALTED_BY_DBG);
	}
}

static void wdt_pet(void)
{
	if (wdt_ch >= 0) {
		wdt_feed(wdt, wdt_ch);
	}
}

/* ------------------------------------------------------------------ main */

/* bring-up: AT mailbox driven over SWD (USB serial is unreliable on board 1).
 * Host writes atbox_cmd, bumps atbox_seq, waits for atbox_done == atbox_seq, reads atbox_resp. */
volatile uint32_t atbox_seq, atbox_done;
volatile int32_t atbox_err;
char atbox_cmd[256];
char atbox_resp[2048];
volatile bool atbox_hold_net = true; /* keep main() from driving the modem */

static void atbox(void)
{
	for (;;) {
		uint32_t seq = atbox_seq;

		if (atbox_done != seq) {
			atbox_resp[0] = 0;
			atbox_err = nrf_modem_at_cmd(atbox_resp, sizeof(atbox_resp), "%s", atbox_cmd);
			atbox_done = seq;
		}
		k_msleep(20);
	}
}
K_THREAD_DEFINE(atbox_tid, 2048, atbox, NULL, NULL, NULL, 10, 0, 1000);

int main(void)
{
	/* reconnect back-off: 8 s, 30 s, 1 min, 5 min, 10 min (as v1/v2) */
	static const int backoff_s[] = {8, 30, 60, 300, 600};
	int fails = 0;
	int64_t retry_at = 0, last_ping = 0;
	struct gesture g;

	LOG_INF("keychain v3, device %d", CONFIG_KEYCHAIN_DEVICE_ID);
	boot_write_img_confirmed(); /* a new image that got this far stays */
	wdt_start();
	io_init();
	fx_boot();

	int err = nrf_modem_lib_init();

	if (err) {
		LOG_ERR("modem library init failed: %d", err);
	}
	{ /* bring-up: modem firmware version, model, battery */
		static char r[128];
		const char *q[] = {"AT+CGMR", "AT+CGMM", "AT%HWVERSION", "AT%XVBAT", "AT+CFUN?"};
		for (int i = 0; i < ARRAY_SIZE(q); i++) {
			int e = nrf_modem_at_cmd(r, sizeof(r), "%s", q[i]);
			LOG_INF("%s -> %d: %s", q[i], e, e ? "" : r);
		}
	}
	lte_lc_psm_req(false); /* PSM would make us unreachable for pushes */
	lte_lc_edrx_req(true);

	for (;;) {
		wdt_pet();
		if (!atbox_hold_net && !connected && !denied && k_uptime_get() >= retry_at) {
			if (server_connect()) {
				fails = 0;
				last_ping = k_uptime_get();
			} else {
				retry_at = k_uptime_get() +
					   backoff_s[MIN(fails, ARRAY_SIZE(backoff_s) - 1)] * 1000LL;
				fails++;
			}
		}
		if (k_msgq_get(&gesture_q, &g, connected ? K_NO_WAIT : K_MSEC(POLL_MS)) == 0) {
			send_gesture(&g);
		}
		if (connected && pump(POLL_MS) < 0) {
			drop();
		}
		if (connected &&
		    k_uptime_get() - last_ping >= CONFIG_KEYCHAIN_HEARTBEAT_MIN * 60000LL) {
			last_ping = k_uptime_get();
			heartbeat();
		}
	}
}
