# Silkworm (Amiga) — SDL port (source)

A playable SDL port of the 1989 Amiga game **Silkworm** (Virgin / Tecmo).
It runs the **original 68000 game code** on the
[Musashi](https://github.com/kstenerud/Musashi) 68000 core, wrapped in a custom
Amiga hardware layer (copper, blitter, bitplane DMA, CIA, Paula audio, PAL 50 Hz
timing) written for this port. Graphics are rendered pixel-for-pixel from the
bitplanes.

## Features

- Pixel-perfect bitplane rendering, smooth fine-scrolling, correct sprites/blitter.
- Digital-joystick input via the Amiga's cross-wired quadrature counters.
- Paula 4-channel sound.
- **Save states** (frame-exact): `F9` save, `F10` load.
- **Scaling / resolutions**: `--scale N` (1–8), resizable window, fixed 320×200 aspect.
- **Fullscreen**: `--fullscreen` or `F11`.
- **Video filters**: `--filter nearest|linear`, software **scanlines** (`--scanlines` / `F12`).

## Requirements / Build

- gcc, make, and **SDL2** development files (`sudo apt install libsdl2-dev`).

```sh
make            # produces ./silkworm
```

## Controls

Arrows = move · Space/Ctrl/Alt = fire · Esc = quit · **F9** save state ·
**F10** load state · **F11** fullscreen · **F12** scanlines.

---

## Required data files — NOT included (read this first)

**This is not a "load-your-own-ROM" emulator, and it will not run out of the box.**
It resumes the original game from **memory snapshots captured while the game was
running under FS-UAE**:

- `data/<profile>/CRAM.bin` — 1 MB chip-RAM image
- `data/<profile>/BRAM.bin` — 512 KB slow-RAM image
- plus the CPU + custom-chip **register state**, which is compiled into `main.c`
  as a `struct profile` (see `profile_title` / `profile_state3`).

These snapshots are **derived from the copyrighted game and are deliberately not
included in this repository.** You must own the original Silkworm to create them.
Without them the program builds but exits with `cannot open data/...`.

### How the snapshots are produced

1. Boot the original Silkworm disk image (IPF/ADF) in **FS-UAE** (A500, 1 MB chip,
   Kickstart 1.3) and drive it to the exact game moment you want (title screen,
   start of gameplay, …). `tools/capture-state.sh` is a reference script showing
   how this was done with `xdotool`.
2. Save an **uncompressed** FS-UAE save state (`.uss`) at that moment.
3. Extract the memory images:
   `python3 tools/uss_extract.py state.uss outdir CRAM BRAM`
   → place them as `data/<profile>/CRAM.bin` and `data/<profile>/BRAM.bin`.
4. Extract the register state:
   `python3 tools/uss_cpu.py state.uss` (D0–D7, A0–A6, PC, USP, ISP, SR) and
   `python3 tools/uss_chip.py state.uss` (copper/DIW/DDF/DMACON/BPLCON/palette).
5. Add a `struct profile` entry in `main.c` with those register values and point
   its `cram_path`/`bram_path` at your `data/<profile>/` files.

Once the CPU resumes, the game's own vertical-blank handler re-programs the
copper/bitplane/palette/DMA every frame, so only memory + CPU registers + the
custom-chip state are needed to start. No Kickstart ROM is executed at runtime.

> **Copyright:** Silkworm and the Amiga Kickstart are copyrighted. This repo
> contains only original source code and the MIT-licensed Musashi core — no game
> data, no ROM. Only create/use snapshots from a game you own, and do not
> redistribute them.

## Notes

- **Shaders:** the built-in effects are SDL scale-quality filtering
  (`nearest`/`linear`) and a software scanline filter. True hardware CRT shaders
  (curvature, aperture grille, …) would require an OpenGL/GLSL backend, which this
  SDL2 2D-renderer port does not currently include.
- Diagnostic modes: `--blttest`, `--statetest`, `--inputtest`,
  `--state3 --inputdiff`, `--state3 --audiotest`, `<n> --state3 --seq`.

## Layout

```
Makefile            build
main.c              SDL front-end, profiles, frame loop, video options
pm_hw.c/.h          Amiga hardware (copper/blitter/bitplane/CIA/Paula/timing/save-states)
pm_render.c/.h      copper interpreter + bitplane renderer
pm_audio.c/.h       Paula audio
musashi_wrap.c      Musashi glue + memory map
musashi/            Musashi 68000 core + softfloat (MIT)
tools/              FS-UAE save-state capture helpers (uss_extract/cpu/chip, capture-state.sh)
```
