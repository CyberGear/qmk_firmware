#pragma once

#include "quantum.h"

#ifndef PROGRAM_SLOTS
#    define PROGRAM_SLOTS 8
#endif

#ifndef PROGRAM_MAX_TRACKS
#    define PROGRAM_MAX_TRACKS 4
#endif

#ifndef PROGRAM_MAX_KEYS
#    define PROGRAM_MAX_KEYS 16
#endif

#ifndef PROGRAM_TAP_MS
#    if TAP_CODE_DELAY > 0
#        define PROGRAM_TAP_MS TAP_CODE_DELAY
#    else
#        define PROGRAM_TAP_MS 10
#    endif
#endif

_Static_assert(1 + 2 * PROGRAM_SLOTS <= 32, "VIA custom keycodes stop at QK_KB_31");

// Order must match customKeycodes in via.json
enum program_keycodes {
    PSTOP = QK_KB_0,
    PT0,
    PH0 = PT0 + PROGRAM_SLOTS,
};

#define PT(n) (PT0 + (n))
#define PH(n) (PH0 + (n))

void program_start(uint8_t id);
void program_stop(uint8_t id);
void program_stop_all(void);
bool program_is_running(uint8_t id);

bool process_record_programs(uint16_t keycode, keyrecord_t *record);
void programs_task(void);
void programs_caps_lock(bool on);
