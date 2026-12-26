/* SPDX-FileCopyrightText: 2026 jerbanpls
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * port: action bindings (bindings.h). */
#include "bindings.h"

#include <stdio.h>
#include <string.h>

#include "input.h"

static const SDL_GamepadButton bindable[] = {
    SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, SDL_GAMEPAD_BUTTON_LEFT_PADDLE1,   /* paddle1-4 */
    SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2, SDL_GAMEPAD_BUTTON_LEFT_PADDLE2,
    SDL_GAMEPAD_BUTTON_MISC1, SDL_GAMEPAD_BUTTON_TOUCHPAD,
};
#define N_BINDABLE (int)(sizeof bindable / sizeof *bindable)

void bindings_defaults(bindings *b)
{
    memset(b, 0, sizeof *b);
    b->button[SDL_GAMEPAD_BUTTON_LEFT_PADDLE1] = ACTION_QUICKSAVE;   /* L4 */
    b->button[SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1] = ACTION_QUICKLOAD;   /* R4 */
    b->button[SDL_GAMEPAD_BUTTON_LEFT_PADDLE2] = ACTION_FFWD;        /* L5 */
    b->button[SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2] = ACTION_MENU;        /* R5 */
    b->button[SDL_GAMEPAD_BUTTON_MISC1] = ACTION_QUICKMENU;     /* the Deck's "..." button */
    for (int a = 0; a < ACTION_COUNT; a++)
        b->key[a] = SDL_SCANCODE_UNKNOWN;
    b->key[ACTION_QUICKSAVE] = SDL_SCANCODE_F6;
    b->key[ACTION_QUICKLOAD] = SDL_SCANCODE_F9;
    b->key[ACTION_FFWD] = SDL_SCANCODE_TAB;
    b->key[ACTION_MENU] = SDL_SCANCODE_F10;
    b->key[ACTION_SCREENSHOT] = SDL_SCANCODE_F8;
    b->key[ACTION_FRAMESTEP] = SDL_SCANCODE_PERIOD;
    b->key[ACTION_REWIND] = SDL_SCANCODE_BACKSPACE;
    b->key[ACTION_QUICKMENU] = SDL_SCANCODE_F1;
}

int bindings_bindable(SDL_GamepadButton button)
{
    for (int k = 0; k < N_BINDABLE; k++)
        if (bindable[k] == button)
            return 1;
    return 0;
}

/* Keys the frontend already uses, or the game: never bound. F1 is the
   quick menu's own (it used to cycle the look, which is a tile of the quick
   menu now): only that action may have it. */
static int key_taken(SDL_Scancode k, ct_action a)
{
    static const SDL_Scancode taken[] = {
        SDL_SCANCODE_UP, SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT,
        SDL_SCANCODE_Z, SDL_SCANCODE_X, SDL_SCANCODE_A, SDL_SCANCODE_S, SDL_SCANCODE_Q,
        SDL_SCANCODE_W, SDL_SCANCODE_RETURN, SDL_SCANCODE_RSHIFT,
        SDL_SCANCODE_F2, SDL_SCANCODE_F3, SDL_SCANCODE_F4, SDL_SCANCODE_F11,
    };
    if (k == SDL_SCANCODE_F1)
        return a != ACTION_QUICKMENU;
    for (size_t n = 0; n < sizeof taken / sizeof *taken; n++)
        if (taken[n] == k)
            return 1;
    return 0;
}

static void trim(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t'))
        s[--n] = 0;
}

/* SDL 2's key names that SDL 3 changed: read from settings.ini, never
   written. AudioPlay was what SDL 2 on Linux called the play / pause key,
   which SDL 3 reports as MediaPlayPause (not MediaPlay, as SDL's own
   renaming has it). NULL: SDL 3 has no such key. */
static const struct { const char *sdl2, *sdl3; } old_keys[] = {
    {"AudioNext", "MediaTrackNext"}, {"AudioPrev", "MediaTrackPrevious"},
    {"AudioStop", "MediaStop"}, {"AudioPlay", "MediaPlayPause"}, {"AudioMute", "Mute"},
    {"AudioRewind", "MediaRewind"}, {"AudioFastForward", "MediaFastForward"},
    {"WWW", NULL}, {"Mail", NULL}, {"Calculator", NULL}, {"Computer", NULL},
    {"BrightnessDown", NULL}, {"BrightnessUp", NULL}, {"DisplaySwitch", NULL},
    {"KBDIllumToggle", NULL}, {"KBDIllumDown", NULL}, {"KBDIllumUp", NULL},
    {"App1", NULL}, {"App2", NULL},
};

void bindings_set_key(bindings *b, ct_action a, SDL_Scancode key)
{
    for (int o = 1; o < ACTION_COUNT; o++)   /* one action per key */
        if (key != SDL_SCANCODE_UNKNOWN && b->key[o] == key)
            b->key[o] = SDL_SCANCODE_UNKNOWN;
    b->key[a] = key;
    b->lost_key[a] = NULL;
}

int bindings_parse_line(bindings *b, const char *line)
{
    char key[64], val[64];
    const char *eq = strchr(line, '=');
    int is_bind = !strncmp(line, "bind_", 5), is_key = !strncmp(line, "key_", 4);
    if ((!is_bind && !is_key) || !eq || eq - line >= (long)sizeof key)
        return 0;
    memcpy(key, line, (size_t)(eq - line));
    key[eq - line] = 0;
    snprintf(val, sizeof val, "%s", eq + 1);
    trim(val);
    if (is_bind) {
        SDL_GamepadButton btn = SDL_GetGamepadButtonFromString(key + 5);
        int a = action_parse(val);
        if (!bindings_bindable(btn) || a < 0) {
            fprintf(stderr, "ct: settings.ini: %s=%s: %s\n", key, val,
                    !bindings_bindable(btn) ? "not a button that can be bound (paddle1-4, misc1, "
                                              "touchpad)"
                                            : "not an action (none, quicksave, quickload, ffwd, "
                                              "menu, screenshot, quickmenu)");
            return 1;
        }
        b->button[btn] = (unsigned char)a;
        return 1;
    }
    int a = action_parse(key + 4);
    if (a <= ACTION_NONE) {
        fprintf(stderr, "ct: settings.ini: %s: not an action\n", key);
        return 1;
    }
    if (!SDL_strcasecmp(val, "none") || !val[0]) {
        bindings_set_key(b, (ct_action)a, SDL_SCANCODE_UNKNOWN);
        return 1;
    }
    const char *name = val;
    for (size_t k = 0; k < sizeof old_keys / sizeof *old_keys; k++)
        if (!SDL_strcasecmp(val, old_keys[k].sdl2)) {
            name = old_keys[k].sdl3;
            if (!name) {
                fprintf(stderr, "ct: settings.ini: %s=%s: SDL 3 can't read that key: not bound "
                                "(the line is kept)\n", key, val);
                b->key[a] = SDL_SCANCODE_UNKNOWN;
                b->lost_key[a] = old_keys[k].sdl2;
                return 1;
            }
        }
    SDL_Scancode sc = SDL_GetScancodeFromName(name);
    if (sc == SDL_SCANCODE_UNKNOWN || key_taken(sc, (ct_action)a)) {
        fprintf(stderr, "ct: settings.ini: %s=%s: %s\n", key, val,
                sc == SDL_SCANCODE_UNKNOWN ? "not a key name" : "that key is already used");
        return 1;
    }
    bindings_set_key(b, (ct_action)a, sc);
    return 1;
}

void bindings_write(const bindings *b, FILE *f)
{
    for (int k = 0; k < N_BINDABLE; k++)
        fprintf(f, "bind_%s=%s\n", SDL_GetGamepadStringForButton(bindable[k]),
                action_name((ct_action)b->button[bindable[k]]));
    for (int a = 1; a < ACTION_COUNT; a++)
        fprintf(f, "key_%s=%s\n", action_name((ct_action)a),
                b->key[a] != SDL_SCANCODE_UNKNOWN ? SDL_GetScancodeName(b->key[a])
                : b->lost_key[a]                  ? b->lost_key[a]
                                                  : "none");
}

ct_action bindings_for_button(const bindings *b, SDL_GamepadButton button)
{
    if ((int)button < 0 || button >= SDL_GAMEPAD_BUTTON_COUNT)
        return ACTION_NONE;
    return (ct_action)b->button[button];
}

ct_action bindings_for_key(const bindings *b, SDL_Scancode key)
{
    if (key == SDL_SCANCODE_UNKNOWN)
        return ACTION_NONE;
    for (int a = 1; a < ACTION_COUNT; a++)
        if (b->key[a] == key)
            return (ct_action)a;
    return ACTION_NONE;
}

SDL_GamepadButton bindings_button_of(const bindings *b, ct_action a)
{
    for (int k = 0; k < N_BINDABLE; k++)
        if (b->button[bindable[k]] == a && a != ACTION_NONE)
            return bindable[k];
    return SDL_GAMEPAD_BUTTON_INVALID;
}

bindings *bindings_current(void)
{
    static bindings cur;
    static int init;
    if (!init) {
        init = 1;
        bindings_defaults(&cur);
    }
    return &cur;
}

void binder_init(binder *s)
{
    memset(s, 0, sizeof *s);
}

int binder_update(binder *s, const bindings *b,
                  int (*button)(void *ctx, SDL_GamepadButton b), void *ctx)
{
    int n = 0;
    for (int k = 0; k < N_BINDABLE; k++) {
        SDL_GamepadButton btn = bindable[k];
        int d = button(ctx, btn) != 0;
        if (d == s->down[btn])
            continue;
        s->down[btn] = (unsigned char)d;
        ct_action a = bindings_for_button(b, btn);
        if (a != ACTION_NONE) {
            actions_emit(a, d);
            n++;
        }
    }
    return n;
}

void binder_release(binder *s, const bindings *b)
{
    for (int k = 0; k < N_BINDABLE; k++) {
        SDL_GamepadButton btn = bindable[k];
        if (s->down[btn]) {
            s->down[btn] = 0;
            actions_emit(bindings_for_button(b, btn), 0);
        }
    }
}

/* Which action each held key started, so a rebind while held can't
   strand a hold. */
static ct_action key_down[SDL_SCANCODE_COUNT];

int bindings_key_event(const bindings *b, SDL_Scancode key, int down, int repeat)
{
    if ((unsigned)key >= SDL_SCANCODE_COUNT)
        return 0;
    if (!down) {
        ct_action a = key_down[key];
        key_down[key] = ACTION_NONE;
        if (a != ACTION_NONE)
            actions_emit(a, 0);
        return a != ACTION_NONE || bindings_for_key(b, key) != ACTION_NONE;
    }
    ct_action a = bindings_for_key(b, key);
    if (a == ACTION_NONE)
        return 0;
    if (!repeat && key_down[key] == ACTION_NONE) {
        key_down[key] = a;
        actions_emit(a, 1);
    }
    return 1;
}

void bindings_keys_release(void)
{
    for (int k = 0; k < SDL_SCANCODE_COUNT; k++)
        if (key_down[k] != ACTION_NONE) {
            ct_action a = key_down[k];
            key_down[k] = ACTION_NONE;
            actions_emit(a, 0);
        }
}

/* port: the cheat-sheet (bindings.h). */
static void row_set(cheat_row *r, const char *what, const char *pad_token, const char *key)
{
    snprintf(r->what, sizeof r->what, "%s", what);
    snprintf(r->pad, sizeof r->pad, "%s", pad_token);
    snprintf(r->key, sizeof r->key, "%s", key);
}

int bindings_cheatsheet(const bindings *b, cheat_row *out, int max)
{
    int ab, xy;
    input_swap_get(&ab, &xy);
    /* Face buttons by position: SNES B is the south button, A the east,
       Y the west, X the north; the swaps trade them over. */
    const char *south = "[a]", *east = "[b]", *west = "[x]", *north = "[y]";
    const char *snes_a = ab ? south : east, *snes_b = ab ? east : south;
    const char *snes_x = xy ? west : north, *snes_y = xy ? north : west;
    const struct { const char *what, *pad, *key; } snes[] = {
        {"A", snes_a, "X"},        {"B", snes_b, "Z"},       {"X", snes_x, "S"},
        {"Y", snes_y, "A"},        {"L", "[l1]", "Q"},       {"R", "[r1]", "W"},
        {"Start", "[start]", "Return"}, {"Select", "[back]", "Right Shift"},
        {"D-pad", "[dpad]", "Arrow keys"},
    };
    int n = 0;
    for (unsigned k = 0; k < sizeof snes / sizeof *snes && n < max; k++)
        row_set(&out[n++], snes[k].what, snes[k].pad, snes[k].key);
    for (int a = ACTION_NONE + 1; a < ACTION_COUNT && n < max; a++) {
        char tok[24] = "";
        SDL_GamepadButton btn = bindings_button_of(b, (ct_action)a);
        if (btn != SDL_GAMEPAD_BUTTON_INVALID)
            snprintf(tok, sizeof tok, "[%s]", SDL_GetGamepadStringForButton(btn));
        const char *key = b->key[a] != SDL_SCANCODE_UNKNOWN ? SDL_GetScancodeName(b->key[a]) : "";
        row_set(&out[n++], action_title((ct_action)a), tok, key);
    }
    return n;
}
