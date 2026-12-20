#include "sender_state.h"

#include <string.h>

static void clear_action(struct kc_sender_action *out)
{
	if (out != NULL) {
		memset(out, 0, sizeof(*out));
		out->kind = KC_SENDER_ACTION_NONE;
	}
}

static void arm_ack(struct kc_sender_state *state, uint64_t session, uint32_t seq,
		    uint64_t now_ms)
{
	state->ack_pending = true;
	state->ack_session = session;
	state->ack_seq = seq;
	state->ack_deadline = now_ms + KC_SENDER_ACK_TIMEOUT_MS;
	state->keepalive_deadline = now_ms + KC_SENDER_KEEPALIVE_MS;
}

void kc_sender_init(struct kc_sender_state *state, uint64_t boot_counter)
{
	if (state == NULL) {
		return;
	}
	memset(state, 0, sizeof(*state));
	state->boot_counter = boot_counter;
}

void kc_sender_set_connected(struct kc_sender_state *state, bool connected, uint64_t now_ms,
			     struct kc_sender_action *out)
{
	clear_action(out);
	if (state == NULL || state->connected == connected) {
		return;
	}

	if (!connected) {
		state->connected = false;
		state->ack_pending = false;
		state->ack_deadline = 0U;
		state->refresh_deadline = 0U;
		state->keepalive_deadline = 0U;
		return;
	}

	state->connected = true;
	state->ack_pending = false;
	state->ack_deadline = 0U;
	state->refresh_deadline = 0U;
	state->keepalive_seq = 0U;
	state->keepalive_deadline = now_ms + KC_SENDER_KEEPALIVE_MS;

	if (!state->pressed) {
		return;
	}

	state->last_seq++;
	arm_ack(state, state->session, state->last_seq, now_ms);
	state->refresh_deadline = now_ms + KC_SENDER_REFRESH_MS;
	if (out != NULL) {
		out->kind = KC_SENDER_ACTION_PRESSED;
		out->session = state->session;
		out->seq = state->last_seq;
	}
}

void kc_sender_press(struct kc_sender_state *state, uint64_t now_ms,
		     struct kc_sender_action *out)
{
	clear_action(out);
	if (state == NULL || state->pressed) {
		return;
	}

	state->pressed = true;
	state->press_counter++;
	if (state->press_counter == 0U) {
		state->press_counter = 1U;
	}
	state->session = (state->boot_counter << 32) | (uint64_t)state->press_counter;
	state->last_seq = 0U;
	state->refresh_deadline = 0U;

	if (!state->connected) {
		return;
	}

	state->last_seq = 1U;
	arm_ack(state, state->session, state->last_seq, now_ms);
	state->refresh_deadline = now_ms + KC_SENDER_REFRESH_MS;
	if (out != NULL) {
		out->kind = KC_SENDER_ACTION_PRESSED;
		out->session = state->session;
		out->seq = state->last_seq;
	}
}

void kc_sender_release(struct kc_sender_state *state, uint64_t now_ms,
		       struct kc_sender_action *out)
{
	clear_action(out);
	if (state == NULL || !state->pressed) {
		return;
	}

	state->pressed = false;
	state->refresh_deadline = 0U;
	if (!state->connected) {
		return;
	}

	state->last_seq++;
	arm_ack(state, state->session, state->last_seq, now_ms);
	if (out != NULL) {
		out->kind = KC_SENDER_ACTION_RELEASED;
		out->session = state->session;
		out->seq = state->last_seq;
	}
}

bool kc_sender_on_ack(struct kc_sender_state *state, uint64_t session, uint32_t seq)
{
	if (state == NULL || !state->ack_pending || state->ack_session != session ||
	    state->ack_seq != seq) {
		return false;
	}
	state->ack_pending = false;
	state->ack_deadline = 0U;
	return true;
}

bool kc_sender_tick(struct kc_sender_state *state, uint64_t now_ms, bool remote_active,
		    struct kc_sender_action *out)
{
	clear_action(out);
	if (state == NULL || !state->connected) {
		return false;
	}

	if (state->ack_pending) {
		if (now_ms >= state->ack_deadline) {
			state->ack_pending = false;
			state->ack_deadline = 0U;
			return true;
		}
		return false;
	}

	if (state->pressed) {
		if (now_ms < state->refresh_deadline) {
			return false;
		}
		state->last_seq++;
		arm_ack(state, state->session, state->last_seq, now_ms);
		state->refresh_deadline = now_ms + KC_SENDER_REFRESH_MS;
		if (out != NULL) {
			out->kind = KC_SENDER_ACTION_PRESSED;
			out->session = state->session;
			out->seq = state->last_seq;
		}
		return false;
	}

	if (remote_active) {
		return false;
	}
	if (now_ms < state->keepalive_deadline) {
		return false;
	}

	state->keepalive_seq++;
	arm_ack(state, 0U, state->keepalive_seq, now_ms);
	if (out != NULL) {
		out->kind = KC_SENDER_ACTION_KEEPALIVE;
		out->session = 0U;
		out->seq = state->keepalive_seq;
	}
	return false;
}

bool kc_sender_is_pressed(const struct kc_sender_state *state)
{
	return state != NULL && state->pressed;
}

bool kc_sender_ack_pending(const struct kc_sender_state *state)
{
	return state != NULL && state->ack_pending;
}
