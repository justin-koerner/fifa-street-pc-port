# Host runtime: loader, kernel shim, Direct3D, sound and input layers

The recompiled game code (see [recompiler.md](recompiler.md)) needs what the Xbox gave it: its
image in memory, a kernel behind the import thunks, threads with the Xbox `fs` layout, and files
on a disc. `src/runtime/main.c` and `src/runtime/kernel.c` provide that on Windows.

```
fifastreet.exe [extracted disc dir, default: the exe's folder] [data dir, default: the exe's folder]
```

The build embeds the user's `default.xbe` into the exe as resource 1 (`RCDATA`, `scripts/recomp-build.cmd`);
`main.c` maps it from there. The embedded copy (`image.xbe`, written by `tools/recomp.py --all`) has the bytes of
every translated instruction zeroed, since the generated C replaces them. Kept: headers, data sections, jump
tables the generated code reads, functions with `host_trap` sites (mostly data decoded as code) and, in the
XDK library sections (which mix code and writable data), functions known only from a taken address. Checks
(2026-12-15): an instrumented build that logs any guest read of a zeroed byte ran menus to a match without a
hit, and no instruction reads a zeroed byte through an absolute address.
Closing the window waits (at most 5 s) until no guest file is open for writing, then ends the process
while holding the GIL, so a save is never cut off mid-file. `scripts/setup.cmd <iso> [dir]` makes a standalone folder: the exe and the
disc's game files, without the XBE, the ISO or the generated C.

Set `FS_TRACE=1` to log every kernel call, file open and symbolic link to stderr.
`fifastreet.ini` next to the exe stands in for the console's system settings and is written with the defaults
on the first start: `[Display] Widescreen=1` answers XC_VIDEO_FLAGS bit 16 (read by XGetVideoFlags 0x15b60e), so the
game (0x138b30) renders anamorphic 16:9 and the window and Present use 16:9; `[Game] Language=auto|english|german|french`
answers XC_LANGUAGE (1, 3, 4), auto takes the Windows display language when the disc has it, else English.
The other `FS_*` environment variables are developer switches.
`FS_DEBUG_TEXT=1` turns on the game's own debug output (flag byte 0x3012d8, print hook 0x2daf50).
`FS_STACKS=n` prints the host stacks of all threads eight times, 250 ms apart, after n seconds.
`FS_PROFILE=n` samples all threads 600 times, 5 ms apart, after n seconds and prints the busiest host and
guest functions of the threads that were running (the top frame with its source line).

## Loader (main.c)

- Guest memory is one 192 MiB host block (`g_mem`); guest address `a` is `g_mem + a`. The same pages
  appear again at guest 0x80000000 (see Direct3D below); the hardware register range 0xFD000000 and up
  is kept inaccessible, so a stray register access faults.
- The XBE header (`0x108` bytes from 0x10000) and every section are copied to their virtual
  addresses, as the Xbox loader does. The entry point and the kernel thunk table address are
  stored XOR-ed with the retail keys (`0xA8FC57AB`, `0x5B6D40B6`).
- Each thunk entry `0x80000000 | ordinal` is replaced by `kernel_thunk_value`: data exports get
  the guest address of a host-made object, function imports keep the ordinal. A recompiled
  `call [thunk]` reaches `call_guest` with that value, which hands ordinals to `kernel_call`.
- A host crash prints the access address (also as a guest address), the last indirect call target of
  the thread and the host call stack; the recompiled functions are named `f_<guest address>`, so the
  stack shows the guest call chain (frames of inlined helpers can carry a neighbour's name).

Memory map:

| Guest range | Use |
|---|---|
| 0x00010000 - 0x0031xxxx | XBE header and sections |
| 0x00320000 - 0x003fffff | kernel objects: data exports, KPCR/KTHREAD blocks, event bodies |
| 0x00400000 - 0x0bffffff | page allocator: virtual memory, contiguous memory, pool, thread stacks |

## Kernel shim (kernel.c)

One table lists all 123 imports of default.xbe with their argument count (stdcall pops it,
cdecl `DbgPrint` and the fastcall imports `KfRaiseIrql`, `KfLowerIrql`, `ObfDereferenceObject`,
`IofCompleteRequest` pop nothing). An import without a host function stops the program with its
name and caller, which is how the next missing piece shows up.

- **Threads.** Every guest thread is a host thread with its own `struct cpu`. One global lock lets
  one guest thread run at a time (the Xbox has one CPU); a thread drops it while it waits, sleeps
  or reads a file. Each handoff selects the waiter with the highest signed base priority increment.
  Ties go to the oldest waiter. Timer, DPC and quit callbacks take precedence. Higher priority
  waiters can preempt early. After 1 ms the owner yields even to a lower priority waiter, so a busy
  guest loop can still make progress on a dependency. This interval is a host policy. The console
  quantum and dynamic priority adjustments remain unverified. Checks run every 64th preemption
  point (kernel calls and generated backward jumps with contention), outside DPCs and raised IRQL.
  Without handoffs the frontend's busy message loop (0x1bfe3a) starved the timer thread it waits for.
  The program ends when the last guest thread ends.
- **`fs` layout**, as the game reads it: `fs:[0]` exception list, `fs:[4]` stack base,
  `fs:[0x20]` PRCB (= KPCR + 0x28, whose first field is the current thread), `fs:[0x24]` IRQL,
  `fs:[0x28]` current KTHREAD. The thread-local storage block sits directly below the stack base
  (`KTHREAD + 0x28` points at it); the game indexes it with a negative TLS index relative to
  `fs:[4]`.
- **Memory.** `NtAllocateVirtualMemory`, `MmAllocateContiguousMemory(Ex)` and
  `ExAllocatePoolWithTag` take pages from the allocator; guest addresses double as physical
  addresses. Small pool requests share pages by 16-byte size class. Each page keeps its own
  free list and returns to the page allocator when the last live block is freed.
- **Objects.** Events and mutants are host events and mutexes behind a handle table. Dispatcher
  objects the game initialises itself (a `KEVENT` passed to `KeWaitForSingleObject`) get a host
  event on first use, keyed by their address.
- **Files.** `\Device\CdRom0` is the extracted disc directory; `\Device\Harddisk0\Partition1\UDATA\<title id>`
  (the title's saves) is `<data dir>\save`; every other `\Device\Harddisk0\PartitionN` is `<data dir>\cache\partitionN`. Drive letters (`\??\D:` and so on) resolve through the symbolic links
  the game creates with `IoCreateSymbolicLink`; XAPI `CreateFile` passes names like `t:\x` with
  the root directory handle `-3`, the `\??` directory. `Partition0` is the raw disk: the file
  `<data dir>\cache\disk.bin` holds its 512 KiB config area, where XAPI keeps the cache partition table
  (sector 4, magic 0x97315286). Volume queries report FATX geometry (16 KiB clusters), which XAPI
  checks before it mounts a partition. `NtQueryDirectoryFile` returns one FileDirectoryInformation
  entry per call (ANSI name, no `.` and `..` as on FATX), which is how XAPI's `FindFirstFile` lists
  the save games.
- **Save signatures.** `XcSHAInit/Update/Final` compute SHA-1 for XAPI's HMAC save signatures
  (0x1606b8). The game only passes the context on, so the host keeps its own state in it.
- **Timers and DPCs.** `KeSetTimer(Ex)` arms a host thread-pool timer; when it fires, the timer is
  signalled and its DPC routine runs in a separate guest context at DISPATCH_LEVEL under the global
  lock. `KeInsertQueueDpc` queues the routine the same way.
- **Hardware the PC does not have.** Device interrupts (the GPU's) are connected but never fire;
  `KeSynchronizeExecution` calls the routine directly. PCI configuration reads return zeros and writes
  are dropped. `AvSetDisplayMode` does nothing (the window shows the frames); `AvSendTVEncoderOption`
  answers only the AV-capabilities query (option 6): SCART cable plus the factory AV region.
- **Settings.** `ExQueryNonVolatileSetting` answers language English, AV region PAL and game
  region "rest of world" (the PAL disc). `XboxKrnlVersion` reports 1.0.5838.1.

## Direct3D (d3d.c, gpu.c, nv2a.c, render.h, render_d3d8.c)

The game links the XDK Direct3D 8 library statically (XBE section `D3D`, 0x2500c0-0x263ae0). The
recompiler routes every function of that section through `lib_call`; the translation of each stays
available as `o_<address>`.

- **The library runs as shipped** for everything that is CPU bookkeeping: resource headers, render-
  and texture-state shadows, frame-buffer surfaces, device fields, push-buffer space. The game reads
  and writes these structures directly, so they have to stay the original ones.
- **No-hardware mode.** Before the original `Direct3D_CreateDevice` runs, the host sets device flag
  0x2000 (device + 8). In that mode the library's own `CDevice_KickOff` (0x251c50) never touches the
  GPU: it sets GET = PUT on a stand-in control block and marks every fence as reached, so push-buffer
  space and fence waits resolve at once. The GPU never runs the push buffer; the host reads it (below).
- **GPU registers.** The library's miniport keeps the NV2A register base at `[device + 0x1c28]`; the host
  replaces the function that sets it (0x259da1) and hands it a 16 MiB block of guest memory instead, so
  register and instance-memory writes made through the base go nowhere. Functions that wait for the
  GPU (0x25a0e1, idle wait) return at once. Absolute register addresses (0xFD000000 and up) fault: the
  loader keeps that range inaccessible, so a missed hardware access stops with its address.
- **Vertical blank.** On the Xbox the GPU interrupt's DPC calls the miniport's handler (0x259430) once
  per field: vblank count, due flips, the device's VerticalBlankEvent that `BlockUntilVerticalBlank`
  waits on, and the game's vblank callback. A host thread calls that same handler in DPC context at
  the display rate (the presentation parameters' refresh rate, else 50 Hz for the PAL region).
- **Frame pacing.** The game asks for `D3DPRESENT_INTERVAL_DEFAULT` (presentation interval 0), so the Xbox
  shows one frame per vertical blank. Its logic steps once per frame (the match clock advances by the
  same amount per frame at any frame rate), so the pace has to be the Xbox's. Each `Swap` ends with
  `FLIP_INCREMENT_WRITE` and `FLIP_STALL`. The GPU stalls there until the vertical blank has performed the
  queued flip (one flip per vertical blank), and `Swap` waits with `D3D_BlockOnTime` for the previous
  frame's fence behind it, so the CPU runs one frame ahead. The host reads the push buffer at once, so
  the reader waits at frame n's `FLIP_STALL` (inside `Swap` n, global lock released) until frame n-1's
  flip is done on the host vertical blank above: the moment that fence would pass. Menus and matches
  run at 50 frames per second.
- **Where the draws come from.** The XDK library is a thin writer: its draw and state calls put NV2A
  methods into the push buffer, and the game also writes methods itself (immediate-mode batches,
  `BeginPush`, prebuilt push buffers run by `RunPushBuffer`). The push buffer is therefore the one
  complete record of the game's GPU work. `gpu.c` hooks `CDevice_KickOff` (0x251c50, 0x251d00) and reads
  the new part of the push buffer before the original runs: it follows jumps, calls and returns, keeps
  the 3D object's register state, vertex program and constants, and collects vertices (immediate
  attributes and vertex arrays) between `BEGIN_END` methods. Command and method encodings are taken from
  xemu and not verified on hardware.
- **Translation** (`nv2a.c`). At each draw the NV2A state becomes PC Direct3D 8 state:
  - vertex programs become `vs.1.1` tokens. The 13 NV2A temporaries are allocated onto 12 by the live
    range of each value (a write of all four components that does not read the register starts a new
    value), and the screen mapping of the position follows the last op that touches it.
    A tail undoes the screen mapping the XDK appends, so D3D8 sees clip space.
  - D3D8 offers 96 vertex shader constants, the Xbox 192. Each program's static constants are copied to
    c0 onwards. Relative reads (skinning: `c[a0 + i]` with `a0` from a vertex input, the palette slot) get
    one window of constants per slot the draw uses. The input is rewritten to the window's start, and
    the draw is split where the windows run out. PC games of the time split skinned meshes by bone
    palette the same way.
  - every draw goes to D3D8 as `DrawIndexedPrimitiveUP`: the collected vertices once, and the NV2A
    primitive (strips, fans, quads) as a list of indices into them. A split skinned draw rewrites the
    palette input of its batch's vertices right before each batch (the UP call copies them).
  - register combiners become `ps.1.1` (texture modes, combiner stages, final combiner). COMBINER_CONTROL
    bits 12/16 give every stage its own factor 0/1 (else all stages use stage 0's); a texture stage that
    is off reads 0; DOT_PRODUCT followed by DOT_ST becomes `texm3x2pad`/`texm3x2tex` (these three after
    xemu, unverified on hardware).
  - texture mode 1 (PROJECT2D) looks up at (s/q, t/q). D3D8 does not divide by w when a vertex shader
    runs, so the program's q (oTn.w) is also written to z, its own z writes to such a stage are dropped and
    the stage uses `D3DTTFF_PROJECTED | D3DTTFF_COUNT3`; q is 1 where the program leaves it (xemu). The
    arena floors take projected shadow maps this way. An ILU `mov` copies the whole vector; only the scalar
    ILU ops take the first component.
  - textures are decoded from swizzled, linear or DXT memory; the movie frames are linear YUY2
    (format 0x24) and become RGB with the BT.601 video-range formula. Linear textures are addressed in texels on the
    NV2A, so the program's output to `oTn` is scaled to 0..1 for those stages only; other stages keep
    the instruction as it is (texture matrices written with `dp4`). Render targets are D3D8 textures looked
    up by guest address. The surface clip (0x200/0x204: x or y in the low 16 bits, width or height in the
    high, as xemu reads them) becomes the D3D8 viewport, and a surface keeps its texture when a later clip on
    it is smaller: after a match the replay draws letterboxed (clip y 115, height 346) into the same frame
    buffer that was cleared at full height, and a new texture per size lost the picture (black screen). The
    same holds for width: the player editor's head view clips the anti-aliased 1280x576 surface to 1164x476 and
    back every frame, which left the head editor black until 2026-12-17.
  - blend, depth, stencil, alpha test, cull and colour-mask registers become D3D8 render states (NV2A takes GL
    enums; the stencil method offsets are from xemu). The match uses stencil to clear and to draw a strip only
    once per pixel (NOTEQUAL 1, then REPLACE).
- **Render layer** (`render.h`, `render_d3d8.c`): loads `d3d8.dll` at run time (no SDK or import library
  needed) and creates a device on a window of its own thread, with hardware vertex processing when it
  offers `vs.1.1` and 96 constants, else D3D8's software vertex pipeline. `Swap` keeps the original's
  bookkeeping and then presents the surface drawn last. `FS_GPU_LOG=n` prints the first n draws,
  clears and new surfaces. `FS_GRAB=n` saves the back buffer of every n-th frame as `grab_<frame>.ppm`, which
  shows what the game drew whatever the desktop does with the window.
- **Status.** The loading screen (background, font, loading bar, downsample from the anti-aliased surface
  into the front buffers) renders. After it, the game clears its surface every frame and draws nothing
  yet; why the boot does not go on to the intro movie or the menu is open.
- Physical memory view: like the Xbox, guest memory is visible a second time at 0x80000000 (resource
  locks return `0x80000000 | physical`); the loader maps the same pages 2 GiB higher, which needs a
  large-address-aware build. MmAllocateContiguousMemory(Ex) hands out its blocks in that view too, as the
  kernel does: texture setup (0x195061) registers a texture in place only when its record lies in
  0x80000000-0x8fffffff and otherwise copies the pixels once, which froze the replay fade lookup.

## Input (input.c)

The XAPI input library is linked statically too (XBE section `XPP`, 0x26f2e0-0x277164) and is routed
the same way. On the Xbox, `XInitDevices` starts the library's own USB stack (OHCI host controller,
hub, controller and memory-unit drivers). The PC has none of that hardware, so the game-facing entry
points run on Windows XInput instead:

- `XInitDevices` starts nothing. `XGetDevices` and `XGetDeviceChanges` run as shipped; they only read
  the device type's port bitmasks. The host scans devices once a second and latches changes
  until the guest consumes them. Polling an open pad can report removal sooner. No memory unit
  is ever reported.
- `XInputOpen/Close/GetCapabilities/GetState/SetState` use the XDK structure layouts, checked against
  the game's callers. Each port has one reusable guest handle with a packet number and report.
  Opening the same device twice fails. A removed device needs a close and reopen before use.
  The analog face buttons read 0 or 255, and Black and White sit on the right and left
  shoulder buttons (a host mapping, the PC pad has no such buttons). Rumble requests complete at once.
- While no controller is in port 0, the keyboard plays pad 0 (host mapping): WASD left stick, arrow
  keys d-pad, IJKL right stick, Space A, E B, Q X, R Y, C Black, Z White, Left Shift / Left Alt the
  left / right trigger, Enter START, Escape BACK, F / V the stick clicks. Keys count only while the game
  window has the focus; port 0 is looked for a controller once a second.
- `FS_PAD=ms:buttons,...` scripts pad 0 for test runs without a controller: from `ms` after the first
  poll it holds `buttons` (hex, Windows `XINPUT_GAMEPAD` bits, e.g. `10` START, `1000` A).
  Scripted pad 0 never sends vibration to a physical controller.

The priority, pool and input changes were developed with AI assistance. The offline kernel
tests in `scripts\recomp-test.cmd` cover contention, allocation lifetimes and simulated hot-plug.

## Sound (sound.c)

DirectSound is linked statically too (XBE section `DSOUND`, 0x265ec0-0x26f2d4) and is routed the same
way. It drives the MCPX audio hardware directly (APU registers at 0xFE800000, AC97 at 0xFEC00000) from
about 45 functions, so the game-facing entry points (the C wrappers the game calls) are host code.
Buffers keep the hardware's clock: `Play`, `Stop`, `Pause` and `SetCurrentPosition` act on a position
that advances while the buffer plays and wraps in a looping buffer, and `GetStatus` and
`GetCurrentPosition` report it. The game's software mixer (0x174f60) fills its 0x7080-byte ring up to
that position, and the movie player runs on the mixer's clock: with the position fixed at 0 the first
movie never advanced.

What is heard comes from one audio thread that stands in for the APU. Every 10 ms it takes the next
block of the ring (6 channels, 48 kHz, 16-bit PCM; channel i on mix bin i, as the game routes it with
`SetMixBins` at 0x174ee3) and adds every playing hardware voice. The game creates 176 of those at 0x174bbd:
mono Xbox ADPCM (36-byte blocks, 64 samples per block from the format's `wSamplesPerBlock`) or 16-bit PCM.
`SetFrequency` selects a [voice pitch](https://xboxdevwiki.net/APU) in steps of 1/4096 octave.
The host rounds the normalized rate to float, applies the guest rounding mode to the logarithmic
pitch, clamps it to the voice range and computes the resulting source frames per output frame.
A zero frequency restores the buffer format rate. The six-channel output ring stays at 48 kHz.
`SetLoopRegion` specifies byte offsets and lengths. The mixer converts both endpoints to frames,
wraps fractional positions within the region and interpolates across the seam. One-shot playback
uses the full buffer. The pitch calculation and loop boundaries were checked against the disc
with AI assistance. The MCPX interpolation filter itself remains unverified.

Each voice goes to the speaker bins with
the volumes from `SetMixBins` and `SetMixBinVolumes` (1/100 dB, -10000 silent); the game pans itself,
e.g. the two halves of a stereo sound go to bins 0 and 1. Bins above 5 are effect sends and are dropped,
the bin numbers are the XDK's speaker ids. What the game does with them (read from the XBE, 2026-12-17):
- Every hardware voice is created with sends 0xb and 0xc at -10000.
- 0x178870 sets bin 0xb of a hardware voice from its group's send level (group +0x64, a float per send,
  copied from sound data at 0x1722ec) through the dB table at 0x2d3000. Software voices take the same
  call into the translated software mixer (0x17bde0). At voice start it runs only while the reverb
  index at 0x2d3cd0 is 0 or more. That index starts at -1, and its only writer (0x1787b0) stores -1
  again. Nine other references reach 0x178870 (0x1711df, 0x173288, 0x173a43, 0x173ad7, 0x178e26,
  0x178e41, 0x179540, 0x17cb77, 0x17d1a6); those read loop over the send count (0x2d3214, set to 2
  at 0xc41eb). Whether any sound data holds a send level above 0 is not checked.
- The one I3DL2 listener the game sets (0x1787a3, preset at 0x2d3850) has room, reflections and reverb
  at -10000, which is silent.
- The four gain effects of the downloaded DSP image (`SetEffectData` from 0x178825 and 0x17884d,
  effects 1 to 4) are set only during init: the fade they follow (current 0x2f2e3c, target 0x2f2e40) is
  written nowhere else, so it never moves.

A seven-minute scripted run (`FS_PAD`, from boot through a whole match to its end screen, checked by
`FS_GRAB` frames) logged every effect-bin entry of every `SetMixBinVolumes` call: there were none, so
the hardware branch of 0x178870 never ran, including from the send-count loops, which the reverb index
does not gate. The run also made no listener call and set the effect data only during init. The DSP image itself is not run. Its overall gain on the speaker bins and its reverb
defaults (used if a send is ever raised before any listener call) are unknown.

The block goes to Windows audio (`waveOut`, 5.1, mixed down by
Windows). Buffer positions advance only in this thread, so the mixer, the movies and the end of a voice
follow the sound card; without an audio device the thread keeps the same 10 ms clock with `Sleep`.
The game's only amplitude envelope (`SetEG` at 0x174c75: sustain 0xff, all times 0) and the envelope release
of `StopEx` (release time 0) change nothing and need no code. Not applied yet: `SetFilter` (a DLS2 low-pass
from 0x178b88 with a coefficient from the table at 0x2a5830; the APU's filter response is not known);
resampling is linear. The voices' clock used to come from
`nAvgBytesPerSec`, which the game sets to 48000 x 36 for ADPCM: a 1.5 s voice ended after 12 ms and the
game stopped it at once.
`FS_SOUND_LOG` prints every buffer, play and stop, `FS_SOUND_DUMP=file` writes the 6-channel blocks,
`FS_MUTE` sends silence instead (the clock keeps running).

## Host-provided guest functions

A few game functions program Xbox hardware directly (GDT, PCI, GPU registers). The recompiler
leaves their bodies out (`HOST_FUNCS` in `tools/recomp.py`) and `runtime.c` defines them:

| Function | Original behaviour | Host |
|---|---|---|
| 0x15cbd3 | XAPI init: maps the kernel INIT section (found through the kernel PE header at 0x80010000) into GDT entry 1, saves the old entry at 0x308eb8 | `ret`; the restore path at 0x160664 skips while the saved entry is 0 |
| 0x160cdd | XAPI FATX format, `BOOL (ANSI_STRING *volume, ULONG cluster_size)`: writes superblock, FAT and root directory through the raw volume | empties the partition's host directory, returns TRUE |

## Status

See the milestone list in [recompiler.md](recompiler.md).
