/* Button gestures in, motor + RGB heart out, USB-plug handling. */
#ifndef KEYCHAIN_IO_H
#define KEYCHAIN_IO_H

#include <zephyr/kernel.h>
#include <stdint.h>
/* protocol.h is a header of static helpers shared with the v1/v2 firmware */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "protocol.h"
#pragma GCC diagnostic pop

struct gesture {
	uint8_t n;
	uint8_t taps[PROTO_MAX_TAPS]; /* press, gap, press ... in 10 ms units */
};

/* finished gestures from the side button, read by the network loop */
extern struct k_msgq gesture_q;

int io_init(void);

/* effects are queued and played by their own thread; they never block the caller */
void fx_boot(void);                          /* 1 blip: alive */
void fx_sent(void);                          /* 2 blips + green flash: server has it */
void fx_error(void);                         /* long buzz + red: sending failed */
void fx_buzz(void);                          /* partner's short press */
void fx_taps(const uint8_t *taps, uint8_t n); /* partner's rhythm */

#endif
