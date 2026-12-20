#include "protocol.h"

#include <string.h>

static uint16_t read_be16(const uint8_t *data)
{
	return (uint16_t)(((uint16_t)data[0] << 8) | (uint16_t)data[1]);
}

static uint32_t read_be32(const uint8_t *data)
{
	return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
	       ((uint32_t)data[2] << 8) | (uint32_t)data[3];
}

static uint64_t read_be64(const uint8_t *data)
{
	return ((uint64_t)read_be32(data) << 32) | (uint64_t)read_be32(data + 4);
}

static void write_be32(uint8_t *data, uint32_t value)
{
	data[0] = (uint8_t)(value >> 24);
	data[1] = (uint8_t)(value >> 16);
	data[2] = (uint8_t)(value >> 8);
	data[3] = (uint8_t)value;
}

static void write_be64(uint8_t *data, uint64_t value)
{
	write_be32(data, (uint32_t)(value >> 32));
	write_be32(data + 4, (uint32_t)value);
}

static enum kc_protocol_status validate_common(const struct kc_frame *frame)
{
	if (frame == NULL) {
		return KC_PROTO_ERR_ARGUMENT;
	}
	if (frame->version != KC_PROTOCOL_VERSION) {
		return KC_PROTO_ERR_BAD_VERSION;
	}
	if (frame->type == KC_TYPE_FIND_RESERVED || frame->type == KC_TYPE_FIND_RESULT_RESERVED ||
	    frame->type == KC_TYPE_TELEMETRY_RESERVED) {
		return KC_PROTO_ERR_RESERVED_TYPE;
	}
	if (frame->type < KC_TYPE_HELLO || frame->type > KC_TYPE_ERROR) {
		return KC_PROTO_ERR_UNKNOWN_TYPE;
	}
	if (frame->flags != 0U) {
		return KC_PROTO_ERR_INVALID_FLAGS;
	}
	if (frame->payload_len > KC_PROTOCOL_MAX_PAYLOAD) {
		return KC_PROTO_ERR_PAYLOAD_TOO_LARGE;
	}
	return KC_PROTO_OK;
}

static enum kc_protocol_status validate_shape(const struct kc_frame *frame)
{
	enum kc_protocol_status status = validate_common(frame);

	if (status != KC_PROTO_OK) {
		return status;
	}

	switch (frame->type) {
	case KC_TYPE_HELLO:
		if (frame->session != 0U || frame->seq != 0U ||
		    frame->payload_len != KC_TOKEN_SIZE) {
			return KC_PROTO_ERR_INVALID_PAYLOAD;
		}
		break;
	case KC_TYPE_HELLO_OK:
		if (frame->session != 0U || frame->seq != 0U || frame->payload_len != 0U) {
			return KC_PROTO_ERR_INVALID_PAYLOAD;
		}
		break;
	case KC_TYPE_PRESSED:
	case KC_TYPE_RELEASED:
		if (frame->session == 0U || frame->payload_len != 0U) {
			return KC_PROTO_ERR_INVALID_PAYLOAD;
		}
		break;
	case KC_TYPE_KEEPALIVE:
		if (frame->session != 0U || frame->payload_len != 0U) {
			return KC_PROTO_ERR_INVALID_PAYLOAD;
		}
		break;
	case KC_TYPE_ACK:
		if (frame->payload_len != 0U) {
			return KC_PROTO_ERR_INVALID_PAYLOAD;
		}
		break;
	case KC_TYPE_ERROR:
		if (frame->session != 0U || frame->seq != 0U || frame->payload_len == 0U ||
		    frame->payload_len > 1U + KC_PROTOCOL_MAX_ERROR_MESSAGE) {
			return KC_PROTO_ERR_INVALID_PAYLOAD;
		}
		break;
	default:
		return KC_PROTO_ERR_UNKNOWN_TYPE;
	}

	return KC_PROTO_OK;
}

const char *kc_frame_type_name(uint8_t type)
{
	switch (type) {
	case KC_TYPE_HELLO:
		return "HELLO";
	case KC_TYPE_HELLO_OK:
		return "HELLO_OK";
	case KC_TYPE_PRESSED:
		return "PRESSED";
	case KC_TYPE_RELEASED:
		return "RELEASED";
	case KC_TYPE_KEEPALIVE:
		return "KEEPALIVE";
	case KC_TYPE_ACK:
		return "ACK";
	case KC_TYPE_ERROR:
		return "ERROR";
	case KC_TYPE_FIND_RESERVED:
		return "FIND(reserved)";
	case KC_TYPE_FIND_RESULT_RESERVED:
		return "FIND_RESULT(reserved)";
	case KC_TYPE_TELEMETRY_RESERVED:
		return "TELEMETRY(reserved)";
	default:
		return "UNKNOWN";
	}
}

const char *kc_protocol_status_name(enum kc_protocol_status status)
{
	switch (status) {
	case KC_PROTO_OK:
		return "ok";
	case KC_PROTO_FRAME:
		return "frame";
	case KC_PROTO_NEED_MORE:
		return "need more data";
	case KC_PROTO_ERR_ARGUMENT:
		return "invalid argument";
	case KC_PROTO_ERR_BAD_VERSION:
		return "unsupported version";
	case KC_PROTO_ERR_UNKNOWN_TYPE:
		return "unknown frame type";
	case KC_PROTO_ERR_RESERVED_TYPE:
		return "reserved frame type";
	case KC_PROTO_ERR_INVALID_FLAGS:
		return "unsupported flags";
	case KC_PROTO_ERR_PAYLOAD_TOO_LARGE:
		return "payload too large";
	case KC_PROTO_ERR_INVALID_PAYLOAD:
		return "invalid payload";
	case KC_PROTO_ERR_INVALID_HEADER:
		return "invalid header";
	case KC_PROTO_ERR_BUFFER_TOO_SMALL:
		return "output buffer too small";
	default:
		return "unknown protocol status";
	}
}

enum kc_protocol_status kc_frame_validate(const struct kc_frame *frame)
{
	enum kc_protocol_status status = validate_shape(frame);

	if (status != KC_PROTO_OK) {
		return status;
	}
	if (frame->payload_len > 0U && frame->payload == NULL) {
		return KC_PROTO_ERR_INVALID_PAYLOAD;
	}
	if (frame->type == KC_TYPE_ERROR && frame->payload[0] == 0U) {
		return KC_PROTO_ERR_INVALID_PAYLOAD;
	}
	return KC_PROTO_OK;
}

enum kc_protocol_status kc_frame_encode(const struct kc_frame *frame, uint8_t *out,
					size_t out_size, size_t *written)
{
	enum kc_protocol_status status;
	size_t total;

	if (out == NULL || written == NULL) {
		return KC_PROTO_ERR_ARGUMENT;
	}
	*written = 0U;

	status = kc_frame_validate(frame);
	if (status != KC_PROTO_OK) {
		return status;
	}

	total = KC_PROTOCOL_HEADER_SIZE + (size_t)frame->payload_len;
	if (out_size < total) {
		return KC_PROTO_ERR_BUFFER_TOO_SMALL;
	}

	out[0] = frame->version;
	out[1] = frame->type;
	out[2] = (uint8_t)(frame->flags >> 8);
	out[3] = (uint8_t)frame->flags;
	write_be32(out + 4, frame->seq);
	write_be64(out + 8, frame->session);
	memcpy(out + 16, frame->device_id, KC_ID_SIZE);
	memcpy(out + 24, frame->group_id, KC_ID_SIZE);
	write_be32(out + 32, frame->payload_len);
	if (frame->payload_len > 0U) {
		memcpy(out + KC_PROTOCOL_HEADER_SIZE, frame->payload, frame->payload_len);
	}
	*written = total;
	return KC_PROTO_OK;
}

static enum kc_protocol_status parse_header(const uint8_t *header, struct kc_frame *frame)
{
	enum kc_protocol_status status;

	memset(frame, 0, sizeof(*frame));
	frame->version = header[0];
	frame->type = header[1];
	frame->flags = read_be16(header + 2);
	frame->seq = read_be32(header + 4);
	frame->session = read_be64(header + 8);
	memcpy(frame->device_id, header + 16, KC_ID_SIZE);
	memcpy(frame->group_id, header + 24, KC_ID_SIZE);
	frame->payload_len = read_be32(header + 32);

	status = validate_shape(frame);
	if (status != KC_PROTO_OK) {
		return status;
	}
	return KC_PROTO_OK;
}

void kc_stream_init(struct kc_stream *stream)
{
	if (stream != NULL) {
		memset(stream, 0, sizeof(*stream));
	}
}

void kc_stream_reset(struct kc_stream *stream)
{
	kc_stream_init(stream);
}

static size_t min_size(size_t left, size_t right)
{
	return left < right ? left : right;
}

enum kc_protocol_status kc_stream_push(struct kc_stream *stream, const uint8_t *data,
				       size_t data_len, struct kc_frame *out, size_t *consumed)
{
	size_t pos = 0U;
	enum kc_protocol_status status;

	if (stream == NULL || out == NULL || consumed == NULL ||
	    (data_len > 0U && data == NULL)) {
		return KC_PROTO_ERR_ARGUMENT;
	}
	*consumed = 0U;

	if (!stream->have_header) {
		size_t need = KC_PROTOCOL_HEADER_SIZE - stream->header_len;
		size_t take = min_size(need, data_len - pos);

		if (take > 0U) {
			memcpy(stream->header + stream->header_len, data + pos, take);
			stream->header_len += take;
			pos += take;
		}
		if (stream->header_len < KC_PROTOCOL_HEADER_SIZE) {
			*consumed = pos;
			return KC_PROTO_NEED_MORE;
		}

		status = parse_header(stream->header, &stream->pending);
		if (status != KC_PROTO_OK) {
			kc_stream_reset(stream);
			*consumed = pos;
			return status;
		}
		stream->payload_target = stream->pending.payload_len;
		stream->payload_len = 0U;
		stream->have_header = true;

		if (stream->payload_target == 0U) {
			stream->pending.payload = NULL;
			*out = stream->pending;
			stream->have_header = false;
			stream->header_len = 0U;
			*consumed = pos;
			return KC_PROTO_FRAME;
		}
	}

	if (stream->have_header) {
		size_t need = (size_t)(stream->payload_target - stream->payload_len);
		size_t take = min_size(need, data_len - pos);

		if (take > 0U) {
			memcpy(stream->payload + stream->payload_len, data + pos, take);
			stream->payload_len += (uint32_t)take;
			pos += take;
		}
		*consumed = pos;
		if (stream->payload_len < stream->payload_target) {
			return KC_PROTO_NEED_MORE;
		}
		if (stream->pending.type == KC_TYPE_ERROR && stream->payload[0] == 0U) {
			kc_stream_reset(stream);
			return KC_PROTO_ERR_INVALID_PAYLOAD;
		}

		stream->pending.payload = stream->payload;
		*out = stream->pending;
		stream->have_header = false;
		stream->header_len = 0U;
		stream->payload_len = 0U;
		stream->payload_target = 0U;
		return KC_PROTO_FRAME;
	}

	return KC_PROTO_NEED_MORE;
}

enum kc_protocol_status kc_frame_error_info(const struct kc_frame *frame, uint8_t *code,
					     const uint8_t **message, size_t *message_len)
{
	if (frame == NULL || code == NULL || message == NULL || message_len == NULL) {
		return KC_PROTO_ERR_ARGUMENT;
	}
	if (frame->type != KC_TYPE_ERROR || frame->payload == NULL || frame->payload_len == 0U) {
		return KC_PROTO_ERR_INVALID_PAYLOAD;
	}
	if (frame->payload[0] == 0U) {
		return KC_PROTO_ERR_INVALID_PAYLOAD;
	}
	*code = frame->payload[0];
	*message = frame->payload + 1;
	*message_len = (size_t)frame->payload_len - 1U;
	return KC_PROTO_OK;
}
