#include "inputBackend.h"
#include <windows.h>
HRESULT wheel_init(const struct input_backend **backend);
HRESULT wheel_config_apply();
bool wheel_read_buttons(uint8_t buttons[128]);
bool wheel_read_shifter_buttons(uint8_t buttons[128]);
/* Borrowed device for game-specific effect adapters. */
void *wheel_ffb_device(void);
