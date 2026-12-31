#pragma once

#include <stdint.h>

enum {
    GRADUAL_STEERING_OFF = 0,
    GRADUAL_STEERING_SLOW = 1,
    GRADUAL_STEERING_NORMAL = 2,
    GRADUAL_STEERING_FAST = 3,
};

/* Advances the steering by one JVS analog read and returns the wheel value for the JVS analogs. */
int16_t gradual_steering_update(int16_t stick, int speed);

void gradual_steering_reset(void);
