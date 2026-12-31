#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
#include <assert.h>
#include "inputBackend.h"
#include "wheel.h"
#include "pico_input.h"
#include "../config/config.h"
#include "../log/log.h"

static uint8_t wheel_decode_pov(DWORD pov);
static void wheel_jvs_read_buttons(uint8_t *gamebtn_out);
static void wheel_jvs_read_shifter(uint8_t *gear_out);
static void wheel_jvs_read_analogs(struct input_analog_state *out);
static void wheel_jvs_read_system(uint8_t *sysbtn_out);
static void wheel_ffb_init(void);
static void wheel_ffb_toggle(bool active);
static void wheel_ffb_constant_force(uint8_t direction, uint8_t force);
static void wheel_ffb_rumble(uint8_t force, uint8_t period);
static void wheel_ffb_damper(uint8_t force);

static BOOL CALLBACK wheel_enum_callback(const DIDEVICEINSTANCEA *dev, void *data);
static BOOL CALLBACK wheel_enum_callback_pedals(const DIDEVICEINSTANCEA *dev, void *data);
static BOOL CALLBACK wheel_enum_callback_shifter(const DIDEVICEINSTANCEA *dev, void *data);
HRESULT wheel_dev_start(IDirectInputDevice8A *dev);
static void update_or_create_effect(LPDIRECTINPUTEFFECT* effect_ptr, REFGUID guid, DIEFFECT* fx);

struct wheel_axis {
    char name[4];
    size_t off;
};

union wheel_state {
    DIJOYSTATE2 st;
    uint8_t bytes[sizeof(DIJOYSTATE2)];
};

static const struct wheel_axis wheel_axes[] = {
    { .name = "X",     .off = DIJOFS_X },
    { .name = "Y",     .off = DIJOFS_Y },
    { .name = "Z",     .off = DIJOFS_Z },
    { .name = "RX",    .off = DIJOFS_RX },
    { .name = "RY",    .off = DIJOFS_RY },
    { .name = "RZ",    .off = DIJOFS_RZ },
    { .name = "U",     .off = DIJOFS_SLIDER(0) },
    { .name = "V",     .off = DIJOFS_SLIDER(1) },
};

static const struct input_backend wheel_backend = {
    .jvs_read_buttons       = wheel_jvs_read_buttons,
    .jvs_read_shifter       = wheel_jvs_read_shifter,
    .jvs_read_analogs       = wheel_jvs_read_analogs,
    .jvs_read_system        = wheel_jvs_read_system,
    .ffb_init               = wheel_ffb_init,
    .ffb_req_toggle         = wheel_ffb_toggle,
    .ffb_req_constant_force = wheel_ffb_constant_force,
    .ffb_req_rumble         = wheel_ffb_rumble,
    .ffb_req_damper         = wheel_ffb_damper
};

static HWND wheel_wnd;
static IDirectInput8A *wheel_api;
static IDirectInputDevice8A *wheel_dev;
static IDirectInputDevice8A *wheel_pedals;
static IDirectInputDevice8A *wheel_shifter;
static size_t wheel_off_brake;
static size_t wheel_off_accel;
static int wheel_shift_dn;
static int wheel_shift_up;
static int wheel_view_chg;
static int wheel_start;
static int wheel_up;
static int wheel_down;
static int wheel_left;
static int wheel_right;
static int wheel_coin;
static int wheel_card;
static bool wheel_use_pedals;
static bool wheel_reverse_brake_axis;
static bool wheel_reverse_accel_axis;

/* Individual DI Effects */
static IDirectInputEffect *wheel_fx;
static IDirectInputEffect *wheel_fx_spring;
static IDirectInputEffect *wheel_fx_rumble;
static IDirectInputEffect *wheel_fx_damper;
static volatile LONG wheel_ffb_closed;

void *wheel_ffb_device(void)
{
    return wheel_dev;
}

/* A wheel keeps its last effect after the process dies. */
static void wheel_ffb_release(void)
{
    if (InterlockedExchange(&wheel_ffb_closed, 1))
        return;
    if (wheel_dev != NULL) {
        IDirectInputDevice8_SendForceFeedbackCommand(wheel_dev, DISFFC_RESET);
        IDirectInputDevice8_Unacquire(wheel_dev);
    }
}

static BOOL WINAPI wheel_console_ctrl(DWORD type)
{
    (void)type;
    wheel_ffb_release();
    return FALSE;
}

/* Max FFB Board value is 127 */
static const double wheel_ffb_scale = 127.0;
static const double wheel_damper_spring_ratio = 0.5;

inline bool str_ieq(const char *lhs, const char *rhs)
{
    if (lhs == NULL || rhs == NULL) {
        return lhs == rhs;
    }

    return _stricmp(lhs, rhs) == 0;
}

HRESULT io_wnd_create(char *lpClassName, HINSTANCE inst, HWND *out)
{
    HRESULT hr;
    WNDCLASSEXA wcx;  
    ATOM atom;
    HWND hwnd;

    assert(inst != NULL); 
    assert(out != NULL);

    *out = NULL;

    memset(&wcx, 0, sizeof(wcx));
    wcx.cbSize = sizeof(wcx);
    wcx.lpfnWndProc = DefWindowProcA;
    wcx.hInstance = inst;
    wcx.lpszClassName = lpClassName; 

    atom = RegisterClassExA(&wcx);  

    if (atom == 0) {
        hr = HRESULT_FROM_WIN32(GetLastError());
        log_error(plfBoot, "RegisterClassExA failed: %08x", (int) hr);
        return hr;
    }

    hwnd = CreateWindowExA(  
            0,
            (char *) (intptr_t) atom, 
            lpClassName, 
            0,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            HWND_MESSAGE,
            NULL,
            inst,
            NULL);

    if (hwnd == NULL) {
        hr = HRESULT_FROM_WIN32(GetLastError());
        log_error(plfBoot, "CreateWindowExA failed: %08x", (int) hr);
        return hr;
    }

    *out = hwnd;

    return S_OK;
}

HRESULT wheel_init(const struct input_backend **backend)
{
    HINSTANCE inst = GetModuleHandle(NULL);
    HRESULT hr;

    hr = wheel_config_apply();

    if (FAILED(hr)) {
        return hr;
    }

    assert(backend != NULL);

    *backend = NULL;

    hr = io_wnd_create("IDASIO", inst, &wheel_wnd);

    if (FAILED(hr)) {
        return hr;
    }

    hr = DirectInput8Create(
        inst, 
        DIRECTINPUT_VERSION,
        &IID_IDirectInput8,
        (void **)&wheel_api, 
        NULL); 

    if (FAILED(hr)) {
        log_error(plfBoot, "DirectInput: API create failed: %08x", (int) hr);
        return hr;
    }

    hr = IDirectInput8_EnumDevices(
            wheel_api,
            DI8DEVCLASS_GAMECTRL,
            wheel_enum_callback,
            NULL,
            DIEDFL_ATTACHEDONLY);

    if (FAILED(hr)) {
        log_error(plfBoot, "DirectInput: EnumDevices failed: %08x", (int) hr);
        return hr;
    }

    if (wheel_dev == NULL) {
        log_error(plfBoot, "Wheel: Controller not found");

        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }

    hr = wheel_dev_start(wheel_dev);

    if (FAILED(hr)) {
        return hr;
    }

    if (Config.dinput.pedalsName[0] != '\0') {
        hr = IDirectInput8_EnumDevices(
                wheel_api,
                DI8DEVCLASS_GAMECTRL,
                wheel_enum_callback_pedals,
                NULL,
                DIEDFL_ATTACHEDONLY);

        if (FAILED(hr)) {
            log_error(plfBoot, "DirectInput: EnumDevices failed: %08x", (int) hr);

            return hr;
        }

        if (wheel_pedals == NULL) {
            log_error(plfBoot, "Pedals: Controller not found");

            return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
        }

        hr = wheel_dev_start(wheel_pedals);

        if (FAILED(hr)) {
            return hr;
        }

        wheel_use_pedals = true;
    } else {
        wheel_use_pedals = false;
    }

    if (Config.dinput.shifterName[0] != '\0') {    
        hr = IDirectInput8_EnumDevices(
                wheel_api,
                DI8DEVCLASS_GAMECTRL,
                wheel_enum_callback_shifter,
                NULL,
                DIEDFL_ATTACHEDONLY);

        if (FAILED(hr)) {
            log_error(plfBoot, "DirectInput: EnumDevices failed: %08x", (int) hr);

            return hr;
        }

        if (wheel_shifter == NULL) {
            log_error(plfBoot, "Shifter: Controller not found");

            return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
        }

        hr = wheel_dev_start(wheel_shifter);

        if (FAILED(hr)) {
            return hr;
        }
    }

    log_info(plfBoot, "DirectInput Controller initialized");
    *backend = &wheel_backend;
    atexit(wheel_ffb_release);
    SetConsoleCtrlHandler(wheel_console_ctrl, TRUE);

    return S_OK;
}

static const struct wheel_axis *wheel_get_axis(const char *name)
{
    const struct wheel_axis *axis;
    unsigned int i;
    for (i = 0 ; i < _countof(wheel_axes) ; i++) {
        if (strcmp(name, wheel_axes[i].name) == 0) {
            axis = &wheel_axes[i];
            return axis;
        }
    }

    return NULL;
}

HRESULT wheel_config_apply()
{
    const struct wheel_axis *brake_axis;
    const struct wheel_axis *accel_axis;

    brake_axis = wheel_get_axis(Config.dinput.brakeAxis);
    accel_axis = wheel_get_axis(Config.dinput.accelAxis);

    if (brake_axis == NULL) {
        log_error(plfBoot, "Wheel: Invalid brake axis: %s", Config.dinput.brakeAxis);

        return E_INVALIDARG;
    }

    if (accel_axis == NULL) {
        log_error(plfBoot, "Wheel: Invalid accel axis: %s", Config.dinput.accelAxis);

        return E_INVALIDARG;
    }

    if (Config.dinput.start > 128) {
        log_error(plfBoot, "Wheel: Invalid start button: %i", Config.dinput.start);

        return E_INVALIDARG;
    }

    if (Config.dinput.viewChg > 128) {
        log_error(plfBoot, "Wheel: Invalid view change button: %i", Config.dinput.viewChg);

        return E_INVALIDARG;
    }

    if (Config.dinput.shiftDn > 128) {
        log_error(plfBoot, "Wheel: Invalid shift down button: %i", Config.dinput.shiftDn);

        return E_INVALIDARG;
    }

    if (Config.dinput.shiftUp > 128) {
        log_error(plfBoot, "Wheel: Invalid shift up button: %i", Config.dinput.shiftUp);

        return E_INVALIDARG;
    }

    if (Config.dinput.up > 128) {
        log_error(plfBoot, "Wheel: Invalid up button: %i", Config.dinput.up);

        return E_INVALIDARG;
    }

    if (Config.dinput.down > 128) {
        log_error(plfBoot, "Wheel: Invalid down button: %i", Config.dinput.down);

        return E_INVALIDARG;
    }

    if (Config.dinput.left > 128) {
        log_error(plfBoot, "Wheel: Invalid left button: %i", Config.dinput.left);

        return E_INVALIDARG;
    }

    if (Config.dinput.right > 128) {
        log_error(plfBoot, "Wheel: Invalid right button: %i", Config.dinput.right);

        return E_INVALIDARG;
    }

    if (Config.dinput.coin > 128) {
        log_error(plfBoot, "Wheel: Invalid coin button: %i", Config.dinput.coin);

        return E_INVALIDARG;
    }

    if (Config.dinput.card < 0 || Config.dinput.card > 128) {
        log_error(plfBoot, "Wheel: Invalid card button: %i", Config.dinput.card);

        return E_INVALIDARG;
    }

    /* Print some debug output to make sure config works... */

    log_warn(plfMisc, "Wheel: --- Begin configuration ---");
    log_warn(plfMisc, "Wheel: Device name . . . . : Contains \"%s\"", Config.dinput.deviceName);
    if (Config.dinput.pedalsName[0] == '\0') {
        log_warn(plfMisc, "Wheel: Brake axis  . . . . : %s", brake_axis->name); 
        log_warn(plfMisc, "Wheel: Accel axis  . . . . : %s", accel_axis->name);
    }
    log_warn(plfMisc, "Wheel: Start button  . . . : %i", Config.dinput.start);
    log_warn(plfMisc, "Wheel: View Change button  : %i", Config.dinput.viewChg);
    log_warn(plfMisc, "Wheel: Shift Down button . : %i", Config.dinput.shiftDn);
    log_warn(plfMisc, "Wheel: Shift Up button . . : %i", Config.dinput.shiftUp);
    log_warn(plfMisc, "Wheel: Up button . . . . . : %i (0 = POV only)", Config.dinput.up);
    log_warn(plfMisc, "Wheel: Down button . . . . : %i (0 = POV only)", Config.dinput.down);
    log_warn(plfMisc, "Wheel: Left button . . . . : %i (0 = POV only)", Config.dinput.left);
    log_warn(plfMisc, "Wheel: Right button . . . : %i (0 = POV only)", Config.dinput.right);
    log_warn(plfMisc, "Wheel: Coin button . . . . : %i (0 = disabled)", Config.dinput.coin);
    log_warn(plfMisc, "Wheel: Card button . . . . : %i (0 = disabled)", Config.dinput.card);
    log_warn(plfMisc, "Wheel: Reverse Brake Axis  : %i", Config.dinput.reverseBrakeAxis);
    log_warn(plfMisc, "Wheel: Reverse Accel Axis  : %i", Config.dinput.reverseAccelAxis);
    log_warn(plfMisc, "Wheel: ---  End  configuration ---");
    
    if (Config.dinput.pedalsName[0] != '\0') {
        log_warn(plfMisc, "Pedals: --- Begin configuration ---");
        log_warn(plfMisc, "Pedals: Device name . . . : Contains \"%s\"", Config.dinput.pedalsName);
        log_warn(plfMisc, "Pedals: Brake axis  . . . . : %s", brake_axis->name);
        log_warn(plfMisc, "Pedals: Accel axis  . . . . : %s", accel_axis->name);
        log_warn(plfMisc, "Pedals: ---  End  configuration ---");
    }

    if (Config.dinput.shifterName[0] != '\0') {
        log_warn(plfMisc, "Shifter: --- Begin configuration ---");
        log_warn(plfMisc, "Shifter: Device name . . . : Contains \"%s\"", Config.dinput.shifterName);
        log_warn(plfMisc, "Shifter: ---  End  configuration ---");
    }

    wheel_off_brake = brake_axis->off;
    wheel_off_accel = accel_axis->off;
    wheel_start = Config.dinput.start;
    wheel_view_chg = Config.dinput.viewChg;
    wheel_shift_dn = Config.dinput.shiftDn;
    wheel_shift_up = Config.dinput.shiftUp;
    wheel_up = Config.dinput.up;
    wheel_down = Config.dinput.down;
    wheel_left = Config.dinput.left;
    wheel_right = Config.dinput.right;
    wheel_coin = Config.dinput.coin;
    wheel_card = Config.dinput.card;
    wheel_reverse_brake_axis = Config.dinput.reverseBrakeAxis;
    wheel_reverse_accel_axis = Config.dinput.reverseAccelAxis;

        /* FFB configuration */
    if (Config.ffb.constantForceStrength < 0 || Config.ffb.constantForceStrength > 100) {
        log_error(plfBoot, "Wheel: Invalid constant force strength: %i", Config.ffb.constantForceStrength);

        return E_INVALIDARG;
    }
    
    if (Config.ffb.rumbleStrength < 0 || Config.ffb.rumbleStrength > 100) {
        log_error(plfBoot, "Wheel: Invalid rumble strength: %i", Config.ffb.rumbleStrength);

        return E_INVALIDARG;
    }

    if (Config.ffb.damperStrength < 0 || Config.ffb.damperStrength > 100) {
        log_error(plfBoot, "Wheel: Invalid damper strength: %i", Config.ffb.damperStrength);

        return E_INVALIDARG;
    }

    return S_OK;
}

HRESULT wheel_dev_start(IDirectInputDevice8A *dev) {
    bool exclusive = true;
    HRESULT hr;

    assert(dev != NULL);
    assert(wheel_wnd != NULL);

    hr = IDirectInputDevice8_SetCooperativeLevel(
        dev,
        wheel_wnd,
        DISCL_BACKGROUND | DISCL_EXCLUSIVE);

    if (FAILED(hr)) {
        log_error(plfBoot, "DirectInput: SetCooperativeLevel exclusive failed: %08x", (int)hr);

        hr = IDirectInputDevice8_SetCooperativeLevel(
            dev,
            wheel_wnd,
            DISCL_BACKGROUND | DISCL_NONEXCLUSIVE);

        if (FAILED(hr)) {
            log_error(plfBoot, "DirectInput: SetCooperativeLevel non-exclusive failed: %08x", (int)hr);
            return hr;
        }

        exclusive = false;
        log_info(plfBoot, "DirectInput: Using non-exclusive mode; force feedback may be unavailable");
    }

    hr = IDirectInputDevice8_SetDataFormat(dev, &c_dfDIJoystick2);

    if (FAILED(hr)) {
        log_error(plfBoot, "DirectInput: SetDataFormat failed: %08x", (int)hr);
        return hr;
    }
    hr = IDirectInputDevice8_Acquire(dev);

    if (FAILED(hr) && exclusive) {
        log_warn(plfBoot, "DirectInput: Exclusive Acquire failed: %08x", (int)hr);

        hr = IDirectInputDevice8_SetCooperativeLevel(
            dev,
            wheel_wnd,
            DISCL_BACKGROUND | DISCL_NONEXCLUSIVE);

        if (SUCCEEDED(hr)) {
            hr = IDirectInputDevice8_Acquire(dev);
        }
    }

    if (FAILED(hr)) {
        log_error(plfBoot, "DirectInput: Acquire failed: %08x", (int)hr);
        return hr;
    }

    return hr;
}

static BOOL CALLBACK wheel_enum_callback(const DIDEVICEINSTANCEA *dev, void *data)
{
    HRESULT hr;
    if (strstr(dev->tszProductName, Config.dinput.deviceName) == NULL) {
        return DIENUM_CONTINUE;
    }

    log_info(plfBoot, "Wheel: Using DirectInput device \"%s\"", dev->tszProductName);

    hr = IDirectInput8_CreateDevice(
            wheel_api,
            &dev->guidInstance,
            &wheel_dev,
            NULL);

    if (FAILED(hr)) {
        log_error(plfBoot, "Wheel: CreateDevice failed: %08x", (int)hr);
    }

    return DIENUM_STOP;
}

static BOOL CALLBACK wheel_enum_callback_pedals(const DIDEVICEINSTANCEA *dev, void *data)
{
    HRESULT hr;
    if (strstr(dev->tszProductName, Config.dinput.pedalsName) == NULL) {
        return DIENUM_CONTINUE;
    }

    log_info(plfBoot, "Pedals: Using DirectInput device \"%s\"", dev->tszProductName);

    hr = IDirectInput8_CreateDevice(
            wheel_api,
            &dev->guidInstance,
            &wheel_pedals,
            NULL);

    if (FAILED(hr)) {
        log_error(plfBoot, "Pedals: CreateDevice failed: %08x", (int)hr);
    }

    return DIENUM_STOP;
}

static BOOL CALLBACK wheel_enum_callback_shifter(const DIDEVICEINSTANCEA *dev, void *data)
{
    HRESULT hr;
    if (strstr(dev->tszProductName, Config.dinput.shifterName) == NULL) {
        return DIENUM_CONTINUE;
    }

    log_info(plfBoot, "Shifter: Using DirectInput device \"%s\"", dev->tszProductName);

    hr = IDirectInput8_CreateDevice(
            wheel_api,
            &dev->guidInstance,
            &wheel_shifter,
            NULL);

    if (FAILED(hr)) {
        log_error(plfBoot, "Shifter: CreateDevice failed: %08x", (int)hr);
    }

    return DIENUM_STOP;
}

HRESULT di_dev_poll(
    IDirectInputDevice8A *dev, union wheel_state *out)
{
    HRESULT hr;

    assert(dev != NULL);
    assert(out != NULL);

    memset(out, 0, sizeof(*out));

    /* wheel_wnd's messages are left to processEvents(): taking them here for this window alone makes
     * Windows treat the game's window as not responding and freeze its picture. */

    hr = IDirectInputDevice8_GetDeviceState(
        dev,
        sizeof(out->st),
        &out->st);

    if (FAILED(hr) && (hr == DIERR_INPUTLOST || hr == DIERR_NOTACQUIRED)) {
        if (SUCCEEDED(IDirectInputDevice8_Acquire(dev))) {
            hr = IDirectInputDevice8_GetDeviceState(
                dev,
                sizeof(out->st),
                &out->st);
        }
    }

    if (FAILED(hr)) {
        static HRESULT last_hr;
        static DWORD last_log;
        DWORD now = GetTickCount();
        if (hr != last_hr || (DWORD)(now - last_log) >= 5000) {
            log_error(plfBoot, "DirectInput: GetDeviceState error: %08x", (int)hr);
            last_hr = hr;
            last_log = now;
        }
    }

    return hr;
}

bool wheel_read_buttons(uint8_t buttons[128])
{
    union wheel_state state;

    if (wheel_dev == NULL || FAILED(di_dev_poll(wheel_dev, &state)))
        return false;
    memcpy(buttons, state.st.rgbButtons, 128);
    return true;
}

bool wheel_read_shifter_buttons(uint8_t buttons[128])
{
    union wheel_state state;
    IDirectInputDevice8A *dev_to_use = wheel_shifter != NULL ? wheel_shifter : wheel_dev;

    if (dev_to_use == NULL || FAILED(di_dev_poll(dev_to_use, &state)))
        return false;
    memcpy(buttons, state.st.rgbButtons, 128);
    return true;
}

static uint8_t wheel_decode_pov(DWORD pov)
{
    switch (pov) {
        case 0:     return INPUT_GAMEBTN_UP;
        case 4500:  return INPUT_GAMEBTN_UP | INPUT_GAMEBTN_RIGHT;
        case 9000:  return INPUT_GAMEBTN_RIGHT;
        case 13500: return INPUT_GAMEBTN_RIGHT | INPUT_GAMEBTN_DOWN;
        case 18000: return INPUT_GAMEBTN_DOWN;
        case 22500: return INPUT_GAMEBTN_DOWN | INPUT_GAMEBTN_LEFT;
        case 27000: return INPUT_GAMEBTN_LEFT;
        case 31500: return INPUT_GAMEBTN_LEFT | INPUT_GAMEBTN_UP;
        default:    return 0;
    }
}

static void wheel_jvs_read_buttons(uint8_t *gamebtn_out)
{
    union wheel_state state;
    uint8_t gamebtn;
    HRESULT hr;

    assert(gamebtn_out != NULL);

    hr = di_dev_poll(wheel_dev, &state);

    if (FAILED(hr)) {
        return;
    }

    gamebtn = wheel_decode_pov(state.st.rgdwPOV[0]);

    if (wheel_start && state.st.rgbButtons[wheel_start - 1]) {
        gamebtn |= INPUT_GAMEBTN_START;
    }

    if (wheel_view_chg && state.st.rgbButtons[wheel_view_chg - 1]) {
        gamebtn |= INPUT_GAMEBTN_VIEW_CHANGE;
    }

    /* Button-based D-pad, for wheels without a POV/hat (e.g. MOZA R5 Base).
       OR-ed with the POV decode so either source works. */
    if (wheel_up && state.st.rgbButtons[wheel_up - 1]) {
        gamebtn |= INPUT_GAMEBTN_UP;
    }

    if (wheel_down && state.st.rgbButtons[wheel_down - 1]) {
        gamebtn |= INPUT_GAMEBTN_DOWN;
    }

    if (wheel_left && state.st.rgbButtons[wheel_left - 1]) {
        gamebtn |= INPUT_GAMEBTN_LEFT;
    }

    if (wheel_right && state.st.rgbButtons[wheel_right - 1]) {
        gamebtn |= INPUT_GAMEBTN_RIGHT;
    }

    *gamebtn_out = gamebtn;

    /* Publish the card button for the card reader process (pico_dev). */
    pico_input_publish(
        (wheel_card && state.st.rgbButtons[wheel_card - 1])
            ? PICO_INPUT_CARD : 0);
}

static void wheel_jvs_read_shifter(uint8_t *gear_out)
{
    union wheel_state state;
    uint8_t gamebtn = 0;
    HRESULT hr;

    assert(gear_out != NULL);

    IDirectInputDevice8A *dev_to_use = wheel_dev;
    if (wheel_shifter != NULL) {
        dev_to_use = wheel_shifter;
    }

    hr = di_dev_poll(dev_to_use, &state);

    if (FAILED(hr)) {
        return;
    }

    if (wheel_shift_dn && state.st.rgbButtons[wheel_shift_dn - 1]) {
        gamebtn |= INPUT_GAMEBTN_SHIFTDN;
    }

    if (wheel_shift_up && state.st.rgbButtons[wheel_shift_up - 1]) {
        gamebtn |= INPUT_GAMEBTN_SHIFTUP;
    }

    *gear_out = gamebtn;
}

static void wheel_jvs_read_analogs(struct input_analog_state *out)
{
    union wheel_state state;
    union wheel_state pedals_state;
    const LONG *brake;
    const LONG *accel;
    HRESULT hr;

    assert(out != NULL);

    hr = di_dev_poll(wheel_dev, &state);

    if (FAILED(hr)) {
        return;
    }

    if (wheel_use_pedals) {
        hr = di_dev_poll(wheel_pedals, &pedals_state);

        if (FAILED(hr)) {
            return;
        }

        brake = (LONG *) &pedals_state.bytes[wheel_off_brake];
        accel = (LONG *) &pedals_state.bytes[wheel_off_accel];
    } else {
        brake = (LONG *) &state.bytes[wheel_off_brake];
        accel = (LONG *) &state.bytes[wheel_off_accel];
    }

    out->wheel = state.st.lX - 32768;

    if (wheel_reverse_brake_axis) {
        out->brake = *brake;
    } else {
        out->brake = 65535 - *brake;
    }

    if (wheel_reverse_accel_axis) {
        out->accel = *accel;
    } else {
        out->accel = 65535 - *accel;
    }
}

static void wheel_jvs_read_system(uint8_t *sysbtn_out)
{
    union wheel_state state;
    uint8_t sysbtn;
    HRESULT hr;

    assert(sysbtn_out != NULL);

    sysbtn = 0;

    hr = di_dev_poll(wheel_dev, &state);

    if (FAILED(hr)) {
        *sysbtn_out = sysbtn;

        return;
    }

    if (wheel_coin && state.st.rgbButtons[wheel_coin - 1]) {
        sysbtn |= INPUT_SYSBTN_COIN;
    }

    *sysbtn_out = sysbtn;
}

static void wheel_ffb_init(void) {
}

static void wheel_ffb_toggle(bool active) {
    if (active || wheel_ffb_closed) {
        return;
    }

    /* Stop and release all effects */
    if (wheel_fx != NULL) {
        IDirectInputEffect_Stop(wheel_fx);
        IDirectInputEffect_Release(wheel_fx);
        wheel_fx = NULL;
    }

    if (wheel_fx_rumble != NULL) {
        IDirectInputEffect_Stop(wheel_fx_rumble);
        IDirectInputEffect_Release(wheel_fx_rumble);
        wheel_fx_rumble = NULL;
    }

    if (wheel_fx_spring) {
        IDirectInputEffect_Stop(wheel_fx_spring);
        IDirectInputEffect_Release(wheel_fx_spring);
        wheel_fx_spring = NULL;
    }

    if (wheel_fx_damper != NULL) {
        IDirectInputEffect_Stop(wheel_fx_damper);
        IDirectInputEffect_Release(wheel_fx_damper);
        wheel_fx_damper = NULL;
    }
}

static void wheel_ffb_constant_force(uint8_t direction_ffb, uint8_t force) {
    if (wheel_ffb_closed)
        return;
    /* DI expects a magnitude in the range of -10.000 to 10.000 */
    uint16_t ffb_strength = Config.ffb.constantForceStrength * 100;
    if (ffb_strength == 0) {
        return;
    }

    DWORD axis;
    LONG direction;
    DIEFFECT fx;
    DICONSTANTFORCE cf;
    HRESULT hr;

    /* Direction 0: move to the right, 1: move to the left */
    LONG magnitude = (LONG)(((double)force / wheel_ffb_scale) * ffb_strength);
    cf.lMagnitude = (direction_ffb == 0) ? -magnitude : magnitude;

    axis = DIJOFS_X;
    direction = 0;

    memset(&fx, 0, sizeof(fx));
    fx.dwSize = sizeof(fx);
    fx.dwFlags = DIEFF_CARTESIAN | DIEFF_OBJECTOFFSETS;
    fx.dwDuration = INFINITE;
    fx.dwGain = DI_FFNOMINALMAX;
    fx.dwTriggerButton = DIEB_NOTRIGGER;
    fx.dwTriggerRepeatInterval = INFINITE;
    fx.cAxes = 1;
    fx.rgdwAxes = &axis;
    fx.rglDirection = &direction;
    fx.cbTypeSpecificParams = sizeof(cf);
    fx.lpvTypeSpecificParams = &cf;

    /* Check if the effect already exists */
    if (wheel_fx != NULL) {
        hr = IDirectInputEffect_SetParameters(wheel_fx, &fx, DIEP_TYPESPECIFICPARAMS);
        if (SUCCEEDED(hr)) {
            return; // Successfully updated existing effect
        }
        else {
            log_error(plfBoot, "DirectInput: Failed to update constant force feedback, recreating effect: %08x", (int)hr);
            IDirectInputEffect_Stop(wheel_fx);
            IDirectInputEffect_Release(wheel_fx);
            wheel_fx = NULL; // Reset the pointer
        }
    }

    update_or_create_effect(&wheel_fx, &GUID_ConstantForce, &fx);
}

static void wheel_ffb_rumble(uint8_t force, uint8_t period) {
    if (wheel_ffb_closed)
        return;
    /* DI expects a magnitude in the range of -10.000 to 10.000 */
    uint16_t ffb_strength = Config.ffb.rumbleStrength * 100;
    if (ffb_strength == 0) {
        return;
    }

    uint32_t ffb_duration = Config.ffb.rumbleDuration;

    DWORD axis;
    LONG direction;
    DIEFFECT fx;
    DIPERIODIC pe;

    DWORD duration = (DWORD)((double)force * ffb_duration);

    memset(&pe, 0, sizeof(pe));
    pe.dwMagnitude = (DWORD)(((double)force / wheel_ffb_scale) * ffb_strength);
    pe.lOffset = 0;
    pe.dwPhase = 0;
    pe.dwPeriod = duration;

    axis = DIJOFS_X;
    direction = 0;

    memset(&fx, 0, sizeof(fx));
    fx.dwSize = sizeof(fx);
    fx.dwFlags = DIEFF_CARTESIAN | DIEFF_OBJECTOFFSETS;
    fx.dwDuration = INFINITE;
    fx.dwGain = DI_FFNOMINALMAX;
    fx.dwTriggerButton = DIEB_NOTRIGGER;
    fx.dwTriggerRepeatInterval = INFINITE;
    fx.cAxes = 1;
    fx.rgdwAxes = &axis;
    fx.rglDirection = &direction;
    fx.cbTypeSpecificParams = sizeof(pe);
    fx.lpvTypeSpecificParams = &pe;

    update_or_create_effect(&wheel_fx_rumble, &GUID_Sine, &fx);
}

static void wheel_ffb_damper(uint8_t force) {
    if (wheel_ffb_closed)
        return;
    uint32_t ffb_base_damper = Config.ffb.baseDamperStrength;
    uint32_t ffb_deadband = Config.ffb.deadBand;
    /* DI expects a coefficient in the range of -10.000 to 10.000 */
    uint16_t ffb_strength = Config.ffb.damperStrength * 100;
    if (ffb_strength == 0) {
        if (wheel_fx_spring) {
            IDirectInputEffect_Stop(wheel_fx_spring);
            IDirectInputEffect_Release(wheel_fx_spring);
            wheel_fx_spring = NULL;
        }
        if (wheel_fx_damper) {
            IDirectInputEffect_Stop(wheel_fx_damper);
            IDirectInputEffect_Release(wheel_fx_damper);
            wheel_fx_damper = NULL;
        }
        return;
    }

    DWORD axis = DIJOFS_X;
    LONG direction = 0;
    DIEFFECT fx;
    DICONDITION cond;

    memset(&cond, 0, sizeof(cond));
    cond.lPositiveCoefficient = (LONG)(((uint32_t)force * ffb_strength) / wheel_ffb_scale);
    cond.lNegativeCoefficient = cond.lPositiveCoefficient;
    cond.dwPositiveSaturation = DI_FFNOMINALMAX;
    cond.dwNegativeSaturation = DI_FFNOMINALMAX;
    cond.lDeadBand = (DI_FFNOMINALMAX * (LONG)ffb_deadband) / 1000;

    memset(&fx, 0, sizeof(fx));
    fx.dwSize = sizeof(fx);
    fx.dwFlags = DIEFF_CARTESIAN | DIEFF_OBJECTOFFSETS;
    fx.dwDuration = INFINITE;
    fx.dwGain = DI_FFNOMINALMAX;
    fx.dwTriggerButton = DIEB_NOTRIGGER;
    fx.dwTriggerRepeatInterval = INFINITE;
    fx.cAxes = 1;
    fx.rgdwAxes = &axis;
    fx.rglDirection = &direction;
    fx.cbTypeSpecificParams = sizeof(cond);
    fx.lpvTypeSpecificParams = &cond;

    update_or_create_effect(&wheel_fx_spring, &GUID_Spring, &fx);

    /* DAMPER (resistance with baseline)  */
    memset(&cond, 0, sizeof(cond));

    LONG nominal = (LONG)(( (LONG)force * ffb_strength * wheel_damper_spring_ratio ) / wheel_ffb_scale);
    LONG min_baseline = (LONG)(DI_FFNOMINALMAX * (ffb_base_damper / 100.0));

    if (nominal < min_baseline) {
        nominal = min_baseline;
    }

    cond.lPositiveCoefficient = nominal;
    cond.lNegativeCoefficient = nominal;
    cond.dwPositiveSaturation = DI_FFNOMINALMAX;
    cond.dwNegativeSaturation = DI_FFNOMINALMAX;

    memset(&fx, 0, sizeof(fx));
    fx.dwSize = sizeof(fx);
    fx.dwFlags = DIEFF_CARTESIAN | DIEFF_OBJECTOFFSETS;
    fx.dwDuration = INFINITE;
    fx.dwGain = DI_FFNOMINALMAX;
    fx.dwTriggerButton = DIEB_NOTRIGGER;
    fx.dwTriggerRepeatInterval = INFINITE;
    fx.cAxes = 1;
    fx.rgdwAxes = &axis;
    fx.rglDirection = &direction;
    fx.cbTypeSpecificParams = sizeof(cond);
    fx.lpvTypeSpecificParams = &cond;

    update_or_create_effect(&wheel_fx_damper, &GUID_Damper, &fx);

}

static void update_or_create_effect(LPDIRECTINPUTEFFECT* effect_ptr, REFGUID guid, DIEFFECT* fx) {
    HRESULT hr;

    if (*effect_ptr != NULL) {
        hr = IDirectInputEffect_SetParameters(*effect_ptr, fx, DIEP_TYPESPECIFICPARAMS);
        if (SUCCEEDED(hr)) {
            return;
        } else {
            log_error(plfFFB, "DirectInput: SetParameters failed, recreating effect: %08x", (int)hr);
            IDirectInputEffect_Stop(*effect_ptr);
            IDirectInputEffect_Release(*effect_ptr);
            *effect_ptr = NULL;
        }
    }

    IDirectInputEffect* obj = NULL;
    hr = IDirectInputDevice8_CreateEffect(wheel_dev, guid, fx, &obj, NULL);
    if (FAILED(hr)) {
        static HRESULT last_hr;
        static DWORD last_log;
        DWORD now = GetTickCount();
        if (hr != last_hr || (DWORD)(now - last_log) >= 5000) {
            log_error(plfFFB, "DirectInput: CreateEffect failed: %08x", (int)hr);
            last_hr = hr;
            last_log = now;
        }
        return;
    }

    hr = IDirectInputEffect_Start(obj, fx->dwDuration, 0);
    if (FAILED(hr)) {
        log_error(plfFFB, "DirectInput: Effect start failed: %08x", (int)hr);
        IDirectInputEffect_Release(obj);
        return;
    }

    *effect_ptr = obj;
}
