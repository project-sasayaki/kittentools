#pragma once

/* The cabinet inputs a wheel (DirectInput) or a gamepad (XInput) is read as, for every game. */

#include <stdint.h>
#include <stdbool.h>

enum {
    INPUT_OPBTN_TEST = 0x01,
    INPUT_OPBTN_SERVICE = 0x02,
};

enum {
    INPUT_GAMEBTN_UP = 0x01,
    INPUT_GAMEBTN_DOWN = 0x02,
    INPUT_GAMEBTN_LEFT = 0x04,
    INPUT_GAMEBTN_RIGHT = 0x08,
    INPUT_GAMEBTN_START = 0x10,
    INPUT_GAMEBTN_VIEW_CHANGE = 0x20,
    INPUT_GAMEBTN_SHIFTDN = 0x40,
    INPUT_GAMEBTN_SHIFTUP = 0x80,
};

enum {
    INPUT_SYSBTN_COIN = 0x01,
};

struct input_analog_state {
    int16_t wheel;
    int16_t accel;
    int16_t brake;
};

struct input_backend {
    void (*jvs_read_buttons)(uint8_t *gamebtn);
    void (*jvs_read_shifter)(uint8_t *gear);
    void (*jvs_read_analogs)(struct input_analog_state *state);
    void (*jvs_read_system)(uint8_t *sysbtn_out);
    void (*ffb_init)(void);
    void (*ffb_req_toggle)(bool active);
    void (*ffb_req_constant_force)(uint8_t direction, uint8_t force);
    void (*ffb_req_rumble)(uint8_t period, uint8_t force);
    void (*ffb_req_damper)(uint8_t force);
};
