#include "remote_tracker.h"

#include <string.h>

#include "identity.h"

static void recalculate(struct kc_remote_tracker *tracker)
{
	for (size_t idx = 0; idx < KC_REMOTE_MAX_SENDERS; idx++) {
		const struct kc_remote_entry *entry = &tracker->senders[idx];

		if (entry->used && entry->pressed) {
			tracker->heart_on = true;
			return;
		}
	}
	tracker->heart_on = false;
}

void kc_remote_init(struct kc_remote_tracker *tracker, uint64_t timeout_ms)
{
	if (tracker == NULL) {
		return;
	}
	memset(tracker, 0, sizeof(*tracker));
	tracker->timeout_ms = timeout_ms == 0U ? KC_REMOTE_TIMEOUT_MS : timeout_ms;
}

bool kc_remote_tick(struct kc_remote_tracker *tracker, uint64_t now_ms)
{
	if (tracker == NULL) {
		return false;
	}

	for (size_t idx = 0; idx < KC_REMOTE_MAX_SENDERS; idx++) {
		struct kc_remote_entry *entry = &tracker->senders[idx];

		if (entry->used && entry->pressed && now_ms >= entry->expires_at) {
			entry->pressed = false;
			entry->expires_at = 0U;
		}
	}
	recalculate(tracker);
	return tracker->heart_on;
}

static struct kc_remote_entry *find_or_allocate(struct kc_remote_tracker *tracker,
						const uint8_t device_id[KC_ID_SIZE])
{
	struct kc_remote_entry *free_entry = NULL;

	for (size_t idx = 0; idx < KC_REMOTE_MAX_SENDERS; idx++) {
		struct kc_remote_entry *entry = &tracker->senders[idx];

		if (entry->used && kc_bytes_equal(entry->device_id, device_id, KC_ID_SIZE)) {
			return entry;
		}
		if (!entry->used && free_entry == NULL) {
			free_entry = entry;
		}
	}

	if (free_entry != NULL) {
		memset(free_entry, 0, sizeof(*free_entry));
		free_entry->used = true;
		memcpy(free_entry->device_id, device_id, KC_ID_SIZE);
	}
	return free_entry;
}

bool kc_remote_handle_frame(struct kc_remote_tracker *tracker, const struct kc_frame *frame,
			    uint64_t now_ms)
{
	struct kc_remote_entry *entry;
	bool accept = false;

	if (tracker == NULL) {
		return false;
	}
	kc_remote_tick(tracker, now_ms);

	if (frame == NULL || (frame->type != KC_TYPE_PRESSED && frame->type != KC_TYPE_RELEASED) ||
	    frame->session == 0U) {
		return tracker->heart_on;
	}

	entry = find_or_allocate(tracker, frame->device_id);
	if (entry == NULL) {
		return tracker->heart_on;
	}

	if (!entry->has_session || frame->session > entry->session) {
		entry->has_session = true;
		entry->session = frame->session;
		entry->last_seq = frame->seq;
		accept = true;
	} else if (frame->session == entry->session && frame->seq > entry->last_seq) {
		entry->last_seq = frame->seq;
		accept = true;
	}

	if (accept) {
		if (frame->type == KC_TYPE_PRESSED) {
			entry->pressed = true;
			entry->expires_at = now_ms + tracker->timeout_ms;
		} else {
			entry->pressed = false;
			entry->expires_at = 0U;
		}
		recalculate(tracker);
	}
	return tracker->heart_on;
}

bool kc_remote_heart_on(const struct kc_remote_tracker *tracker)
{
	return tracker != NULL && tracker->heart_on;
}
