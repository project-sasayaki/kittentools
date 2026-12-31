#pragma once
#include <windows.h>
#include "inputBackend.h"

void gamepad_init(const struct input_backend **backend);

/* For a switch outside the shared set: the mask of a button named as in [xinput]
   (0 when unknown or "none"; key names the setting in the error), and whether it is held. */
uint32_t gamepad_button_mask(const char *spec, const char *key);
bool gamepad_button_held(uint32_t mask);
