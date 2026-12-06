# Snake on SDL2 and AAR

Use the arrows or WASD to steer. Eat food to grow and speed up. Press P to
pause or resume, Space to restart after the game ends, and Esc to quit.

## PC with SDL2

Install CMake, a C compiler and the SDL2 development package. From the
repository root:

```sh
cmake -S examples/sdlport -B build/snake-sdl
cmake --build build/snake-sdl
./build/snake-sdl/snake
```

`snake --demo` plays a scripted game without waiting on real time and prints
`snake score=2 length=5 steps=360`.

## AAR on the Amiga

From the repository root, with the SDK toolchains:

```sh
make check-a32-snake      # build/a32/snake.elf
```

Use `check-a64-snake` on an A64 target. Copy the ELF to the Amiga and run:

```text
Stack 32768
C:aar-run snake.elf
```

## AAR on the PC

The [host runner](../../host-runner/README.md) builds the same AAR backend
and tests it. `--demo` prints the same line as the SDL2 build:

```sh
cmake -S host-runner -B build-host
cmake --build build-host --target snake
./build-host/snake --headless --no-gl --audio-null -- --demo
```

- `game.h` and `game.c`: the fixed grid, scoring, turns, collisions, and drawing callbacks.
- `platform.h`: the small interface for input, time, sound, and frames.
- `platform_sdl.c`: software pixels in a streaming texture, SDL scancodes, and queued PCM.
- `platform_aar.c`: a window surface, raw key and window events, and the optional PCM ring.
- `main.c`: the loop, fixed-step pacing, sound cues, and the demo script.
- `CMakeLists.txt`: the SDL2 build.
