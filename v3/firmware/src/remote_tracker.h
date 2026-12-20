#ifndef KEYCHAIN_REMOTE_TRACKER_H
#define KEYCHAIN_REMOTE_TRACKER_H

#include <stdbool.h>
#include <stdint.h>

#include "protocol.h"

#define KC_REMOTE_MAX_SENDERS 16U
#define KC_REMOTE_TIMEOUT_MS 7500U

struct kc_remote_entry {
	bool used;
	uint8_t device_id[KC_ID_SIZE];
	bool has_session;
	uint64_t session;
	uint32_t last_seq;
	bool pressed;
	uint64_t expires_at;
};

struct kc_remote_tracker {
	struct kc_remote_entry senders[KC_REMOTE_MAX_SENDERS];
	uint64_t timeout_ms;
	bool heart_on;
};

void kc_remote_init(struct kc_remote_tracker *tracker, uint64_t timeout_ms);
bool kc_remote_handle_frame(struct kc_remote_tracker *tracker, const struct kc_frame *frame,
			    uint64_t now_ms);
bool kc_remote_tick(struct kc_remote_tracker *tracker, uint64_t now_ms);
bool kc_remote_heart_on(const struct kc_remote_tracker *tracker);

#endif
