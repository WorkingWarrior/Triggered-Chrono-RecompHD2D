// SPDX-FileCopyrightText: 2026 jerbanpls
// SPDX-License-Identifier: GPL-3.0-or-later
//
// upscale.frag's planes(). Include after sharp.glsl and the samplers uLit,
// uLitBack (linear) and uMat (nearest), with what pack.glsl needs.

#include "pack.glsl"

const int C_FORE = 3;

int classOf(vec4 m) { return int(m.b * 8.0 + 0.5); }
int zOf(vec4 m) { return int(m.a * 31.0 + 0.5) & 15; }
bool behindValid(vec4 m) { return int(m.a * 31.0 + 0.5) >= 16; }

bool upscaled(vec3 tilt) { return tilt.z < -1.5; }

// The material at uv.
vec4 matAt(vec2 uv, vec3 tilt)
{
    vec4 m = texture(uMat, uv);
    if (upscaled(tilt))
        m.r = step(0.5, texture(uLit, uv).a);
    return m;
}

// The picture pixel whose center is uv: scene = the composite (rgb, depth),
// back = the background plane (rgb), a = foreground coverage; mat = uMat
// there. scale: output pixels per console pixel.
//
// tilt: focus x, y (0..1, 0 the top), enlargement (0: off; < 0: the picture
// is the 3D one, at its size already and all in one plane; -2: and
// brought there by easu3d.frag: encoded, a = UI, with uLitBack and uMat at
// the size it was rendered at). The foreground is
// drawn slightly enlarged about the focus, so it shifts away from it in
// proportion to its distance. Where it moves off, the background plane
// shows; it never covers UI or what was in front of it.
void planes(vec2 uv, vec2 scale, vec3 tilt, out vec4 scene, out vec4 back, out vec4 mat)
{
    vec2 size = vec2(textureSize(uLit, 0));
    mat = matAt(uv, tilt);
    if (upscaled(tilt)) {   // FSR's FsrSrtmInvF; the depth is the render's
        vec3 c = min(texture(uLit, uv).rgb, vec3(1.0 - 1.0 / 32768.0));
        c /= 1.0 - max(c.r, max(c.g, c.b));
        scene = vec4(c, texture(uLitBack, uv).a);
        back = vec4(c, 0.0);
        return;
    }
    vec2 suv = sharpUV(uv, size, scale);
    vec4 front = texture(uLit, suv);
    vec4 b = texture(uLitBack, suv);
    bool here = tilt.z >= 0.0 && classOf(mat) == C_FORE;
    if (uPack.x != 0) {   // (never with the 3D picture)
        front.rgb = packColor(uv, scale, front.rgb);
        // Outside the foreground the background plane is the pixel itself.
        if (!here)
            b.rgb = front.rgb;
    }
    if (tilt.z <= 0.0) {
        scene = front;
        back = vec4(b.rgb, here ? 1.0 : 0.0);
        return;
    }
    // The enlargement maps the picture into itself, so uvF never leaves
    // it: no edge to fill.
    vec2 uvF = tilt.xy + (uv - tilt.xy) / (1.0 + tilt.z);
    vec4 there = texture(uMat, uvF);
    bool blocked = mat.r > 0.5 || (!here && zOf(mat) > zOf(there));
    if (classOf(there) == C_FORE && !blocked) {
        scene = texture(uLit, sharpUV(uvF, size, scale));
        if (uPack.x != 0)
            scene.rgb = packColor(uvF, scale, scene.rgb);
        back = vec4(b.rgb, 1.0);
    } else {
        // Revealed: what the foreground hid, if anything was drawn there;
        // else the foreground stays (no hole).
        bool stays = here && !behindValid(mat);
        scene = here && !stays ? b : front;
        back = vec4(b.rgb, stays ? 1.0 : 0.0);
    }
}
