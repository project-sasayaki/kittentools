#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include "gradualSteering.h"

/* PS3 BLJM-60055, 0xd55dc: deadzone, curve, threshold and the values of each speed. */
#define FULL_LOCK_ANGLE 127
#define FULL_LOCK_THRESHOLD 117.0f
#define STICK_DEADZONE 15
#define STEERING_CURVE_EXPONENT 4.1f

struct steering_speed {
    int divisor;
    int fast_step;
    int fast_multiplier;
};

static const struct steering_speed steering_speeds[] = {
    [GRADUAL_STEERING_SLOW]   = { 25, 9, 2 },
    [GRADUAL_STEERING_NORMAL] = { 20, 10, 3 },
    [GRADUAL_STEERING_FAST]   = { 15, 13, 4 },
};

static int current_angle;

static int with_sign_of(int magnitude, int sign)
{
    return sign < 0 ? -magnitude : magnitude;
}

/* PS3 BLJM-60055, 0xd520c */
static int stick_to_position(int16_t stick)
{
    int raw = stick + 0x7FFF;

    return (raw < 0 ? 0 : raw >> 8) - 128;
}

static int stick_to_target_angle(int16_t stick)
{
    int position = stick_to_position(stick);
    int travel = abs(position) - STICK_DEADZONE;

    if (travel <= 0) {
        return 0;
    }

    int scaled = travel * FULL_LOCK_ANGLE / (FULL_LOCK_ANGLE - STICK_DEADZONE);
    float angle = powf((float) scaled / FULL_LOCK_ANGLE, STEERING_CURVE_EXPONENT) * FULL_LOCK_ANGLE;

    if (angle > FULL_LOCK_THRESHOLD) {
        angle = FULL_LOCK_ANGLE;
    }

    return with_sign_of((int) angle, position);
}

static int move_toward_target_angle(int angle, int target_angle, const struct steering_speed *speed)
{
    int difference = target_angle - angle;
    int step = difference / speed->divisor;

    if (abs(step) >= speed->fast_step) {
        step *= speed->fast_multiplier;
    }

    if (step == 0 && difference != 0) {
        step = with_sign_of(1, difference);
    }

    angle += step;

    if (angle > FULL_LOCK_ANGLE) {
        return FULL_LOCK_ANGLE;
    }

    if (angle < -FULL_LOCK_ANGLE) {
        return -FULL_LOCK_ANGLE;
    }

    return angle;
}

/* cUiJVS::getJVS reads the high byte only and spreads its middle 75% over the whole angle range. */
static int16_t steering_angle_to_jvs(int angle)
{
    int high_byte = (abs(angle) * 3 + 3) / 4;

    return (int16_t) (with_sign_of(high_byte, angle) * 256);
}

int16_t gradual_steering_update(int16_t stick, int speed)
{
    assert(speed >= GRADUAL_STEERING_SLOW && speed <= GRADUAL_STEERING_FAST);

    current_angle = move_toward_target_angle(current_angle, stick_to_target_angle(stick),
            &steering_speeds[speed]);

    return steering_angle_to_jvs(current_angle);
}

void gradual_steering_reset(void)
{
    current_angle = 0;
}
