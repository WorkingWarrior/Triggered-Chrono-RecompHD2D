/* SPDX-FileCopyrightText: 2026 jerbanpls
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Save state files that can't be loaded: what savestate_check says of
 * them, that a refused one changes nothing in the machine, and what the
 * menu's slots (frontend/qol.c) show and allow. On the synthetic ROM. */
#include <sys/stat.h>
#include <unistd.h>

#include "glyphs.h"
#include "harness.h"
#include "module.h"
#include "qol.h"
#include "savestate.h"
#include "sched.h"
#include "settings.h"

static char dir[4096];

static void put(const char *name, const uint8_t *b, size_t n)
{
    char p[4200], t[4210];
    snprintf(p, sizeof p, "%s/%s.state", dir, name);
    snprintf(t, sizeof t, "%s.tmp", p);
    FILE *f = fopen(t, "wb");
    CHECK(f && fwrite(b, 1, n, f) == n, "write %s", t);
    if (f)
        fclose(f);
    CHECK(!rename(t, p), "rename %s", p);
}

static const setting *row(const char *label)
{
    for (int k = 0; k < settings_count(); k++)
        if (!strcmp(settings_at(k)->label, label))
            return settings_at(k);
    CHECK(0, "no row %s", label);
    exit(1);
}

/* The slot's row in the menu: its text, and whether it loads. */
static void slot_is(const char *label, const char *text, int loads)
{
    char buf[64];
    const setting *s = row(label);
    CHECK(!s->enabled(s->user) == !loads, "%s: enabled %d", label, s->enabled(s->user));
    const char *t = s->text(s->user, buf, sizeof buf);
    if (text)
        CHECK(!strcmp(t, text), "%s: \"%s\", not \"%s\"", label, t, text);
    else   /* the date */
        CHECK(strchr(t, ':') != NULL, "%s: \"%s\"", label, t);
}

/* Refused as kind k, and the machine as it was. */
static void refused(const char *what, const uint8_t *b, size_t n, savestate_kind k)
{
    const char *why = NULL;
    savestate_kind got = savestate_check(b, n, &why);
    CHECK(got == k && why, "%s: kind %d, not %d (%s)", what, (int)got, (int)k, why ? why : "-");
    size_t l0, l1;
    uint8_t *s0 = savestate_save(&l0, NULL);
    unsigned loads = savestate_loads();
    CHECK(savestate_load(b, n, &why) == -1, "%s: loaded", what);
    uint8_t *s1 = savestate_save(&l1, NULL);
    CHECK(s0 && s1 && l0 == l1 && !memcmp(s0, s1, l0), "%s: the machine changed", what);
    CHECK(savestate_loads() == loads, "%s: counted as a load", what);
    free(s0);
    free(s1);
}

static size_t section(const uint8_t *b, size_t len, const char *tag)
{
    size_t at = 44;
    while (at + 8 <= len && memcmp(b + at, tag, 4))
        at += 8 + (b[at + 4] | b[at + 5] << 8 | b[at + 6] << 16 | (size_t)b[at + 7] << 24);
    CHECK(at + 8 <= len, "section %s", tag);
    return at;
}

int main(void)
{
    th_bus_init();
    static const uint8_t prog[] = {0xE6, 0x10, 0x80, 0xFC};   /* INC $10 / BRA */
    memcpy(bus_wram() + 0x2000, prog, sizeof prog);
    static CPU c;
    interp_reset(&c);
    c.e = 0;
    c.PB = 0x7E;
    c.PC = 0x2000;
    sched_init(&c);
    for (int f = 0; f < 3; f++)
        sched_run_frame();

    size_t len = 0;
    const char *why = NULL;
    uint8_t *good = savestate_save(&len, &why);
    CHECK(good != NULL, "save: %s", why ? why : "-");
    if (!good)
        return th_report("state_files");
    sched_run_frame();   /* now the machine isn't the state's */
    CHECK(savestate_check(good, len, NULL) == SAVESTATE_OK, "a good state");

    uint8_t *b = malloc(len + 1);
#define AGAIN() (memcpy(b, good, len), b[len] = 0)
    AGAIN();
    refused("empty", b, 0, SAVESTATE_DAMAGED);
    refused("half a header", b, 20, SAVESTATE_DAMAGED);
    refused("the header alone", b, 44, SAVESTATE_DAMAGED);
    for (size_t n = 45; n < len; n += len / 23)
        refused("cut short", b, n, SAVESTATE_DAMAGED);
    refused("without its last byte", b, len - 1, SAVESTATE_DAMAGED);
    refused("with a byte more", b, len + 1, SAVESTATE_DAMAGED);
    b[0] ^= 1;
    refused("another magic", b, len, SAVESTATE_DAMAGED);
    AGAIN();
    memset(b + len / 2, 0, len - len / 2);   /* a write the power cut */
    refused("zeros from the middle", b, len, SAVESTATE_DAMAGED);
    AGAIN();
    b[section(b, len, "SPCI") + 8] = 0xFF;
    refused("the sound CPU's record", b, len, SAVESTATE_DAMAGED);
    AGAIN();
    b[8] = 99;
    refused("another format", b, len, SAVESTATE_OTHER_BUILD);
    AGAIN();
    b[12] = CT_MODULE_ABI + 1;
    refused("a newer engine's", b, len, SAVESTATE_OTHER_BUILD);
    AGAIN();
    b[section(b, len, "CPU ") + 4] ^= 1;
    refused("a section of another size", b, len, SAVESTATE_OTHER_BUILD);
    AGAIN();
    b[16] ^= 1;
    refused("another ROM's", b, len, SAVESTATE_OTHER_ROM);

    /* Files, and the menu's slots. */
    const char *t = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/ct_test_states_XXXXXX", t && *t ? t : "/tmp");
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    put("slot1", good, len);
    put("slot2", good, len / 2);
    put("slot3", b, len);   /* another ROM's */
    put("auto", good, 0);
    char p[4200];
    snprintf(p, sizeof p, "%s/quick.state", dir);
    mkdir(p, 0755);
    CHECK(savestate_check_file(p, &why) == SAVESTATE_UNREADABLE, "a folder: %s", why);
    CHECK(savestate_read_file(p, &why) == -1, "a folder loads");
    snprintf(p, sizeof p, "%s/none.state", dir);
    CHECK(savestate_check_file(p, &why) == SAVESTATE_MISSING, "no file: %s", why);

    char *opt[] = {"t", "--states-dir", dir, NULL};
    int k = 1;
    CHECK(qol_option(3, opt, &k) == 1, "--states-dir");
    qol_setting("resume", "on");
    qol_register_settings();
    qol_host h = {0};
    qol_init(&h, "ct_test_states", 0, 0, 1, 0, 0);
    CHECK(!qol_paused(), "asks to resume from a damaged point");
    slot_is("Quick slot", "Cannot be read", 0);
    slot_is("Slot 1", NULL, 1);
    slot_is("Slot 2", "Damaged", 0);
    slot_is("Slot 3", "For another ROM", 0);
    slot_is("Slot 4", "Empty", 0);
    slot_is("Resume point", "Damaged", 0);
    slot_is("Save to slot 2", "Damaged", 1);   /* saving over it is allowed */
    /* Loading one anyway (its key) changes nothing; a good one loads. */
    long f0 = sched_frame_count();
    qol_load_slot(2);
    qol_after_frame();
    CHECK(sched_frame_count() == f0, "slot 2 loaded");
    qol_load_slot(1);
    qol_after_frame();
    CHECK(sched_frame_count() != f0, "slot 1 not loaded");
    /* The files change: seen at once. */
    put("slot2", good, len);
    slot_is("Slot 2", NULL, 1);
    put("slot1", good, len - 1);
    slot_is("Slot 1", "Damaged", 0);
    put("auto", good, len);
    qol_init(&h, "ct_test_states", 0, 0, 1, 0, 0);
    CHECK(qol_paused(), "doesn't ask to resume from a good point");

    /* "Resume? [a] yes [b] no": the keys and buttons it shows do that. */
    for (int no = 0; no < 2; no++)
        for (int with_pad = 0; with_pad < 2; with_pad++) {
            put("auto", good, len);
            sched_run_frame();   /* past the state's frame */
            f0 = sched_frame_count();
            qol_init(&h, "ct_test_states", 0, 0, 1, 0, 0);
            CHECK(qol_paused(), "asks");
            SDL_Event ev = {0};
            const char *label = "";
            glyphs_lookup_in(GLYPHS_KEYBOARD, no ? "b" : "a", &label);
            if (with_pad) {
                ev.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
                ev.gbutton.button = no ? SDL_GAMEPAD_BUTTON_EAST : SDL_GAMEPAD_BUTTON_SOUTH;
            } else {
                ev.type = SDL_EVENT_KEY_DOWN;
                ev.key.scancode = SDL_GetScancodeFromName(label);
            }
            qol_event(&ev, 0);
            CHECK(!qol_paused(), "%s %d: not answered", label, with_pad);
            qol_after_frame();
            CHECK((sched_frame_count() == f0) == no, "%s %d: resumed %d", label, with_pad, !no);
            snprintf(p, sizeof p, "%s/auto.state", dir);
            CHECK(!access(p, F_OK) == !no, "%s %d: auto.state", label, with_pad);
        }

    char cmd[4200];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd)) {
    }
    free(b);
    free(good);
    return th_report("state_files");
}
