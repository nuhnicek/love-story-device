#ifndef KEYCHAIN_IO_H
#define KEYCHAIN_IO_H

#include <stdbool.h>
#include <stdint.h>

int io_init(void);
bool io_tick(uint64_t now_ms);
bool io_button_pressed(void);
bool io_usb_present(void);
void io_heart_set(bool on);

#endif
