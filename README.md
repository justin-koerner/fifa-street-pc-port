# FIFA Street (2005) – PC Port

![status](https://img.shields.io/badge/status-port%20runs%2C%20testing-yellowgreen)
![playable](https://img.shields.io/badge/playable-menus%20and%20matches%2C%20not%20yet%20by%20hand-yellow)
![assets](https://img.shields.io/badge/game%20assets-not%20included-blue)
![ai](https://img.shields.io/badge/AI--assisted-yes%2C%20disclosed-lightgrey)

An open-source, native PC port of **FIFA Street (2005)**, based on the **Xbox build** (x86, Direct3D 8). This repository is only the faithful port. A remaster will happen in a separate repository once the port is clean; this port is meant to be its foundation.
**Bring your own disc:** this repository contains no game assets and no original binaries or code.

> ## ⚠️ Work in progress – no download, not yet playable by hand
> There is no release. You can build `fifastreet.exe` yourself from your own disc image (see "Build from your disc");
> it runs the menus and matches, but has not been played through by hand and has no installer.

## Current status

Rough estimates by the maintainer, not measured (the function counts are from the Ghidra project). Last updated 2026-12-15.

### The port

What a player needs: the original game code translated to C and running on Windows. These rows reach 100% when the game runs as on the Xbox.

| Area | Progress | State |
|---|---|---|
| Build from your disc | ![95%](https://progress-bar.xyz/95/?width=140&style=for-the-badge) | `scripts\setup.cmd` turns the disc image into a standalone game folder in one step (`fifastreet.exe`, `data\`); no installer |
| Recompiler (x86 to C) | ![95%](https://progress-bar.xyz/95/?width=140&style=for-the-badge) | All game code translates, compiles and links; the differential test against the original machine code finds only differences the game cannot see (x87 exception flags it never reads, random-input artefacts) and one x87 precision limit, tan near pi/2 at 0x196f60 (`docs/recompiler.md`) |
| System layer (kernel, files, threads) | ![90%](https://progress-bar.xyz/90/?width=140&style=for-the-badge) | The game boots and runs on Windows threads, files and memory; known shortcuts (host time slice, controller handle numbers) have no visible effect |
| Graphics | ![90%](https://progress-bar.xyz/90/?width=140&style=for-the-badge) | The game's own Direct3D 8 library runs; its GPU command stream draws through PC Direct3D 8 with translated shaders, textures, render targets, shadow maps, 2x supersampling and 16:9; not yet compared frame by frame with an Xbox |
| Sound | ![85%](https://progress-bar.xyz/85/?width=140&style=for-the-badge) | Software-mixed 5.1 music and hardware voices play on Windows audio with the game's volumes, envelope and filter settings; resampling is linear (the Xbox's method is undocumented), not yet checked by ear |
| Input | ![85%](https://progress-bar.xyz/85/?width=140&style=for-the-badge) | XInput pads and keyboard (stands in for pad 0); a real pad not yet tested |
| Saves and settings | ![95%](https://progress-bar.xyz/95/?width=140&style=for-the-badge) | Save game in `save\`, `fifastreet.ini` (16:9, language) |
| PC presentation | ![95%](https://progress-bar.xyz/95/?width=140&style=for-the-badge) | PC wording in all three languages, keyboard icons and loading diagrams, neutral pad for side selection. Save filenames stay compatible. |
| Networking | ![100%](https://progress-bar.xyz/100/?width=140&style=for-the-badge) | Nothing to port: the original has no network play (no Xbox network library linked) |
| **Playable build** | ![40%](https://progress-bar.xyz/40/?width=140&style=for-the-badge) | Plays from the menus through full matches with music and sound; not yet played through by hand |

### Reverse engineering (for the remaster)

Understanding the formats and code by name. The port does not need this (the translated game reads its own files); the later remaster does.

| Area | Progress | State |
|---|---|---|
| Disc / archive formats | ![95%](https://progress-bar.xyz/95/?width=140&style=for-the-badge) | Xbox ISO, BIG/BIGF/BIG3 archives, RefPack, 0xC0FB containers and `.bh` directories read; archive trailer tag open |
| Binary analysis (`default.xbe`) | ![25%](https://progress-bar.xyz/25/?width=140&style=for-the-badge) | 2,801 of 11,109 functions named, 235 class vtables labelled, field schemas of 126 datafile classes, XDK/D3D calls identified |
| Textures and UI art | ![90%](https://progress-bar.xyz/90/?width=140&style=for-the-badge) | All 5,361 SHPX images on the disc decode (P8, A8R8G8B8, DXT1, DXT3); all 21 fonts decode with metrics and kerning |
| 3D models | ![60%](https://progress-bar.xyz/60/?width=140&style=for-the-badge) | EAGL object container, vertex streams and triangle strips decoded (63 models checked) |
| Animations | ![80%](https://progress-bar.xyz/80/?width=140&style=for-the-badge) | All 4 curve types decoded and exported (18 banks, 2644 animations), skinning solved; blending between keys and hair open |
| Game data | ![50%](https://progress-bar.xyz/50/?width=140&style=for-the-badge) | `.adf` database, `.loc` strings (read and rebuilt) and datafile commands parsed; many columns unnamed |
| Front-end UI (Apt movies) | ![40%](https://progress-bar.xyz/40/?width=140&style=for-the-badge) | Movie structure and action streams dump, 34 UI command handlers located |
| Audio formats | ![75%](https://progress-bar.xyz/75/?width=140&style=for-the-badge) | Streams and all 179 bank sounds decode (EA-XA, Xbox ADPCM) at the rates the engine uses; music segment table read, the music graph is open |
| Game logic | ![15%](https://progress-bar.xyz/15/?width=140&style=for-the-badge) | Ball simulation, goal framework, team AI states, skill moves, animation parameters analysed |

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
