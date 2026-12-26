# SDL3 migration: state after E4

The frontend and everything it links are on native SDL 3; no SDL 2 or
sdl2-compat is linked. Measured in a Linux container (GCC 13.3, CMake 3.30.9,
SDL 3.4.22, llvmpipe, SDL's dummy audio). Nothing here was measured on real
hardware or with the game's ROM.

## Results

| Check | Result |
|---|---|
| CTest without a ROM | 45 tests: 43 from before the migration, 2 new; all pass, `install_layout` checked 10 files |
| CTest without SDL (`CMAKE_DISABLE_FIND_PACKAGE_SDL3=ON`, `CT_SDL3_SYSTEM_LIB=OFF`) | 32 pass |
| Frame and WRAM hashes, synthetic ROM, 600 frames | identical to the SDL 2 build |
| HD-2D `--shot` at 1920x1080, OpenGL 3.3 and ES 3.0 | identical files to the SDL 2 build |
| Window read back (`frontend_present`) | plain, CRT on / off, split, setup screen as expected; fails when the texture is blended |
| 60 s strict audio run, dummy device | pass: 2,854,080 sample frames played, 0 empty-queue events, 0 SDL errors |
| Pinned SDL 3 source build; system library with fetched headers | build and run / build |
| X11 with a window manager (openbox) | fullscreen at start, F11 twice, remembered size and state as with SDL 2 |
| ASan + UBSan | no memory errors or leaks in the SDL and engine tests run, but see below |
| ROM tests (`-L rom`) | blocked: no ROM here |

Notes:

- The dummy device drains slower than real time in the container: the queue
  rose by about 112 sample frames a second and 3 emulated frames of sound were
  dropped at the limit (SDL 2: 167; sdl2-compat: 0). For comparison only; the
  no-drop criterion is for PipeWire on real hardware.
- UBSan reports a null pointer passed to a libc call in `frontend/packs/packs.c`
  and left shifts of negative values in `third_party/snes/dsp.c`. The migration
  doesn't touch either file.
- `frontend_audio` can't pass under ASan: a frame takes 36-50 ms there, so the
  queue does run empty. That is the check working.
- On X11 with no window manager at all, SDL 3 does not go fullscreen; SDL 2 did.
- `--require-no-underrun` used to pass without any sound. It now needs an
  opened device, started playback, samples taken by it and no SDL audio error.

## To check on real hardware

    cmake -S . -B build && cmake --build build -j
    ctest --test-dir build -LE rom --output-on-failure
    CT_ROM=/path/to/rom cmake -S . -B build-rom && cmake --build build-rom -j
    ctest --test-dir build-rom --output-on-failure
    build-rom/ct_sdl --frames 3606 --require-no-underrun --log-audio --log-pacing \
        --no-save 2>audio.log                       # real PipeWire, 60 s
    python3 docs/sdl3/probe/audio_stats.py audio.log

Then a 30-minute run (`--frames 108178`), classical and HD-2D on Wayland and
X11, a non-100% display scale, three controllers with hotplug, rumble and gyro,
the back buttons, suspend / focus loss, and dropping a ROM on the setup screen.

## Not done yet (E6)

CI, AppImage, Flatpak, Android (its Gradle side still fetches SDL 2) and the
user documentation still name SDL 2.
