/* SPDX-FileCopyrightText: 2026 jerbanpls
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A game module without a game, for test_frontend_sdl.py: no functions; its
 * per-frame hook asks for a second view (--coop-split) of the same picture. */
#include "sched.h"

int ct_game_rumble(long frame);

int ct_game_rumble(long frame)
{
    (void)frame;
    sched_view *v = sched_view2();
    v->on = 1;
    v->dx = 256;
    v->frame = sched_frame_count();
    return 0;
}
