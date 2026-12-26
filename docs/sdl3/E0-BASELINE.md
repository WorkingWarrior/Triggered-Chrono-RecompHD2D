# SDL3 migration: E0 baseline

2026-12-26. Follows HANDOVER v3, revision 3.2. No project source was changed.
Measured in an x86_64 Ubuntu 24.04 container (4 cores, no GPU, no sound
device, no ROM). **Nothing here was measured on Asgard.**

## Repository

- Branch `sdl3`, started from `38a2939d1ff0008bd4af3f696ae2e6fcd5ff72f4`,
  clean. The fork's `main` is the same commit as the audited upstream SHA.
  Upstream itself was not queried.
- Baseline: a separate detached worktree at that commit.
- No commercial ROM is present; `CT_ROM` was unset throughout.
- `sdl3-evidence.zip` was not available to this session, so none of its
  contents were checked.

## Builds

GCC 13.3.0, CMake 3.30.9, Ninja, RelWithDebInfo, fresh build directories.
The distribution's CMake 3.28.3 fails as the handover says (`Impossible to
link target 'ct_boot_engine'`).

| | Configuration | Library loaded at run time (`/proc/PID/maps`) | Build |
|---|---|---|---|
| B0 | SDL discovery disabled, `CT_SDL2_SYSTEM_LIB=OFF` | none | OK |
| B1 | genuine SDL2, private prefix, `CT_SDL2_SYSTEM_LIB=OFF` | `libSDL2-2.0.so.0.3200.10` | OK |
| B2 | sdl2-compat 2.32.70, private prefix | `libSDL2-2.0.so.0.3200.70` + `libSDL3.so.0.4.22` | OK |

`SDL2_DIR`, RUNPATH and `ldd` agree with the table. Hashes of the archives used:

- SDL2 2.32.10 `5f5993c530f084535c65a6879e9b26ad441169b3e25d789d83287040a9ca5165` (the project's pin)
- SDL3 3.4.22 `60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427` (matches the handover)

## ROM-free tests

| | Discovered | PASS | FAIL | SKIP | NOT RUN | BLOCKED |
|---|---|---|---|---|---|---|
| B0 | 32 | 31 | 0 | 0 | 0 | 1 |
| B1 | 43 | 43 | 0 | 0 | 0 | 0 |
| B2 | 43 | 11 | 0 | 0 | 32 | 0 |

- B0 BLOCKED: `install_layout`. CTest prints a pass, but the test took its
  "no games installed" path. On B1 it checked 10 files, 0 missing.
- B2 NOT RUN: the 32 tests without SDL, on purpose. The 11 SDL tests ran.
- Same counts as the handover. No pre-existing failures.
- ROM-dependent tests: BLOCKED on all three (no ROM).

## Frontend runs without a ROM

`probe/make_probe_rom.py` writes a synthetic ROM with no game data. Loaded with
a module that has no functions, it runs the real frame loop, which the CTest
suite cannot do without a game ROM. It covers neither game code nor real sound:
the audio is silent.

| Check | B1 | B2 |
|---|---|---|
| 600 frames, `--hash-log` | 257 distinct hashes | identical file to B1 |
| HD-2D shot, GL 3.3, llvmpipe | written | identical file to B1 |
| HD-2D shot, `CT_HD2D_GLES=1`, llvmpipe | written | identical file to B1 |

Audio: 3606 frames in real time (60 s), dummy driver, one run each, both at the
same time. Queue figures are sample frames, from frame 121 on.

| | B1 | B2 |
|---|---|---|
| queue-empty events | 0 | 0 |
| submissions dropped at the 10880 limit | 167 | 0 |
| queue min / median / p95 / max | 6801 / 10185 / 10871 / 11176 | 2430 / 6724 / 9047 / 9716 |
| queue trend, frames per second | +3.7 (held by the limit) | +97 |
| rate correction, mean | 0.99500 (at its bound) | 0.99549 |
| frame time, mean | 16.639 ms | 16.639 ms |

Both runs opened audio, started playback and consumed data. The dummy driver
drains slower than the frontend fills in both, so the queue climbs. **On the
dummy driver "never reaches the drop limit" already fails on SDL2.** Apply that
acceptance criterion to PipeWire; on the dummy driver compare with this table.

NOT RUN, deferred to Asgard: PipeWire (quantum, continuity, 30 minutes), Wayland,
X11, RadeonSI, VRR, real controllers and rumble, and anything needing the ROM.

## CRITICAL items, checked against this checkout

| Item | Result |
|---|---|
| 7.3 zero-is-success checks | Confirmed: `SDL_Init`, `SetSwapInterval`, `RenderSetVSync`, `SetRenderTarget`, `RenderReadPixels`, `GetCurrentDisplayMode`, among others |
| 7.4 black picture | Confirmed from source: PPU and first-run write 0 in byte 4; SDL3 defaults alpha formats to BLEND (`SDL_render.c:1545`); `tex`/`tex2` set no mode. Not run |
| 7.4 inverted CRT glow check | Confirmed from source: `qol.c:1286` |
| 7.5 vertex colour | Confirmed: `touch.c` `tri()` stores `SDL_Color`; `touch_gl.c` reads `GL_UNSIGNED_BYTE`; SDL3 has `SDL_FColor` |
| 7.8 index or instance ID | Confirmed in `main.c`, `firstrun.c`, `hid_deck.c`, `test_hid_deck.c`, with the -1 sentinels and the `int` return in `hid_deck.h` |
| 7.9 rumble probe | Confirmed: `hid_deck.c:373-403`; the SDL3 callback returns `bool` |
| 7.11 960-frame buffer | Confirmed from source: only the hint changes SDL3's default for 48 kHz |
| 7.11 queue query can be negative | Confirmed: `queue_audio()` divides an unsigned value in two places |
| P1-01 false pass | **Reproduced on B1**: audio device failed to open, `--require-no-underrun` still exited 0 |

ImGui: the four vendored SDL2 backend files are byte-identical to tag v1.92.9b,
and the SDL3 ones exist there.

## Additions to the handover

1. `firstrun.c` keeps `ev.drop.file` and later frees it, and frees extra drops.
   With SDL3 the string is SDL's: copy the first one, free none of SDL's.
2. `SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS` (`input.c:218`) is gone: SDL3
   buttons are positional already. Remove the call.
3. `MOUSE_FINGER` (`(SDL_FingerID)-12345`) stays valid as an unsigned 64-bit ID.
4. `AudioPlay` needs care, see D2.

## Inventory

SDL is included in 24 project files, always as `<SDL.h>`. Distinct SDL
identifiers per file, comments and strings included, by phase:

- **E1** hid_deck 64, bindings 41, touch 40, glyphs 40, input 36, osd_text 16,
  rumble_out 6, touch_gl 2, device 2, overlays 2, actions 1. Tests: actions 61,
  hid_deck 59, handheld 45, input 20, touch 10, timectl 3.
- **E2** qol 64, saves 4, hd2d 3.
- **E3** quickmenu 45, menu 42, ui_backend 11, ImGui backends. Test: quickmenu 51.
- **E4** main 150, firstrun 25, padtest 24.
- **E6** both workflows, AppImage `build.sh` and `build-container.sh`, the
  Flatpak manifest, `android/app/build.gradle`, `GameActivity.java`,
  THIRD_PARTY.md, README and docs.

## Plan and commits

The link graph supports the handover's phase order: the E1 tests link only
`ct_input` and SDL-free libraries, `qol`/`q3`/`scene3d` add `ct_hd2d`, and
`quickmenu` adds `ct_menu`.

1. E1 `build: find SDL3 instead of SDL2` (includes the pinned source option;
   the Android branch of CMakeLists.txt changes with its Gradle side in E6)
2. E1 `input: SDL3 gamepads, instance IDs, touch vertices` with its tests
3. E1 `hid_deck: SDL3 virtual joystick, drop the rumble probe` with its tests
4. E2 `hd2d, qol, saves: SDL3` with the opaque-readback check
5. E3 `imgui: SDL3 backends from v1.92.9b`
6. E3 `menu: SDL3` with its test
7. E4 `frontend: SDL3` (atomic: main, firstrun, padtest)
8. E4 `test: audio gate and rendered-picture readback`, using the probe ROM
9. E5 fixes only; E6 CI, AppImage, Flatpak, Android, docs as separate commits

Commits 1 to 6 do not build the frontend executables. That is expected on this
branch, and each message will say so.

## Decisions needed

**D1, physical DPI.** Proposed as in the handover: Android touch controls use
display scale x 160, with pixel density applied once. Elsewhere touch controls
use the existing "short side is 68 mm" fallback. Menu text uses the smaller
desktop size except on detected handhelds.

**D2, media keys in saved bindings.** Proposed: read-only aliases for

| Saved name | SDL3 name |
|---|---|
| AudioNext | MediaTrackNext |
| AudioPrev | MediaTrackPrevious |
| AudioStop | MediaStop |
| AudioPlay | MediaPlayPause |
| AudioMute | Mute |
| AudioRewind | MediaRewind |
| AudioFastForward | MediaFastForward |

SDL's guide maps `AudioPlay` to `MediaPlay`. On Linux SDL2 reported the
play/pause key (KEY_PLAYPAUSE) as AudioPlay and SDL3 reports it as
MediaPlayPause, so the guide's mapping would lose the usual key.

No SDL3 key name exists for WWW, Mail, Calculator, Computer, BrightnessDown,
BrightnessUp, DisplaySwitch, KBDIllumToggle, KBDIllumDown, KBDIllumUp, App1 and
App2: report them and leave them unbound. All other names are unchanged.

## Reproducing the frontend runs

    python3 docs/sdl3/probe/make_probe_rom.py probe.sfc
    gcc -shared -fPIC -DCT_TABLES_DEFINE -Iruntime -Ithird_party/snes -Ithird_party \
        -o stub.so runtime/module_entry.c runtime/func_table_empty.c
    export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy
    export XDG_DATA_HOME=$BUILD/test-xdg/data XDG_CONFIG_HOME=$BUILD/test-xdg/config
    $BUILD/ct_sdl_engine --rom probe.sfc --module ./stub.so --no-save \
        --frames 3606 --require-no-underrun --log-audio --log-pacing 2>audio.log
    python3 docs/sdl3/probe/audio_stats.py audio.log

For real audio on Asgard, leave out `SDL_AUDIODRIVER`.
