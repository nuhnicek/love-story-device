#include "identity.h"

#include <ctype.h>
#include <string.h>

static int hex_nibble(unsigned char ch)
{
	if (ch >= '0' && ch <= '9') {
		return ch - '0';
	}
	if (ch >= 'a' && ch <= 'f') {
		return ch - 'a' + 10;
	}
	if (ch >= 'A' && ch <= 'F') {
		return ch - 'A' + 10;
	}
	return -1;
}

int kc_parse_hex_fixed(const char *text, uint8_t *out, size_t out_len, bool reject_zero)
{
	const char *start;
	const char *end;
	size_t chars;
	bool nonzero = false;

	if (text == NULL || out == NULL || out_len == 0U) {
		return KC_HEX_ERR_ARGUMENT;
	}

	start = text;
	while (*start != '\0' && isspace((unsigned char)*start) != 0) {
		start++;
	}

	end = start + strlen(start);
	while (end > start && isspace((unsigned char)end[-1]) != 0) {
		end--;
	}

	chars = (size_t)(end - start);
	if (chars != out_len * 2U) {
		return KC_HEX_ERR_LENGTH;
	}

	for (size_t idx = 0; idx < out_len; idx++) {
		int high = hex_nibble((unsigned char)start[idx * 2U]);
		int low = hex_nibble((unsigned char)start[idx * 2U + 1U]);
		uint8_t value;

		if (high < 0 || low < 0) {
			return KC_HEX_ERR_CHARACTER;
		}
		value = (uint8_t)((high << 4) | low);
		out[idx] = value;
		nonzero = nonzero || value != 0U;
	}

	if (reject_zero && !nonzero) {
		return KC_HEX_ERR_ZERO;
	}
	return KC_HEX_OK;
}

int kc_identity_parse(struct kc_identity *identity, const char *device_id_hex,
		      const char *group_id_hex, const char *token_hex)
{
	int err;

	if (identity == NULL || device_id_hex == NULL || group_id_hex == NULL || token_hex == NULL) {
		return KC_HEX_ERR_ARGUMENT;
	}

	memset(identity, 0, sizeof(*identity));
	err = kc_parse_hex_fixed(device_id_hex, identity->device_id, KC_ID_SIZE, true);
	if (err != KC_HEX_OK) {
		return err;
	}
	err = kc_parse_hex_fixed(group_id_hex, identity->group_id, KC_ID_SIZE, true);
	if (err != KC_HEX_OK) {
		return err;
	}
	return kc_parse_hex_fixed(token_hex, identity->token, KC_TOKEN_SIZE, true);
}

const char *kc_hex_status_name(int status)
{
	switch (status) {
	case KC_HEX_OK:
		return "ok";
	case KC_HEX_ERR_ARGUMENT:
		return "invalid argument";
	case KC_HEX_ERR_CHARACTER:
		return "invalid hex character";
	case KC_HEX_ERR_LENGTH:
		return "wrong hex length";
	case KC_HEX_ERR_ZERO:
		return "value must not be zero";
	default:
		return "unknown error";
	}
}

bool kc_bytes_equal(const uint8_t *left, const uint8_t *right, size_t len)
{
	uint8_t diff = 0U;

	if (left == NULL || right == NULL) {
		return false;
	}
	for (size_t idx = 0; idx < len; idx++) {
		diff |= (uint8_t)(left[idx] ^ right[idx]);
	}
	return diff == 0U;
}
