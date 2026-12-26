// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Included by the depth-of-field passes and the present pass.

// coc.frag's circle of confusion (0..1) of a depth at a row (0 top .. 1): a
// sharp band around the focus line, blur growing above and below it, plus
// blur away from the focal depth. focus: y, half band, ramp, focal depth;
// dof: tilt amount, depth amount, foreground depth (the foreground plane's
// blur is its row's, at that depth).
float cocAt(float y, float depth, vec4 focus, vec3 dof)
{
    float tilt = smoothstep(focus.y, focus.y + focus.z, abs(y - focus.x));
    return max(tilt * dof.x, smoothstep(0.08, 0.45, abs(depth - focus.w)) * dof.y);
}
