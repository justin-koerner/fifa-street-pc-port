# FIFA Street (2005) – PC Port

![status](https://img.shields.io/badge/status-reverse%20engineering-orange)
![playable](https://img.shields.io/badge/playable-no-red)
![assets](https://img.shields.io/badge/game%20assets-not%20included-blue)
![ai](https://img.shields.io/badge/AI--assisted-yes%2C%20disclosed-lightgrey)

An open-source, native PC port of **FIFA Street (2005)**, based on the **Xbox build** (x86, Direct3D 8). This repository is only the faithful port. A remaster will happen in a separate repository once the port is clean; this port is meant to be its foundation.
**Bring your own disc:** this repository contains no game assets and no original binaries or code.

> ## ⚠️ Work in progress – no download, not yet playable by hand
> There is no release. You can build `fifastreet.exe` yourself from your own disc image (see "Build from your disc");
> it runs the menus and matches, but has not been played through by hand and has no installer.

## Current status

Rough estimates by the maintainers, not measured percentages, except the function counts, which are taken from the Ghidra project. Rows describe analysis plus tooling. Port code so far is the recompiler and its runtime: the whole game code translates to C, compiles and links, and `fifastreet.exe` boots it through the Xbox system initialisation, Direct3D, sound and input set-up and the game's data loading into its frame loop, renders the loading screen through PC Direct3D 8, plays the opening movies, runs the attract-mode demos and, with pad input, goes through the save-game prompt, the main menu and team selection into a running match (pad or keyboard) at the Xbox's 50 frames per second, with sound (the game's software mixer with its menu and match music, and its hardware voices). Every main-menu mode opens, a match plays to its end through the replay and result screens, and the save game loads on the next start. `scripts\setup.cmd` builds a standalone game folder from the disc image in one step (the exe needs neither the ISO nor the XBE afterwards). Last updated 2026-12-15.

| Area | Progress | State |
|---|---|---|
| Disc / archive access | `█████████░` ~90% | Xbox ISO, BIG/BIGF/BIG3 archives, RefPack, 0xC0FB containers extract |
| Binary analysis (`default.xbe`) | `███░░░░░░░` ~25% | 2,801 of 11,109 functions named (2,071 descriptive names; 509 structural `<Class>_vfN` vtable-slot names; 176 known only by source file; 45 thunks), 235 class vtables labelled, field schemas of 126 datafile classes extracted, XDK/D3D calls identified |
| Textures and UI art | `███████░░░` ~70% | SHPX `.xsh` sheets decoded; fonts `.xfn` decoded (6 glyph bytes open) |
| 3D models | `██████░░░░` ~60% | EAGL object container, vertex streams and triangle strips decoded (verified on 63 models: heads, hair, tops) |
| Animations | `████████░░` ~80% | All 4 curve types decoded and exported (18 banks, 2644 animations); skinning solved (3-bone blend tables, palette = inverse bind x pose, `skinpose` poses torso/head/legs from a bank key frame); timing/blending between keys and hair not done |
| Game data (database, strings, scripts) | `█████░░░░░` ~50% | `.adf` database, `.loc` strings and datafile commands parsed, many columns still unnamed |
| Front-end UI (Apt movies) | `████░░░░░░` ~40% | Movie structure and action streams dump, 34 UI command handlers located |
| Audio | `█████░░░░░` ~55% | EA-XA streams decode (mono/stereo/4-ch, split into streams), bank directory names listed (partial). In the port the game's software-mixed 5.1 ring and its hardware voices (Xbox ADPCM, PCM) play on Windows audio, the menu music included; the low-pass filter not applied, not yet checked by ear |
| Recompiler (x86 to C) | `██████░░░░` ~55% | Whole game code translates, compiles and links (wrong function splits are translated through); 18,299 random test cases compared against the original, open differences listed in `docs/recompiler.md`. Kernel shim and host layers (Direct3D, sound, XInput) run the game into its frame loop |
| Rendering layer (Xbox D3D8 → PC Direct3D 8) | `█████░░░░░` ~50% | Original D3D8 library runs for its bookkeeping; the host reads the push buffer and draws through PC Direct3D 8: vertex programs → vs.1.1 (skinning split to 96 constants), register combiners → ps.1.1, swizzled/linear/DXT textures, render targets, blend/depth/stencil/cull states, projected shadow maps, frame pacing at the display rate as the original flips. Menus, attract-mode demos and matches render at 50 fps, through the goal replay and the result screens; fixed-function transform and supersampling not done |
| Game logic / gameplay | `██░░░░░░░░` ~15% | Analysis only: ball simulation (1/60 s, gravity, drag, materials), goal framework (all 13 goal classes), team AI states and ball-owner handlers, beat/skill-move interaction, per-player animation parameters with their original names, anim event timing. No port code |
| Input, networking, save games | `████░░░░░░` ~40% | Pad input runs on Windows XInput, the keyboard stands in for pad 0 without a controller; the game creates, signs and writes its save game to the host data directory and loads it on the next start. Pad mapping, input recorder, save library and profile serializer analysed. Networking not looked at |
| **Playable build** | `███░░░░░░░` **~30%** | A match runs from the menus with keyboard input, music and sound effects; not yet played through by hand, a real pad untested; players build it from their own disc with `scripts\setup.cmd`, no installer |

## Roadmap

- [x] Extract the Xbox disc, load `default.xbe` into Ghidra 12.2 (pinned loader build)
- [x] Archive and container formats (BIG family, RefPack, SHPX, EAGL ELF objects)
- [x] Front-end layer classes, database, string and datafile formats
- [x] Model geometry (vertices, UVs, triangle strips)
- [x] Skeleton and animation curve decoding
- [ ] Skinning and animation playback
- [ ] Audio decode (EA ADPCM streams, sound banks)
- [ ] Apt UI player or re-implementation of the 100+ screens
- [ ] Recompiler: translate the x86 code of your own `default.xbe` to C at build time (generated code is never committed)
  - [x] Milestone 1: `tools/recomp.py` translates `hash_djb2`; the 32-bit differential test (`scripts/recomp-test.cmd`) matches the original machine code on 28/28 inputs
  - [x] Milestone 2: all 11,350 functions translate, compile and link (`scripts/recomp-build.cmd`); the differential test (`scripts/recomp-diff.cmd`) compares 4,475 functions against the original machine code on random inputs
  - [x] Milestone 3: `fifastreet.exe` loads `default.xbe` like the Xbox loader and runs it on a kernel shim (threads, memory, files, timers, `docs/runtime.md`) through XAPI and CRT start-up into `main`, until Direct3D writes the GPU registers
  - [x] Milestone 4: Direct3D, input and sound entry points run on the host (`docs/runtime.md`); the game reaches its frame loop and presents cleared frames in a host window
- [ ] Render layer on PC Direct3D 8: draws, textures, shaders and the game's own push-buffer writes; kernel shim grows with each import the game reaches
  - [x] Milestone 5: the loading screen renders through PC Direct3D 8 (`docs/runtime.md`)
  - [x] Milestone 6: the boot goes on past the loading screen, plays the EA SPORTS BIG and intro movies (picture only) and shows the title screen ("Press Start")
- [x] Boot to the main menu
- [x] Load a pitch and render a match scene (a match plays through to the result screens)
- [x] One-step build from the user's disc image into a standalone exe (`scripts/setup.cmd`)
- [ ] Full gameplay, identical to the original

## What is in this repository

| Path | Content |
|---|---|
| `tools/` | Python tools for the original formats: `xiso`, `bigtool`, `xsh`, `xfn`, `eagl`, `animbank`, `animcurve`, `animexport`, `skel`, `schl`, `abk`, `nv2avs`, `skin`, `skinpose`, `gltfplayer`, `playerbuild`, `hsvtune`, `apt`, `aptconst`, `adf`, `loc`, `datafile`, plus Ghidra scripts in `tools/ghidra/` |
| `symbols/` | Names and addresses recovered from the binary (functions, data labels, vtables) |
| `docs/` | AI policy, recompiler design (`recompiler.md`), host loader, kernel shim and host layers (`runtime.md`) |
| `scripts/` | Build and headless-run helpers for Ghidra; `recomp-build.cmd` (translate, compile and link all code), `recomp-test.cmd` and `recomp-diff.cmd` (differential tests against the original machine code) |
| `src/` | Port source: `runtime/guest.h` and `runtime/runtime.c` (guest memory, CPU state, dispatch and instruction helpers for recompiled code), `runtime/kernel.c` (Xbox kernel shim), `runtime/main.c` (XBE loader, `fifastreet.exe`) |
| `tests/` | Recompiler checks: link smoke test and differential tests that run the original machine code next to the generated C |

Findings that are not verified against the binary are marked as such in the tools and docs.

## Build from your disc

Needs Windows, Python 3 with `capstone` and `Pillow` (`pip install capstone pillow`), Visual Studio with the C++ x86 tools, and your own image of the
European Xbox disc (En/Fr/De; the build checks the SHA-256 of its `default.xbe`). One command extracts the disc,
translates the game code to C, compiles it with the game's data embedded in `fifastreet.exe` (the original x86 code bytes are zeroed
in that copy; the translated C replaces them), and then deletes the XBE and the generated code. The folder keeps only `fifastreet.exe` and the disc's game files (`data\`); the ISO is
no longer needed. The game texts that name the console (saving, hard disk, controller port) get PC wording on the way
(`tools/pc_texts.tsv`), and the button icons show the keyboard keys of the host mapping (`tools/pc_assets.py`). Settings (`[Display] Widescreen`, `[Game] Language`) are in `fifastreet.ini` next to the exe, saves in
`save\`. Nothing of the game leaves your machine or goes into this repository:

```
scripts\setup.cmd "FIFA Street.iso" C:\Games\fifastreet
C:\Games\fifastreet\fifastreet.exe
```

## Using the tools

You need your own legally obtained copy of the game. Extracted files stay on your machine; the `.gitignore` excludes discs, `.xbe` files and extracted data.

```
python tools/xiso.py extract game.iso out/             # unpack the disc
python tools/bigtool.py list out/data/models.big      # list a BIG archive (path depends on the disc layout)
python tools/eagl.py obj head.ord head.orl > head.obj  # export a model
```

## Legal

This is a fan project for interoperability and preservation. It is not affiliated with or endorsed by Electronic Arts. "FIFA Street" and related names are trademarks of their owners. No copyrighted game data is distributed here; you must supply your own copy of the game.

## AI use

AI tools assisted with analysis, tooling and documentation. Every finding about the original binary is meant to be checked against the binary itself; unverified claims are labelled. See [docs/AI_POLICY.md](docs/AI_POLICY.md).
