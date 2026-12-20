#ifndef KEYCHAIN_IDENTITY_H
#define KEYCHAIN_IDENTITY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define KC_ID_SIZE 8U
#define KC_TOKEN_SIZE 32U

struct kc_identity {
	uint8_t device_id[KC_ID_SIZE];
	uint8_t group_id[KC_ID_SIZE];
	uint8_t token[KC_TOKEN_SIZE];
};

enum kc_hex_status {
	KC_HEX_OK = 0,
	KC_HEX_ERR_ARGUMENT = -1,
	KC_HEX_ERR_CHARACTER = -2,
	KC_HEX_ERR_LENGTH = -3,
	KC_HEX_ERR_ZERO = -4,
};

int kc_parse_hex_fixed(const char *text, uint8_t *out, size_t out_len, bool reject_zero);
int kc_identity_parse(struct kc_identity *identity, const char *device_id_hex,
		      const char *group_id_hex, const char *token_hex);
const char *kc_hex_status_name(int status);
bool kc_bytes_equal(const uint8_t *left, const uint8_t *right, size_t len);

#endif
