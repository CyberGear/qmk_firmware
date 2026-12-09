#include "key_programs.h"
#include "dynamic_keymap.h"
#include "send_string.h"

#define ACTIONS_PER_TICK 32

typedef enum { ACT_END, ACT_SPLIT, ACT_SKIP, ACT_TAP, ACT_DOWN, ACT_UP, ACT_DELAY, ACT_CHAR } step_action_type_t;

typedef struct {
    step_action_type_t type;
    uint32_t      value;
    uint16_t      next;
} step_action_t;

typedef struct {
    uint16_t start;
    uint16_t end;
    uint16_t pos;
    uint32_t wake;
    uint8_t  tap_key;
    uint8_t  tap_mod;
    bool     after_down;
    bool     loops;
    bool     active;
} track_t;

typedef struct {
    uint8_t keycode;
    uint8_t count;
} held_t;

typedef struct {
    bool     running;
    bool     has_deadline;
    uint32_t deadline;
    track_t  tracks[PROGRAM_MAX_TRACKS];
    held_t   held[PROGRAM_MAX_KEYS];
} program_t;

static program_t programs[PROGRAM_SLOTS];

static uint8_t read_byte(uint16_t offset) {
    uint8_t b = 0;
    if (offset < dynamic_keymap_macro_get_buffer_size()) {
        dynamic_keymap_macro_get_buffer(offset, 1, &b);
    }
    return b;
}

// VIA's macro editor rejects mouse keycodes
static uint8_t program_keycode(uint8_t keycode) {
    switch (keycode) {
        case KC_PAUSE:
            return MS_BTN1;
        case KC_SCROLL_LOCK:
            return MS_BTN2;
        default:
            return keycode;
    }
}

static step_action_t read_action(uint16_t pos) {
    step_action_t a = {.type = ACT_END, .value = 0, .next = pos};
    uint8_t  c = read_byte(pos++);
    if (c == 0) {
        return a;
    }
    a.next = pos;
    if (c == '|') {
        a.type = ACT_SPLIT;
        return a;
    }
    if (c != SS_QMK_PREFIX) {
        a.type  = (c == ' ' || c >= 128) ? ACT_SKIP : ACT_CHAR;
        a.value = c;
        return a;
    }

    uint8_t code = read_byte(pos++);
    if (code == 0) {
        return a;
    }
    if (code == SS_DELAY_CODE) {
        uint8_t d;
        while ((d = read_byte(pos)) >= '0' && d <= '9') {
            a.value = a.value * 10 + (d - '0');
            pos++;
        }
        if (d == '|') {
            pos++;
        }
        a.type = ACT_DELAY;
    } else {
        a.value = program_keycode(read_byte(pos++));
        if (a.value == KC_NO) {
            a.type = ACT_SKIP;
        } else if (code == SS_TAP_CODE) {
            a.type = ACT_TAP;
        } else if (code == SS_DOWN_CODE) {
            a.type = ACT_DOWN;
        } else if (code == SS_UP_CODE) {
            a.type = ACT_UP;
        } else {
            a.type = ACT_SKIP;
        }
    }
    a.next = pos;
    return a;
}

static uint16_t total_held(uint8_t keycode) {
    uint16_t total = 0;
    for (uint8_t p = 0; p < PROGRAM_SLOTS; p++) {
        for (uint8_t k = 0; k < PROGRAM_MAX_KEYS; k++) {
            if (programs[p].held[k].keycode == keycode) {
                total += programs[p].held[k].count;
            }
        }
    }
    return total;
}

static held_t *find_held(program_t *p, uint8_t keycode, bool alloc) {
    held_t *free_slot = NULL;
    for (uint8_t k = 0; k < PROGRAM_MAX_KEYS; k++) {
        held_t *h = &p->held[k];
        if (h->count && h->keycode == keycode) {
            return h;
        }
        if (!h->count && !free_slot) {
            free_slot = h;
        }
    }
    if (alloc && free_slot) {
        free_slot->keycode = keycode;
        return free_slot;
    }
    return NULL;
}

static void key_press(program_t *p, uint8_t keycode) {
    held_t *h = find_held(p, keycode, true);
    if (!h || h->count == UINT8_MAX) {
        return;
    }
    if (total_held(keycode) == 0) {
        register_code(keycode);
    }
    h->count++;
}

static void key_release(program_t *p, uint8_t keycode) {
    held_t *h = find_held(p, keycode, false);
    if (!h) {
        return;
    }
    h->count--;
    if (total_held(keycode) == 0) {
        unregister_code(keycode);
    }
}

static void schedule(track_t *t, uint32_t now, uint32_t ms) {
    uint32_t next = t->wake + ms;
    // after a stall, restart the cadence instead of bursting to catch up
    t->wake = timer_expired32(now, next) ? now + ms : next;
}

static void track_tap(program_t *p, track_t *t, uint32_t now, uint8_t keycode, uint8_t mod) {
    if (mod) {
        key_press(p, mod);
    }
    key_press(p, keycode);
    t->tap_key = keycode;
    t->tap_mod = mod;
    schedule(t, now, PROGRAM_TAP_MS);
}

static void track_step(program_t *p, track_t *t, uint32_t now) {
    for (uint8_t budget = ACTIONS_PER_TICK; t->active && budget && timer_expired32(now, t->wake); budget--) {
        if (t->tap_key) {
            key_release(p, t->tap_key);
            if (t->tap_mod) {
                key_release(p, t->tap_mod);
            }
            t->tap_key = t->tap_mod = 0;
            continue;
        }
        if (t->pos >= t->end) {
            if (!t->loops) {
                t->active = false;
                return;
            }
            t->pos = t->start;
        }

        step_action_t a = read_action(t->pos);
        switch (a.type) {
            case ACT_TAP:
                track_tap(p, t, now, a.value, 0);
                break;
            case ACT_CHAR: {
                uint8_t keycode = pgm_read_byte(&ascii_to_keycode_lut[a.value]);
                bool    shifted = (pgm_read_byte(&ascii_to_shift_lut[a.value / 8]) >> (a.value % 8)) & 1;
                if (keycode) {
                    track_tap(p, t, now, keycode, shifted ? KC_LEFT_SHIFT : 0);
                }
                break;
            }
            case ACT_DOWN:
                key_press(p, a.value);
                break;
            case ACT_UP:
                // {KC_A,KC_B} chords arrive as downs then ups with no delay
                if (t->after_down) {
                    t->after_down = false;
                    schedule(t, now, PROGRAM_TAP_MS);
                    continue;
                }
                key_release(p, a.value);
                break;
            case ACT_DELAY:
                schedule(t, now, a.value);
                break;
            default:
                break;
        }
        if (a.type != ACT_SKIP) {
            t->after_down = a.type == ACT_DOWN;
        }
        t->pos = a.next;
    }
}

static bool find_macro(uint8_t id, uint16_t *offset) {
    uint16_t size = dynamic_keymap_macro_get_buffer_size();
    if (size == 0 || read_byte(size - 1) != 0) {
        return false;
    }
    uint16_t pos = 0;
    for (uint8_t remaining = id; remaining > 0; pos++) {
        if (pos >= size) {
            return false;
        }
        if (read_byte(pos) == 0) {
            remaining--;
        }
    }
    *offset = pos;
    return true;
}

static void add_track(program_t *p, uint8_t *count, uint16_t start, uint16_t end, uint32_t now, uint16_t actions, uint16_t delays, uint32_t delay_sum, step_action_type_t last) {
    if (actions == 0) {
        return;
    }
    if (actions == delays) {
        p->has_deadline = true;
        p->deadline     = now + delay_sum;
        return;
    }
    if (*count >= PROGRAM_MAX_TRACKS) {
        return;
    }
    track_t *t = &p->tracks[(*count)++];
    *t         = (track_t){.start = start, .end = end, .pos = start, .wake = now, .loops = last == ACT_DELAY, .active = true};
}

static uint8_t load_program(program_t *p, uint8_t id, uint32_t now) {
    uint16_t pos;
    if (!find_macro(id, &pos)) {
        return 0;
    }

    uint8_t       count = 0;
    uint16_t      start = pos, actions = 0, delays = 0;
    uint32_t      delay_sum = 0;
    step_action_type_t last      = ACT_END;
    while (true) {
        step_action_t a = read_action(pos);
        if (a.type == ACT_END || a.type == ACT_SPLIT) {
            add_track(p, &count, start, pos, now, actions, delays, delay_sum, last);
            if (a.type == ACT_END) {
                return count;
            }
            start   = a.next;
            actions = delays = 0;
            delay_sum        = 0;
            last             = ACT_END;
        } else if (a.type != ACT_SKIP) {
            actions++;
            if (a.type == ACT_DELAY) {
                delays++;
                delay_sum += a.value;
            }
            last = a.type;
        }
        pos = a.next;
    }
}

bool program_is_running(uint8_t id) {
    return id < PROGRAM_SLOTS && programs[id].running;
}

void program_stop(uint8_t id) {
    if (id >= PROGRAM_SLOTS) {
        return;
    }
    program_t *p = &programs[id];
    for (uint8_t k = 0; k < PROGRAM_MAX_KEYS; k++) {
        held_t *h = &p->held[k];
        if (h->count) {
            h->count = 0;
            if (total_held(h->keycode) == 0) {
                unregister_code(h->keycode);
            }
        }
    }
    memset(p, 0, sizeof(*p));
}

void program_start(uint8_t id) {
    if (id >= PROGRAM_SLOTS || programs[id].running) {
        return;
    }
    program_t *p = &programs[id];
    memset(p, 0, sizeof(*p));
    p->running = load_program(p, id, timer_read32()) > 0;
    if (p->running) {
        programs_task();
    }
}

void program_stop_all(void) {
    for (uint8_t id = 0; id < PROGRAM_SLOTS; id++) {
        program_stop(id);
    }
}

static bool holds_keys(const program_t *p) {
    for (uint8_t k = 0; k < PROGRAM_MAX_KEYS; k++) {
        if (p->held[k].count) {
            return true;
        }
    }
    return false;
}

void programs_task(void) {
    uint32_t now = timer_read32();
    for (uint8_t id = 0; id < PROGRAM_SLOTS; id++) {
        program_t *p = &programs[id];
        if (!p->running) {
            continue;
        }
        if (p->has_deadline && timer_expired32(now, p->deadline)) {
            program_stop(id);
            continue;
        }
        bool active = false;
        for (uint8_t i = 0; i < PROGRAM_MAX_TRACKS; i++) {
            track_step(p, &p->tracks[i], now);
            active |= p->tracks[i].active;
        }
        if (!active && !holds_keys(p)) {
            program_stop(id);
        }
    }
}

bool process_record_programs(uint16_t keycode, keyrecord_t *record) {
    bool pressed = record->event.pressed;
    if (keycode == PSTOP) {
        if (pressed) {
            program_stop_all();
        }
        return false;
    }
    if (keycode >= PT0 && keycode < PT0 + PROGRAM_SLOTS) {
        if (pressed) {
            uint8_t id = keycode - PT0;
            if (program_is_running(id)) {
                program_stop(id);
            } else {
                program_start(id);
            }
        }
        return false;
    }
    if (keycode >= PH0 && keycode < PH0 + PROGRAM_SLOTS) {
        if (pressed) {
            program_start(keycode - PH0);
        } else {
            program_stop(keycode - PH0);
        }
        return false;
    }
    return true;
}
