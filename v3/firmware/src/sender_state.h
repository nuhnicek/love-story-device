#ifndef KEYCHAIN_SENDER_STATE_H
#define KEYCHAIN_SENDER_STATE_H

#include <stdbool.h>
#include <stdint.h>

#define KC_SENDER_REFRESH_MS 2500U
#define KC_SENDER_ACK_TIMEOUT_MS 1000U
#define KC_SENDER_KEEPALIVE_MS 120000U

enum kc_sender_action_kind {
	KC_SENDER_ACTION_NONE = 0,
	KC_SENDER_ACTION_PRESSED = 1,
	KC_SENDER_ACTION_RELEASED = 2,
	KC_SENDER_ACTION_KEEPALIVE = 3,
};

struct kc_sender_action {
	enum kc_sender_action_kind kind;
	uint64_t session;
	uint32_t seq;
};

struct kc_sender_state {
	uint64_t boot_counter;
	uint32_t press_counter;
	bool connected;
	bool pressed;
	uint64_t session;
	uint32_t last_seq;
	bool ack_pending;
	uint64_t ack_session;
	uint32_t ack_seq;
	uint64_t ack_deadline;
	uint64_t refresh_deadline;
	uint32_t keepalive_seq;
	uint64_t keepalive_deadline;
};

void kc_sender_init(struct kc_sender_state *state, uint64_t boot_counter);
void kc_sender_set_connected(struct kc_sender_state *state, bool connected, uint64_t now_ms,
			     struct kc_sender_action *out);
void kc_sender_press(struct kc_sender_state *state, uint64_t now_ms,
		     struct kc_sender_action *out);
void kc_sender_release(struct kc_sender_state *state, uint64_t now_ms,
		       struct kc_sender_action *out);
bool kc_sender_on_ack(struct kc_sender_state *state, uint64_t session, uint32_t seq);
bool kc_sender_tick(struct kc_sender_state *state, uint64_t now_ms, bool remote_active,
		    struct kc_sender_action *out);
bool kc_sender_is_pressed(const struct kc_sender_state *state);
bool kc_sender_ack_pending(const struct kc_sender_state *state);

#endif
