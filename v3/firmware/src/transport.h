#ifndef KEYCHAIN_TRANSPORT_H
#define KEYCHAIN_TRANSPORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "identity.h"
#include "protocol.h"

#define KC_TLS_SEC_TAG 1
#define KC_TRANSPORT_INIT { .fd = -1 }

struct kc_transport {
	int fd;
	bool connected;
	struct kc_stream stream;
	uint8_t rx_buf[512];
	size_t rx_offset;
	size_t rx_len;
};

int kc_transport_init(void);
void kc_transport_close(struct kc_transport *transport);
int kc_transport_connect(struct kc_transport *transport, const struct kc_identity *identity);
int kc_transport_send(struct kc_transport *transport, const struct kc_identity *identity,
		      enum kc_frame_type type, uint64_t session, uint32_t seq);
int kc_transport_poll(struct kc_transport *transport, int timeout_ms, struct kc_frame *out);

#endif
