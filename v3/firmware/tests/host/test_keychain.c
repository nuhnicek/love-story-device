#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "identity.h"
#include "protocol.h"
#include "remote_tracker.h"
#include "sender_state.h"

#define CHECK(condition)                                                           \
	do {                                                                       \
		if (!(condition)) {                                                \
			fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__,     \
				__LINE__, #condition);                             \
			exit(EXIT_FAILURE);                                        \
		}                                                                  \
	} while (0)

static const uint8_t device_a[KC_ID_SIZE] = { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U };
static const uint8_t device_b[KC_ID_SIZE] = { 11U, 12U, 13U, 14U, 15U, 16U, 17U, 18U };
static const uint8_t group_id[KC_ID_SIZE] = {
	0x21U, 0x22U, 0x23U, 0x24U, 0x25U, 0x26U, 0x27U, 0x28U
};

static void fill_id(uint8_t id[KC_ID_SIZE], uint8_t seed)
{
	for (size_t idx = 0U; idx < KC_ID_SIZE; idx++) {
		id[idx] = (uint8_t)(seed + idx);
	}
}

static void build_frame(struct kc_frame *frame, uint8_t type, uint64_t session,
			uint32_t seq, const uint8_t *device, const uint8_t *group,
			const uint8_t *payload, uint32_t payload_len)
{
	memset(frame, 0, sizeof(*frame));
	frame->version = KC_PROTOCOL_VERSION;
	frame->type = type;
	frame->seq = seq;
	frame->session = session;
	memcpy(frame->device_id, device, KC_ID_SIZE);
	memcpy(frame->group_id, group, KC_ID_SIZE);
	frame->payload = payload;
	frame->payload_len = payload_len;
}

static size_t encode_ok(const struct kc_frame *frame, uint8_t *out, size_t out_size)
{
	size_t written = 0U;

	CHECK(kc_frame_encode(frame, out, out_size, &written) == KC_PROTO_OK);
	return written;
}

static void check_sender_action(const struct kc_sender_action *action,
				enum kc_sender_action_kind kind, uint64_t session,
				uint32_t seq)
{
	CHECK(action->kind == kind);
	CHECK(action->session == session);
	CHECK(action->seq == seq);
}

static void test_identity(void)
{
	uint8_t bytes[KC_ID_SIZE];
	const uint8_t expected[KC_ID_SIZE] = { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U };
	struct kc_identity identity;

	CHECK(kc_parse_hex_fixed(" 0102030405060708 ", bytes, sizeof(bytes), true) ==
	      KC_HEX_OK);
	CHECK(memcmp(bytes, expected, sizeof(bytes)) == 0);
	CHECK(kc_parse_hex_fixed("AaBbCcDdEeFf0011", bytes, sizeof(bytes), true) ==
	      KC_HEX_OK);
	CHECK(kc_parse_hex_fixed("0000000000000000", bytes, sizeof(bytes), false) ==
	      KC_HEX_OK);
	CHECK(kc_parse_hex_fixed("0000000000000000", bytes, sizeof(bytes), true) ==
	      KC_HEX_ERR_ZERO);
	CHECK(kc_parse_hex_fixed("0102", bytes, sizeof(bytes), true) ==
	      KC_HEX_ERR_LENGTH);
	CHECK(kc_parse_hex_fixed("010203040506070g", bytes, sizeof(bytes), true) ==
	      KC_HEX_ERR_CHARACTER);
	CHECK(kc_parse_hex_fixed(NULL, bytes, sizeof(bytes), true) ==
	      KC_HEX_ERR_ARGUMENT);
	CHECK(kc_parse_hex_fixed("0102030405060708", NULL, sizeof(bytes), true) ==
	      KC_HEX_ERR_ARGUMENT);

	CHECK(kc_identity_parse(
		      &identity, "0102030405060708", "2122232425262728",
		      "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f") ==
	      KC_HEX_OK);
	CHECK(kc_bytes_equal(identity.device_id, expected, KC_ID_SIZE));
	CHECK(kc_bytes_equal(identity.group_id, group_id, KC_ID_SIZE));
	CHECK(identity.token[0] == 0x00U && identity.token[31] == 0x1fU);
	CHECK(kc_identity_parse(&identity, "0000000000000000", "2122232425262728",
				"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f") ==
	      KC_HEX_ERR_ZERO);
	CHECK(kc_bytes_equal(expected, expected, KC_ID_SIZE));
	CHECK(!kc_bytes_equal(expected, group_id, KC_ID_SIZE));
	CHECK(!kc_bytes_equal(NULL, expected, KC_ID_SIZE));
	CHECK(strcmp(kc_hex_status_name(KC_HEX_OK), "ok") == 0);
}

static void test_protocol_encoding_and_validation(void)
{
	struct kc_frame frame;
	struct kc_frame invalid;
	uint8_t wire[128];
	size_t written;
	size_t len;

	build_frame(&frame, KC_TYPE_PRESSED, UINT64_C(0x0102030405060708),
		    0xA1B2C3D4U, device_a, group_id, NULL, 0U);
	len = encode_ok(&frame, wire, sizeof(wire));
	CHECK(len == KC_PROTOCOL_HEADER_SIZE);
	CHECK(wire[0] == KC_PROTOCOL_VERSION);
	CHECK(wire[1] == KC_TYPE_PRESSED);
	CHECK(wire[2] == 0U && wire[3] == 0U);
	CHECK(wire[4] == 0xA1U && wire[5] == 0xB2U && wire[6] == 0xC3U && wire[7] == 0xD4U);
	CHECK(wire[8] == 0x01U && wire[9] == 0x02U && wire[10] == 0x03U &&
	      wire[11] == 0x04U && wire[12] == 0x05U && wire[13] == 0x06U &&
	      wire[14] == 0x07U && wire[15] == 0x08U);
	CHECK(memcmp(wire + 16, device_a, KC_ID_SIZE) == 0);
	CHECK(memcmp(wire + 24, group_id, KC_ID_SIZE) == 0);
	CHECK(wire[32] == 0U && wire[33] == 0U && wire[34] == 0U && wire[35] == 0U);

	invalid = frame;
	invalid.version = 2U;
	CHECK(kc_frame_validate(&invalid) == KC_PROTO_ERR_BAD_VERSION);
	invalid = frame;
	invalid.flags = 1U;
	CHECK(kc_frame_validate(&invalid) == KC_PROTO_ERR_INVALID_FLAGS);
	invalid = frame;
	invalid.type = KC_TYPE_FIND_RESERVED;
	CHECK(kc_frame_validate(&invalid) == KC_PROTO_ERR_RESERVED_TYPE);
	invalid = frame;
	invalid.type = 0x7fU;
	CHECK(kc_frame_validate(&invalid) == KC_PROTO_ERR_UNKNOWN_TYPE);
	invalid = frame;
	invalid.session = 0U;
	CHECK(kc_frame_validate(&invalid) == KC_PROTO_ERR_INVALID_PAYLOAD);
	invalid = frame;
	invalid.payload_len = KC_PROTOCOL_MAX_PAYLOAD + 1U;
	invalid.payload = (const uint8_t *)"x";
	CHECK(kc_frame_validate(&invalid) == KC_PROTO_ERR_PAYLOAD_TOO_LARGE);
	invalid = frame;
	invalid.payload_len = 1U;
	invalid.payload = (const uint8_t *)"x";
	CHECK(kc_frame_validate(&invalid) == KC_PROTO_ERR_INVALID_PAYLOAD);

	CHECK(kc_frame_encode(&frame, wire, KC_PROTOCOL_HEADER_SIZE - 1U, &written) ==
	      KC_PROTO_ERR_BUFFER_TOO_SMALL);
	CHECK(written == 0U);
}

static void test_protocol_stream_and_errors(void)
{
	uint8_t token[KC_TOKEN_SIZE];
	uint8_t error_payload[4] = { 3U, 'n', 'o', 'p' };
	uint8_t error_zero[1] = { 0U };
	uint8_t wire[256];
	uint8_t error_wire[64];
	struct kc_frame hello;
	struct kc_frame pressed;
	struct kc_frame error;
	struct kc_stream stream;
	struct kc_frame out;
	size_t hello_len;
	size_t pressed_len;
	size_t error_len;
	size_t total;
	size_t consumed;
	uint8_t code = 0U;
	const uint8_t *message = NULL;
	size_t message_len = 0U;

	for (size_t idx = 0U; idx < sizeof(token); idx++) {
		token[idx] = (uint8_t)(idx + 1U);
	}

	build_frame(&hello, KC_TYPE_HELLO, 0U, 0U, device_a, group_id, token,
		    KC_TOKEN_SIZE);
	build_frame(&pressed, KC_TYPE_PRESSED, 1234U, 5U, device_b, group_id, NULL, 0U);
	build_frame(&error, KC_TYPE_ERROR, 0U, 0U, device_a, group_id, error_payload,
		    (uint32_t)sizeof(error_payload));

	hello_len = encode_ok(&hello, wire, sizeof(wire));
	pressed_len = encode_ok(&pressed, wire + hello_len, sizeof(wire) - hello_len);
	total = hello_len + pressed_len;
	CHECK(total == hello_len + KC_PROTOCOL_HEADER_SIZE);

	kc_stream_init(&stream);
	for (size_t idx = 0U; idx < total; idx++) {
		enum kc_protocol_status status = kc_stream_push(
			&stream, wire + idx, 1U, &out, &consumed);

		CHECK(consumed == 1U);
		if (idx + 1U == hello_len) {
			CHECK(status == KC_PROTO_FRAME);
			CHECK(out.type == KC_TYPE_HELLO);
			CHECK(out.payload_len == KC_TOKEN_SIZE);
			CHECK(memcmp(out.payload, token, KC_TOKEN_SIZE) == 0);
		} else if (idx + 1U == total) {
			CHECK(status == KC_PROTO_FRAME);
			CHECK(out.type == KC_TYPE_PRESSED);
			CHECK(out.session == 1234U);
			CHECK(out.seq == 5U);
		} else {
			CHECK(status == KC_PROTO_NEED_MORE);
		}
	}

	kc_stream_init(&stream);
	CHECK(kc_stream_push(&stream, wire, total, &out, &consumed) == KC_PROTO_FRAME);
	CHECK(consumed == hello_len);
	CHECK(out.type == KC_TYPE_HELLO);
	CHECK(kc_stream_push(&stream, wire + consumed, total - consumed, &out, &consumed) ==
	      KC_PROTO_FRAME);
	CHECK(consumed == pressed_len);
	CHECK(out.type == KC_TYPE_PRESSED);

	kc_stream_init(&stream);
	CHECK(kc_stream_push(&stream, wire, 17U, &out, &consumed) == KC_PROTO_NEED_MORE);
	CHECK(consumed == 17U);
	CHECK(kc_stream_push(&stream, wire + 17U, hello_len - 17U, &out, &consumed) ==
	      KC_PROTO_FRAME);
	CHECK(out.session == 0U && out.type == KC_TYPE_HELLO);

	error_len = encode_ok(&error, error_wire, sizeof(error_wire));
	kc_stream_init(&stream);
	CHECK(kc_stream_push(&stream, error_wire, error_len, &out, &consumed) ==
	      KC_PROTO_FRAME);
	CHECK(out.type == KC_TYPE_ERROR);
	CHECK(kc_frame_error_info(&out, &code, &message, &message_len) == KC_PROTO_OK);
	CHECK(code == 3U);
	CHECK(message_len == 3U);
	CHECK(memcmp(message, "nop", 3U) == 0);

	build_frame(&error, KC_TYPE_ERROR, 0U, 0U, device_a, group_id, error_zero,
		    (uint32_t)sizeof(error_zero));
	CHECK(kc_frame_validate(&error) == KC_PROTO_ERR_INVALID_PAYLOAD);

	memcpy(error_wire, wire, KC_PROTOCOL_HEADER_SIZE);
	error_wire[1] = KC_TYPE_ERROR;
	error_wire[35] = 1U;
	error_wire[36] = 0U;
	kc_stream_init(&stream);
	CHECK(kc_stream_push(&stream, error_wire, KC_PROTOCOL_HEADER_SIZE + 1U, &out,
			     &consumed) == KC_PROTO_ERR_INVALID_PAYLOAD);

	kc_stream_init(&stream);
	memcpy(error_wire, wire, KC_PROTOCOL_HEADER_SIZE);
	error_wire[0] = 2U;
	CHECK(kc_stream_push(&stream, error_wire, KC_PROTOCOL_HEADER_SIZE, &out,
			     &consumed) == KC_PROTO_ERR_BAD_VERSION);
}

static void send_remote_frame(struct kc_remote_tracker *tracker, uint8_t type,
			      uint64_t session, uint32_t seq, const uint8_t *device,
			      uint64_t now)
{
	struct kc_frame frame;

	build_frame(&frame, type, session, seq, device, group_id, NULL, 0U);
	(void)kc_remote_handle_frame(tracker, &frame, now);
}

static void test_remote_tracker(void)
{
	struct kc_remote_tracker tracker;
	uint8_t device;
	uint8_t id[KC_ID_SIZE];

	kc_remote_init(&tracker, KC_REMOTE_TIMEOUT_MS);
	CHECK(!kc_remote_heart_on(&tracker));
	CHECK(!kc_remote_tick(&tracker, 0U));
	CHECK(!kc_remote_heart_on(NULL));

	send_remote_frame(&tracker, KC_TYPE_PRESSED, 1U, 1U, device_a, 1000U);
	CHECK(kc_remote_heart_on(&tracker));
	send_remote_frame(&tracker, KC_TYPE_PRESSED, 1U, 1U, device_a, 2000U);
	CHECK(kc_remote_tick(&tracker, 8499U));
	CHECK(!kc_remote_tick(&tracker, 8500U));

	send_remote_frame(&tracker, KC_TYPE_PRESSED, 1U, 2U, device_a, 5000U);
	CHECK(kc_remote_heart_on(&tracker));
	CHECK(kc_remote_tick(&tracker, 12499U));
	CHECK(!kc_remote_tick(&tracker, 12500U));

	send_remote_frame(&tracker, KC_TYPE_PRESSED, 2U, 1U, device_a, 13000U);
	CHECK(kc_remote_heart_on(&tracker));
	send_remote_frame(&tracker, KC_TYPE_RELEASED, 1U, 99U, device_a, 13100U);
	CHECK(kc_remote_heart_on(&tracker));
	send_remote_frame(&tracker, KC_TYPE_RELEASED, 2U, 2U, device_a, 13200U);
	CHECK(!kc_remote_heart_on(&tracker));

	send_remote_frame(&tracker, KC_TYPE_PRESSED, 3U, 1U, device_a, 20000U);
	send_remote_frame(&tracker, KC_TYPE_PRESSED, 3U, 0U, device_a, 20100U);
	CHECK(kc_remote_tick(&tracker, 27499U));
	CHECK(!kc_remote_tick(&tracker, 27500U));

	kc_remote_init(&tracker, KC_REMOTE_TIMEOUT_MS);
	send_remote_frame(&tracker, KC_TYPE_PRESSED, 10U, 1U, device_a, 0U);
	send_remote_frame(&tracker, KC_TYPE_PRESSED, 20U, 1U, device_b, 0U);
	send_remote_frame(&tracker, KC_TYPE_RELEASED, 10U, 2U, device_a, 100U);
	CHECK(kc_remote_heart_on(&tracker));
	CHECK(kc_remote_tick(&tracker, 7499U));
	CHECK(!kc_remote_tick(&tracker, 7500U));

	kc_remote_init(&tracker, KC_REMOTE_TIMEOUT_MS);
	for (device = 0U; device < KC_REMOTE_MAX_SENDERS; device++) {
		fill_id(id, (uint8_t)(device * 2U + 1U));
		send_remote_frame(&tracker, KC_TYPE_PRESSED, 1U, 1U, id, 0U);
	}
	CHECK(kc_remote_heart_on(&tracker));
	for (device = 0U; device < KC_REMOTE_MAX_SENDERS; device++) {
		fill_id(id, (uint8_t)(device * 2U + 1U));
		send_remote_frame(&tracker, KC_TYPE_RELEASED, 1U, 2U, id, 10U);
	}
	CHECK(!kc_remote_heart_on(&tracker));
	fill_id(id, 100U);
	send_remote_frame(&tracker, KC_TYPE_PRESSED, 1U, 1U, id, 20U);
	CHECK(!kc_remote_heart_on(&tracker));
}

static void test_sender_state(void)
{
	struct kc_sender_state sender;
	struct kc_sender_action action;
	const uint64_t session = (UINT64_C(7) << 32) | UINT64_C(1);

	kc_sender_init(&sender, 7U);
	kc_sender_press(&sender, 0U, &action);
	check_sender_action(&action, KC_SENDER_ACTION_NONE, 0U, 0U);
	CHECK(kc_sender_is_pressed(&sender));
	kc_sender_press(&sender, 1U, &action);
	check_sender_action(&action, KC_SENDER_ACTION_NONE, 0U, 0U);

	kc_sender_set_connected(&sender, true, 100U, &action);
	check_sender_action(&action, KC_SENDER_ACTION_PRESSED, session, 1U);
	CHECK(kc_sender_ack_pending(&sender));
	CHECK(!kc_sender_on_ack(&sender, session, 2U));
	CHECK(kc_sender_on_ack(&sender, session, 1U));

	CHECK(!kc_sender_tick(&sender, 2599U, false, &action));
	check_sender_action(&action, KC_SENDER_ACTION_NONE, 0U, 0U);
	CHECK(!kc_sender_tick(&sender, 2600U, false, &action));
	check_sender_action(&action, KC_SENDER_ACTION_PRESSED, session, 2U);
	CHECK(kc_sender_on_ack(&sender, session, 2U));

	kc_sender_release(&sender, 3000U, &action);
	check_sender_action(&action, KC_SENDER_ACTION_RELEASED, session, 3U);
	CHECK(kc_sender_on_ack(&sender, session, 3U));
	CHECK(!kc_sender_is_pressed(&sender));
	kc_sender_release(&sender, 3001U, &action);
	check_sender_action(&action, KC_SENDER_ACTION_NONE, 0U, 0U);

	CHECK(!kc_sender_tick(&sender, 122999U, false, &action));
	check_sender_action(&action, KC_SENDER_ACTION_NONE, 0U, 0U);
	CHECK(!kc_sender_tick(&sender, 123000U, false, &action));
	check_sender_action(&action, KC_SENDER_ACTION_KEEPALIVE, 0U, 1U);
	CHECK(kc_sender_on_ack(&sender, 0U, 1U));
	CHECK(!kc_sender_tick(&sender, 243000U, false, &action));
	check_sender_action(&action, KC_SENDER_ACTION_KEEPALIVE, 0U, 2U);

	kc_sender_init(&sender, 9U);
	kc_sender_set_connected(&sender, true, 0U, &action);
	check_sender_action(&action, KC_SENDER_ACTION_NONE, 0U, 0U);
	CHECK(!kc_sender_tick(&sender, 120000U, true, &action));
	check_sender_action(&action, KC_SENDER_ACTION_NONE, 0U, 0U);
	CHECK(!kc_sender_tick(&sender, 120000U, false, &action));
	check_sender_action(&action, KC_SENDER_ACTION_KEEPALIVE, 0U, 1U);

	kc_sender_init(&sender, 1U);
	kc_sender_set_connected(&sender, true, 0U, &action);
	kc_sender_press(&sender, 10U, &action);
	check_sender_action(&action, KC_SENDER_ACTION_PRESSED,
			    (UINT64_C(1) << 32) | UINT64_C(1), 1U);
	CHECK(!kc_sender_tick(&sender, 1009U, false, &action));
	CHECK(kc_sender_tick(&sender, 1010U, false, &action));
	CHECK(!kc_sender_ack_pending(&sender));

	kc_sender_init(&sender, 3U);
	kc_sender_press(&sender, 0U, &action);
	kc_sender_set_connected(&sender, true, 5U, &action);
	check_sender_action(&action, KC_SENDER_ACTION_PRESSED,
			    (UINT64_C(3) << 32) | UINT64_C(1), 1U);
	CHECK(kc_sender_on_ack(&sender, (UINT64_C(3) << 32) | UINT64_C(1), 1U));
	kc_sender_set_connected(&sender, false, 10U, &action);
	check_sender_action(&action, KC_SENDER_ACTION_NONE, 0U, 0U);
	kc_sender_set_connected(&sender, true, 20U, &action);
	check_sender_action(&action, KC_SENDER_ACTION_PRESSED,
			    (UINT64_C(3) << 32) | UINT64_C(1), 2U);
}

int main(void)
{
	test_identity();
	puts("ok - identity");
	test_protocol_encoding_and_validation();
	puts("ok - protocol encoding and validation");
	test_protocol_stream_and_errors();
	puts("ok - protocol stream and errors");
	test_remote_tracker();
	puts("ok - remote tracker");
	test_sender_state();
	puts("ok - sender state");
	return EXIT_SUCCESS;
}
