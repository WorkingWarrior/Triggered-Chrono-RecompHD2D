# Checking the SDL3 build on CachyOS (E5)

## Build

```
sudo pacman -S --needed base-devel cmake ninja git python sdl3 mesa
git clone -b sdl3 https://github.com/WorkingWarrior/Triggered-Chrono-RecompHD2D tc && cd tc
export CT_ROM=/path/to/rom.sfc          # your own headerless 4 MB US 1.0 ROM
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ldd build/ct_sdl | grep SDL             # libSDL3.so.0, and no libSDL2
ctest --test-dir build --output-on-failure
```

Note the `SDL3:` line of the configure output (the version). If the system's SDL 3 gives
trouble, compare with the pinned 3.4.22: add `-DCT_SDL3_BUILD=ON` in another build folder.

To test the E4 checkpoint itself, build it beside this one:
`git worktree add ../tc-e4 ea817fb`. After it, the desktop program changed only in what
the strict audio check counts and in a renamed constant; the rest is packaging, tests
and documentation.

## Audio, on PipeWire

```
build/ct_sdl --frames 3606 --require-no-underrun --log-audio --log-pacing --no-save 2>audio.log
echo "exit $?"                          # 0
grep -a 'frame buffer\|audio check\|underruns\|pacing run' audio.log
python3 docs/sdl3/probe/audio_stats.py audio.log
```

- Pass: exit 0, driver `pipewire`, 0 underruns, 0 frames dropped, 0 SDL errors.
- Write down the `N-frame buffer` value. 960 is a request; another size is not a failure.
- Then 30 minutes: the same with `--frames 108178`. The queue should not keep growing.

## Picture and window

Run each as `build/ct_sdl` and as `build/ct_sdl --hd2d`, on Wayland, then on X11
(`SDL_VIDEO_DRIVER=x11`):

- [ ] picture and colours right; CRT look on and off; menus and setup screen readable
- [ ] F11 in and out, `--fullscreen`, window size remembered after a restart
- [ ] a display scale other than 100%: menu size, mouse position, sharp picture
- [ ] minimise, focus loss, suspend and resume: picture and sound come back

## Controllers

- [ ] `build/ct_sdl --pad-test`: every control; the last step is rumble
- [ ] unplug and plug in again while playing; two and three pads
- [ ] gyro and back buttons, where the pad has them
- [ ] old key bindings still work; any that can't be read is reported and its line kept

## Packages

```
packaging/appimage/build.sh             # bundles the system's SDL 3: for this machine
packaging/appimage/build-container.sh   # podman or docker; glibc 2.35, pinned SDL 3
packaging/flatpak/build.sh --user --install --force-clean build-flatpak
```

Start each from the desktop once: a window, sound, and a controller.
