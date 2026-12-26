#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 jerbanpls
# SPDX-License-Identifier: GPL-3.0-or-later
"""The frontend through SDL itself, on a made-up ROM (make_probe_rom.py).

usage: test_frontend_sdl.py present|audio FRONTEND MODULE

present: what the window shows (--shot-window reads it back just before the
present), against the PPU's own frame (--shot): the ordinary picture, the CRT
look on and off again, the split screen, and a setup screen, where every
output pixel must be its source pixel (no blending, no smoothing).

audio: --require-no-underrun fails unless sound is really played: it passes
on SDL's dummy device in real time, and fails when the device can't be
opened; without the option the game runs on, silent.
"""
import os
import re
import struct
import subprocess
import sys
import tempfile
import time
import zlib

W, H = 256, 224


def load_png(path):
    """(width, height, rows of RGB bytes)"""
    with open(path, "rb") as f:
        data = f.read()
    pos, idat, w, h, ct = 8, b"", 0, 0, 0
    while pos < len(data):
        n, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + n]
        if kind == b"IHDR":
            w, h, depth, ct = struct.unpack(">IIBB", body[:10])
            assert depth == 8 and ct == 2, f"{path}: depth {depth} type {ct}"
        elif kind == b"IDAT":
            idat += body
        pos += 12 + n
    raw, stride, rows, prev = zlib.decompress(idat), w * 3, [], bytes(w * 3)
    for y in range(h):
        kind, line = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        if kind:
            for x in range(stride):
                a = line[x - 3] if x >= 3 else 0
                b, c = prev[x], prev[x - 3] if x >= 3 else 0
                p = a + b - c
                paeth = min((abs(p - a), 0, a), (abs(p - b), 1, b), (abs(p - c), 2, c))[2]
                line[x] = (line[x] + (a, b, (a + b) // 2, paeth)[kind - 1]) & 255
        prev = bytes(line)
        rows.append(prev)
    return w, h, rows


fails = 0


def check(ok, what):
    global fails
    print(("ok    " if ok else "FAIL  ") + what)
    fails += not ok


def scaled(src, k):
    """The rows of a WxH picture k times as big, unfiltered."""
    out = []
    for row in src:
        big = b"".join(row[x * 3:x * 3 + 3] * k for x in range(len(row) // 3))
        out += [big] * k
    return out


class Frontend:
    def __init__(self, exe, module, tmp):
        self.exe, self.module, self.tmp = exe, module, tmp
        self.rom = os.path.join(tmp, "probe.sfc")
        subprocess.run([sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                     "make_probe_rom.py"), self.rom], check=True)

    def env(self, name, **extra):
        env = {k: v for k, v in os.environ.items() if k != "CT_ROM"}
        env.update(XDG_DATA_HOME=os.path.join(self.tmp, name), HOME=os.path.join(self.tmp, "home"),
                   SDL_VIDEO_DRIVER="dummy", SDL_AUDIO_DRIVER="dummy")
        env.update(extra)
        return {k: v for k, v in env.items() if v is not None}

    def run(self, name, args, **extra):
        r = subprocess.run([self.exe, "--rom", self.rom, "--module", self.module, "--no-save",
                            "--no-hd2d"] + args, env=self.env(name, **extra),
                           capture_output=True, text=True, timeout=120)
        return r.returncode, r.stderr

    def path(self, name):
        return os.path.join(self.tmp, name)


def window_and_frame(fe, name, args, frame):
    win, src = fe.path(name + "-win.png"), fe.path(name + "-src.png")
    rc, err = fe.run(name, ["--fast", "--frames", str(frame + 5), "--shot", f"{frame}:{src}",
                            "--shot-window", f"{frame}:{win}"] + args)
    if rc or not os.path.exists(win) or not os.path.exists(src):
        check(False, f"{name}: exit {rc}\n{err}")
        return None, None
    return load_png(win), load_png(src)


def present(fe):
    # The ordinary picture at the default 3x: pixel for pixel.
    win, src = window_and_frame(fe, "plain", [], 50)
    if win:
        check(win[:2] == (W * 3, H * 3), f"window {win[0]}x{win[1]}")
        check(any(src[2][100]), f"the frame has a colour: {tuple(src[2][100][:3])}")
        check(win[2] == scaled(src[2], 3), "plain: the window is the frame")
    # CRT: something else, but not black; off again, the plain picture is back
    # (the glow's blend mode does not stick).
    crt, src = window_and_frame(fe, "crt", ["--qol-action", "5:crt"], 260)
    if crt:
        want = scaled(src[2], 3)
        lit = sum(any(r) for r in crt[2])
        check(crt[2] != want and lit > H * 2, f"crt: drawn ({lit} rows lit)")
        mid = [r[W * 3 // 2 * 3:][:9] for r in crt[2][300:306]]
        check(len({bytes(m) for m in mid}) > 1, "crt: scanlines")
    off, src = window_and_frame(fe, "crt-off", ["--qol-action", "5:crt", "--qol-action", "60:crt"],
                                260)
    if off:
        check(off[2] == scaled(src[2], 3), "crt off again: the window is the frame")
    # Split screen (asked for by the module, from its rumble hook): both pictures, side by side, half size, black around.
    split, src = window_and_frame(fe, "split", ["--coop-split", "--rumble", "light"], 260)
    if split:
        two = load_png(fe.path("split-src.png.view2.png"))
        w, h, rows = split
        c1, c2 = src[2][100][:3], two[2][100][:3]
        ph = w // 2 * H // W
        top = (h - ph) // 2
        check(any(c1) and any(c2), "split: both views have a colour")
        check(rows[h // 2] == c1 * (w // 2) + c2 * (w // 2), "split: both views drawn")
        check(not any(rows[top - 2]) and any(rows[top + 1]) and not any(rows[top + ph + 1]),
              "split: black above and below")
    setup_screen(fe)


def setup_screen(fe):
    """The first setup screen (no ROM found): text, so any smoothing shows."""
    src, win = fe.path("status-%d.png"), fe.path("status-win.png")
    os.makedirs(fe.path("home"), exist_ok=True)
    log = open(fe.path("status.log"), "w+")
    p = subprocess.Popen([fe.exe, "--no-hd2d", "--shot", f"status:{src}", "--shot-window",
                          f"status:{win}"], env=fe.env("status"), stderr=log, stdout=log)
    end = time.monotonic() + 30
    text = ""
    while time.monotonic() < end and p.poll() is None:
        time.sleep(0.05)
        text = open(log.name).read()
        if "window: " in text and "setup screen: " in text:
            break
    p.terminate()   # SDL: a quit event
    try:
        p.wait(20)
    except subprocess.TimeoutExpired:
        p.kill()
    if not os.path.exists(win) or not os.path.exists(src % 0):
        check(False, "setup: no picture\n" + text)
        return
    w, s = load_png(win), load_png(src % 0)
    colours = {bytes(r[x:x + 3]) for r in s[2] for x in range(0, W * 3, 3)}
    check(len(colours) > 2, f"setup: {len(colours)} colours in the screen")
    check(w[2] == scaled(s[2], w[0] // W), "setup: the window is the screen, unsmoothed")


def audio(fe):
    timed = ["--frames", "180", "--require-no-underrun"]
    rc, err = fe.run("audio", timed)
    m = re.search(r"audio check: queued (\d+), cleared (\d+), waiting (\d+), played (\d+) .*: (\w+)", err)
    check(rc == 0 and m is not None and m[5] == "ok", f"dummy device, 3 s: exit {rc}, "
          f"{m[0] if m else err}")
    if m:   # 3 s less the 57 ms the queue holds before it starts
        check(int(m[4]) > 48000 * 2, f"played {m[4]} sample frames")
    # The size asked for is a hint: the log must say what the device took, whatever it is.
    b = re.search(r"(\d+)-frame buffer \(asked (\d+)\)", err)
    check(b is not None and int(b[1]) > 0,
          f"device buffer: {b[1]} frames, asked {b[2]}" if b else "device buffer: not logged")
    broken = dict(SDL_AUDIO_DRIVER="disk", SDL_AUDIO_DISK_OUTPUT_FILE=fe.path("none/x.raw"))
    rc, err = fe.run("no-device", timed, **broken)
    check(rc == 1 and "no audio device" in err, f"no device: the check fails (exit {rc})")
    rc, err = fe.run("silent", ["--fast", "--frames", "60", "--require-render"], **broken)
    check(rc == 0 and "no audio:" in err, f"no device: the game still runs (exit {rc})")
    # One frame: the queue never fills, so playback never starts.
    rc, err = fe.run("short", ["--fast", "--frames", "1", "--require-no-underrun"])
    check(rc == 1 and "playback never started" in err, f"never started: the check fails (exit {rc})")


def main():
    if len(sys.argv) != 4 or sys.argv[1] not in ("present", "audio"):
        print(__doc__, file=sys.stderr)
        return 2
    with tempfile.TemporaryDirectory() as tmp:
        fe = Frontend(sys.argv[2], sys.argv[3], tmp)
        (present if sys.argv[1] == "present" else audio)(fe)
    print("test_frontend_sdl:", "FAILED" if fails else "passed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
