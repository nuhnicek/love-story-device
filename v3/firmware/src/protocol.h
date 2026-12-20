#ifndef KEYCHAIN_PROTOCOL_H
#define KEYCHAIN_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "identity.h"

#define KC_PROTOCOL_VERSION 1U
#define KC_PROTOCOL_HEADER_SIZE 36U
#define KC_PROTOCOL_MAX_PAYLOAD 4096U
#define KC_PROTOCOL_MAX_ERROR_MESSAGE 256U

enum kc_frame_type {
	KC_TYPE_HELLO = 0x01,
	KC_TYPE_HELLO_OK = 0x02,
	KC_TYPE_PRESSED = 0x03,
	KC_TYPE_RELEASED = 0x04,
	KC_TYPE_KEEPALIVE = 0x05,
	KC_TYPE_ACK = 0x06,
	KC_TYPE_ERROR = 0x07,
	KC_TYPE_FIND_RESERVED = 0x08,
	KC_TYPE_FIND_RESULT_RESERVED = 0x09,
	KC_TYPE_TELEMETRY_RESERVED = 0x0A,
};

enum kc_protocol_status {
	KC_PROTO_OK = 0,
	KC_PROTO_FRAME = 1,
	KC_PROTO_NEED_MORE = 2,
	KC_PROTO_ERR_ARGUMENT = -1,
	KC_PROTO_ERR_BAD_VERSION = -2,
	KC_PROTO_ERR_UNKNOWN_TYPE = -3,
	KC_PROTO_ERR_RESERVED_TYPE = -4,
	KC_PROTO_ERR_INVALID_FLAGS = -5,
	KC_PROTO_ERR_PAYLOAD_TOO_LARGE = -6,
	KC_PROTO_ERR_INVALID_PAYLOAD = -7,
	KC_PROTO_ERR_INVALID_HEADER = -8,
	KC_PROTO_ERR_BUFFER_TOO_SMALL = -9,
};

struct kc_frame {
	uint8_t version;
	uint8_t type;
	uint16_t flags;
	uint32_t seq;
	uint64_t session;
	uint8_t device_id[KC_ID_SIZE];
	uint8_t group_id[KC_ID_SIZE];
	const uint8_t *payload;
	uint32_t payload_len;
};

struct kc_stream {
	uint8_t header[KC_PROTOCOL_HEADER_SIZE];
	size_t header_len;
	struct kc_frame pending;
	uint32_t payload_target;
	uint32_t payload_len;
	uint8_t payload[KC_PROTOCOL_MAX_PAYLOAD];
	bool have_header;
};

const char *kc_frame_type_name(uint8_t type);
const char *kc_protocol_status_name(enum kc_protocol_status status);

enum kc_protocol_status kc_frame_validate(const struct kc_frame *frame);
enum kc_protocol_status kc_frame_encode(const struct kc_frame *frame, uint8_t *out,
					size_t out_size, size_t *written);

void kc_stream_init(struct kc_stream *stream);
void kc_stream_reset(struct kc_stream *stream);
enum kc_protocol_status kc_stream_push(struct kc_stream *stream, const uint8_t *data,
				       size_t data_len, struct kc_frame *out, size_t *consumed);

enum kc_protocol_status kc_frame_error_info(const struct kc_frame *frame, uint8_t *code,
					     const uint8_t **message, size_t *message_len);

#endif
