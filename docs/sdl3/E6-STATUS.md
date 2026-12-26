# SDL3 migration: state after E6

CI, AppImage, Flatpak, Android and the documentation are on SDL 3.4.22. Built in a Linux
container with no GPU, sound device, controller or game ROM. "Runs" below means the
synthetic ROM, offscreen, on SDL's dummy audio.

| Target | Result |
|---|---|
| CI steps, replayed in `ubuntu:24.04` with CMake 3.31.6 | gcc and clang: 45 of 45 tests pass; the engine package passes `check_dist` |
| CI on GitHub | not run: the fork has no workflow runs |
| AppImage, `build-container.sh` (`ubuntu:22.04`) | builds, 87,935,480 bytes; `check_dist` 8,096 files, 0 problems; runs on `ubuntu:22.04` in plain and HD-2D |
| AppImage, `SDL3=system`, as the CI job does it | builds; not run |
| Flatpak, runtime 25.08 | builds; loads its own `/app/lib/libSDL3.so.0`; runs in the sandbox; `check_dist` 0 problems. `flatpak install` and Flathub's linter: not run |
| Android, `gradle assembleDebug` (Gradle 8.14, NDK 27.2.12479018) | builds a 5 MB arm64 APK with `libSDL3.so`, `libmain.so` and SDL's Java; never installed or started |
| REUSE lint, `check_agnostic` | pass |
| Building a game module inside a package | not tested with SDL 3: needs the ROM |

Notes:

- The strict audio check fails with underruns in the packages' HD-2D runs here: with no
  GPU, a frame takes about 32 ms, twice real time. SDL 2 does the same (595 underruns in
  600 frames, SDL 3 594). The plain picture runs at full speed with none.
- Android had never been compiled. Besides SDL, it needed `saves.c`, `CT_GAME_ID` and a
  constant renamed (`P_ALL` is a macro in the NDK).
- `libmain.so` and `libSDL3.so` are aligned for 4 KB pages, so not for Android devices with
  16 KB pages.
- SDL 3 saves the resume point before Android blocks the app, by reading its source; not
  seen on a device.
- The SDL 2 results in PACKAGING.md are kept as history and marked.

## Review findings from E4

- `install_layout` is skipped (exit 77), not passed, in a build without the frontend. With
  the frontend, an install without its data dir now fails.
- The audio test logs the device's buffer size and no longer requires 960.
- A failing `SDL_GetAudioDeviceFormat` counts as an audio error: with the call made to
  fail, `--require-no-underrun` exits 1.

## Open

E5, on real hardware: [CACHYOS.md](CACHYOS.md).
