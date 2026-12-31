#pragma once

#include <stdint.h>

uint16_t wmmt3_input_wheel_position(void);

void wmmt3_input_init(void);

struct input_backend;
const struct input_backend *wmmt3_input_backend(void);
