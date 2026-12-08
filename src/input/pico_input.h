#pragma once

/*
 * Pico card reader input bridge.
 *
 * The card reader daemon (picoemu / legacy picodaemon) usually runs in its own
 * process, while the controller input lives in the game process. This header
 * lets the game side publish its logical input state to the reader, instead of
 * the reader opening a second (and possibly exclusive-conflicting) device.
 *
 * The channel is a small named shared memory block and is entirely optional:
 * readers fall back to local polling when no live writer is present. It only
 * depends on <windows.h> so that other card-reader emulators can implement
 * the writer side by copying this header.
 *
 * Writer: pico_input_publish(flags) on every input poll.
 * Reader: pico_input_read(&flags), true when the state is fresh.
 *
 * Instance name: PICO_INPUT_SHM_NAME environment variable when set (inherited
 * by both processes from the launcher), otherwise the default name.
 */

#include <windows.h>
#include <stdbool.h>
#include <stdlib.h>

#define PICO_INPUT_MAGIC        0x5049434Fu /* 'PICO' */
#define PICO_INPUT_VERSION      1
#define PICO_INPUT_DEFAULT_NAME "Local\\PicoInput_v1"
#define PICO_INPUT_NAME_ENV     "PICO_INPUT_SHM_NAME"

/* Readers fall back to local polling when the writer stops updating. */
#define PICO_INPUT_STALE_MS     2000

#define PICO_INPUT_CARD         0x00000001 /* card insert button is held */

typedef struct PICO_INPUT_STATE {
    DWORD magic;
    DWORD version;
    DWORD size;
    DWORD writer_pid;
    volatile LONG tick;
    volatile LONG flags;
} PICO_INPUT_STATE;

typedef struct PICO_INPUT_CHANNEL {
    HANDLE mapping;
    PICO_INPUT_STATE* state;
} PICO_INPUT_CHANNEL;

static inline const char* pico_input_name(void)
{
    const char* name = getenv(PICO_INPUT_NAME_ENV);

    if (name != NULL && name[0] != '\0') {
        return name;
    }

    return PICO_INPUT_DEFAULT_NAME;
}

static inline bool pico_input_channel_open(PICO_INPUT_CHANNEL* channel)
{
    BOOL created;

    if (channel->state != NULL) {
        return true;
    }

    SetLastError(0);
    channel->mapping = CreateFileMappingA(
        INVALID_HANDLE_VALUE,
        NULL,
        PAGE_READWRITE,
        0,
        sizeof(PICO_INPUT_STATE),
        pico_input_name());

    if (channel->mapping == NULL) {
        return false;
    }

    created = GetLastError() != ERROR_ALREADY_EXISTS;

    channel->state = MapViewOfFile(
        channel->mapping,
        FILE_MAP_ALL_ACCESS,
        0,
        0,
        sizeof(PICO_INPUT_STATE));

    if (channel->state == NULL) {
        CloseHandle(channel->mapping);
        channel->mapping = NULL;
        return false;
    }

    if (created) {
        channel->state->magic = PICO_INPUT_MAGIC;
        channel->state->version = PICO_INPUT_VERSION;
        channel->state->size = sizeof(PICO_INPUT_STATE);
        channel->state->writer_pid = 0;
        channel->state->tick = 0;
        channel->state->flags = 0;
    }

    return true;
}

static inline bool pico_input_publish(int flags)
{
    static PICO_INPUT_CHANNEL channel;
    PICO_INPUT_STATE* state;

    if (!pico_input_channel_open(&channel)) {
        return false;
    }

    state = channel.state;

    state->magic = PICO_INPUT_MAGIC;
    state->version = PICO_INPUT_VERSION;
    state->size = sizeof(PICO_INPUT_STATE);
    state->writer_pid = GetCurrentProcessId();
    state->flags = flags;
    state->tick = (LONG)GetTickCount();

    return true;
}

static inline bool pico_input_read(int* flags_out)
{
    static PICO_INPUT_CHANNEL channel;
    PICO_INPUT_STATE* state;
    DWORD now;

    if (flags_out == NULL) {
        return false;
    }

    if (!pico_input_channel_open(&channel)) {
        return false;
    }

    state = channel.state;

    if (state->magic != PICO_INPUT_MAGIC ||
        state->version != PICO_INPUT_VERSION ||
        state->size != sizeof(PICO_INPUT_STATE) ||
        state->writer_pid == 0) {
        return false;
    }

    now = GetTickCount();

    if (now - (DWORD)state->tick >= PICO_INPUT_STALE_MS) {
        return false;
    }

    *flags_out = (int)state->flags;

    return true;
}
