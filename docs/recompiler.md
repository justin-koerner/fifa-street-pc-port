# Recompiler design

Goal: translate the x86 code of the user's own `default.xbe` into C at build time. The generated C is never committed; it is produced on the user's machine from their disc.

## Inputs
- `default.xbe` from the user's extracted disc (read at build time only).
- `symbols/functions.tsv` and `symbols/pending_functions.tsv`: function start addresses (addresses only, no code bytes).
- Function starts the lists miss are found while translating: jump and call targets, and code addresses the code takes as values (`push imm`, `mov x, imm`: callbacks, handlers) that lie outside every translated function, and aligned dwords in any section that point just behind a translated function with only int3/nop padding in between (driver and dispatch tables inside the library sections), or into code no translated function covers, at a 16-byte boundary right behind int3/nop padding or behind the jump table of the code before it (handler tables that point into gaps of the symbol lists, such as the ones at 0x2c36d0 and 0x2c34fc). A taken address whose translation contains a trap is a constant that only looks like code and is dropped.

## Generated code model
- **Guest memory**: one byte array `g_mem`; a guest address `a` is `g_mem + a`. Loads and stores go through `RD8/16/32/64` and `WR8/16/32/64` (`src/runtime/guest.h`). Guest pointers stay 32-bit values, so the same code works in 32- and 64-bit hosts.
- **CPU state**: `struct cpu` holds the eight general registers, the FS base, the x87 stack (`st[8]`, `top`, status and control word), eight SSE and eight MMX registers. Each generated function `void f_XXXXXXXX(struct cpu *c)` copies the general registers into C locals, works on locals and writes them back before returning or calling.
- **Decoding**: recursive descent from each function start, so data between functions is never decoded. Every jump or call target outside the current function becomes a function of its own. Code that runs on into the next function start without a jump or return belongs to the same function (a wrong start in the symbol lists split it: `FUN_000c80fd` begins after a `cmp` whose flags its first jump reads), so decoding continues into it; the next start is still translated on its own as well.
- **Stack**: lives in guest memory, `esp` is a guest address, so the original stack layout is kept exactly. A `call` pushes the real return address, calls the C function, and the callee's `ret n` pops it plus `n` bytes.
- **Control flow**: one C label per jump target; `jcc` becomes `if (cond) goto L_<addr>`. A jump out of the function becomes a tail call (`SAVE(); f_X(c); return;`). Indirect calls and jumps go through `call_guest`, a binary search over the table of all translated functions. A `jmp [reg*4 + table]` becomes a `switch` over the entries read from the XBE: as many as the `cmp reg, n; ja default` right before it allows, where an entry outside the function becomes a tail call (a wrong start in the symbol lists can cut a function short, e.g. `FUN_00075d8c` inside `cCircleChooser_choose`, which is not even an instruction boundary); without that guard, the entries that point into the function; after `neg reg` (CRT `memcpy`), or when no entry above it is a target, the entries below the table address count too, and a first entry that is not a target is skipped when the second one is (CRT `memmove` never uses index 0 of one table).
- **Host-provided functions**: the few functions that program Xbox hardware directly are left out (`HOST_FUNCS` in `tools/recomp.py`) and implemented by the runtime, see [runtime.md](runtime.md).
- **Flags**: ZF, SF, CF, OF and PF are C locals. A liveness pass over each function emits only the flags a later instruction can read (conditional jumps, `setcc`, `cmovcc`, `adc`/`sbb`, `lahf`, `pushfd`); calls and returns end liveness.
- **Sub-registers and sizes**: 8-, 16- and 32-bit operands with the x86 flag rules per size; partial register writes keep the other bits.
- **x87**: the stack is `double st[8]` with a TOP index; `fnstsw` builds the status word from sticky exception flags, condition codes and TOP, so the compiler's `fnstsw ax; test ah, ...` and `sahf` compare idioms work unchanged. Integer stores round per the FCW rounding field. 80-bit loads and stores convert to and from double (`rd_f80`, `wr_f80`).
- **SSE/MMX**: the Xbox CPU is a Pentium III, so SSE is single precision only; MMX operations are helpers in `src/runtime/runtime.c`.
- **Privileged or unknown instructions** (`in`, `cli`, `int3` padding reached through fall-through, ...) become `host_trap(c, addr, text)`, which stops the game: the translation ends the function there, and carrying on would leave the caller's registers and stack wrong. `report.txt` in the build directory lists every site. `wbinvd` (cache flush) and `out` (port writes in the XDK's hardware set-up) have nothing to do on a PC and translate to nothing; `in` reads through `host_port_in`, which answers 0 (the only port read reached is the field-parity bit in the D3D vblank handler).
- **The Direct3D, sound and input sections** (D3D 0x2500c0-0x263ae0, DSOUND 0x265ec0-0x26f2d4, XPP 0x26f2e0-0x277164): every function there becomes `f_X(c) { lib_call(c, X); }`, and its translation is kept as `o_X`; `table.c` lists the `o_` functions for the host layer (see [runtime.md](runtime.md)).

## Runtime
`src/runtime/runtime.c`: guest memory pointer, `call_guest` dispatch, `host_trap`, `rdtsc`, x87 rounding and conversion helpers, MMX helpers. `call_guest` hands kernel import thunks (`0x80000000 | ordinal`) to the kernel shim; the loader and the shim are described in [runtime.md](runtime.md).

## Building
- `scripts\recomp-build.cmd <default.xbe>`: translates every function (`tools/recomp.py --all`), compiles the C with MSVC x86 and links it twice: with `tests/recomp_link.c`, which maps the XBE sections and calls `hash_djb2` through the dispatch table, and with the loader and kernel shim into `fifastreet.exe`, which carries the XBE as an embedded resource (`runtime.md`). `scripts\setup.cmd <iso> [dir]` runs all of it from the disc image and keeps only the exe and the game files.
- `scripts\recomp-test.cmd <default.xbe>` runs the single-function comparison and offline x87, mixer and kernel tests.

## Verification
- `tests/recomp_test.c` runs the original bytes of `hash_djb2` next to the generated C (28 inputs).
- `tests/sound_test.c` checks frequency reset and PCM and ADPCM loop boundaries with synthetic audio. The full build also compares the mixer against the translated pitch function at every integer rate from 1,000 through 96,000 Hz in `tests/recomp_link.c`.
- `scripts\recomp-diff.cmd <default.xbe> [cases]` is the broad differential test. `tests/recomp_diff_host.c` is an executable fixed at 0x10000 whose own image reserves the XBE's address range; it loads `recomp_diff.dll`, which copies the XBE sections to their real addresses. With `g_mem = 0` the original machine code and the recompiled C run on the same memory. For every self-contained function (no kernel imports, FS, `rdtsc`, unresolved indirect control flow, traps, and only such callees) it runs both with the same random registers, stack and data, then compares `eax`, `esp`, callee-saved registers, `.data`, the scratch memory the pointers point into, and the x87 result. The recompiled side runs first; cases where it faults are skipped. A fault on the original side only, or a hang, ends the process; `tests/recomp_diff_run.py` records it and resumes with the next function.

### x87 differential test
The default test sets the native and guest control words to `0x027f` so native arithmetic rounds to the same 53 significand bits as the translator's doubles. The native exponent range is still wider. Set `DIFF_EXTENDED=1` to stress the translation against the old `fninit` setting (`0x037f`, 64 significand bits). The test setting does not establish the control word on console hardware.

Set `DIFF_ONLY=11fae0` and run `scripts\recomp-diff.cmd <default.xbe> 0` for the fixed cancellation case alone. It runs before random inputs as case -1. With 53 bits, subtracting 2^-60 from 1 rounds back to 1. With 64 bits, the difference survives the next subtraction and the output at +0x14 differs. The extended mode should report this mismatch. Both modes use separate scratch buffers for the input vector and output matrix. The test stops at the first mismatch per function, so the count of failing functions cannot measure a per-case failure rate.

### x87 status checks

With the 2026-12-16 translation, all 29 former low-bit failures matched at their original isolated case indices. The fixed-seed runs compared 832 cases and skipped 1,920 invalid random inputs. The next broad run had 14 findings, including a low-bit mismatch at 0x2c110. Counts vary as the harness restarts after faults. The comparison still checks the entire EAX register.

The translator recognizes an extended load immediately followed by a double store and pop when the store has no branch label. A single x87 conversion keeps the source exponent until the store, including the overflow and inexact bits read by the CRT. The remaining x87 stack still uses doubles.

The comparison harness gives matrix routines aligned buffers and valid row indices. It supplies a nonzero timer frequency and divisors where required. For two epilogue entries it reserves the saved registers and local space before dispatch. Both sides see the same return PC, including during stack probing. An invalid or untestable DIFF_ONLY address fails explicitly. These fixtures test valid calls. They do not establish parity for illegal addresses, alignment faults or divide errors.

After the call-frame and conversion fixes, the 40 original targets matched in 3,648 comparisons, with 1,920 random cases skipped. A separate three-case run across 4,236 functions compared 5,482 cases, skipped 7,200 faulting cases and nine looping functions, and reported zero findings. These results cover the cases actually compared.

### Targeted comparisons (Codex, 2026-12-16)

Use the same command with a positive case count and one of these hexadecimal values for `DIFF_ONLY`.

- 17e70 gets three xyz vectors and a separate 72-byte destination. The default run starts with a fixed overflow case. Set DIFF_ONLY=17e70 and pass zero random cases to run it alone. Two perpendicular vectors of length 2^64 produce a cross product outside the float range. Normalization then combines quiet NaNs with opposite signs. The runtime keeps the larger significand and breaks ties in favor of the positive sign, as checked against native x87 arithmetic in tests/x87_test.c. Set DIFF_BOUNDED_XYZ=1 for coordinates from -128 to just below 128 in steps of 1/256. This is a test range, not a claim about the world bounds.
- 1a6a10 uses a list head in the restored data snapshot and a writable node. The first 16 indices are test inputs, not an inferred table size.
- 23d011, 23d013 and 23d03b need a writable caller frame and two live x87 operands. The harness tests finite values and quiet NaNs with payloads. The runtime keeps the NaN sign and fraction bits representable in binary64 across extended-format loads and stores. The link test checks bitwise round trips, including signed zeros and infinities.


This investigation and the regression test used AI assistance and were checked locally against the original binary.

### Coverage and reproducibility (2026-12-16)

Earlier broad runs were not reproducible: two runs of the same build gave different counts and different findings. Three causes, all in the harness:
- the scratch block came from `VirtualAlloc(NULL, ...)`, so the random pointers changed with the process layout; it is now mapped at 0x30000000;
- the guest stack was an uninitialized local array, and functions read past their eight random arguments into leftover host data (0x171220 compared or faulted depending on the size of the environment); it is now zeroed;
- the random sequence and the image carried over from function to function, so a hang or a restart changed every later function's inputs. Each function now starts from the loaded image and the same seed, which also makes a `DIFF_ONLY` run see the same cases as the broad run.

Two final runs, one with a 20,000-character environment variable, gave the same seven findings; 690 and 693 functions never compared. The three that differ (0x175d90, 0x175f30, 0x1791e0) index a table at `[0x2f2d44]` (null in the loaded image) with a random argument times 144, so whether the address hits host memory depends on the process layout. The skipped count also varies, because the watchdog that stops long loops goes by wall-clock time.

Two artefacts are fixed: `host_trap` returns without a kernel, so a divide error caught by the translation (0x1b8760) looked like a clean run while the original faulted; the harness now counts a trap as a fault (`g_host_traps`). And the restored and compared range now runs from `.data` to the end of the image: 0x1a6760 indexes a `.data` table with a 16-bit argument, and an out-of-range index wrote into DOLBY behind `.data`, which leaked into the original's run.

A case whose recompiled run faults now draws new random inputs, up to ten times the requested count per function. `recomp_diff_run.py` lists the functions where every case faulted (`UNCOMPARED`, with the last fault) on stderr and counts them.

Three cases per function, same build, before and after the redraws: functions never compared 1,457 → 693, cases compared 6,087 → 9,738. More cases also reach long loops: functions stopped by the 3 s watchdog rose from 1 to 20, and they are not in the never-compared count, so the gap is 693 + 20 functions. The 693: 393 fault near address 0 (unverified: probably globals still null in a freshly loaded image), 300 at random addresses (pointer chains through random data).

The seven findings of that run, all explained:
- 0x161514, 0x18cce0 (calls 0x161514), 0x188fe0, 0x263d30, 0x263e2e, 0x26400a fault only in the original: they use aligned SSE memory operations (`movaps`, `movntps`) and the random pointers are only 4-byte aligned. The translation does not check alignment. Input artefact.
- 0x196f60 (camera set-up with `fpatan`, `fptan`, `fsin`): with an argument of 3.4e31, `atan` yields pi/2 and `tan` of it is -2^65 (0xe0000000) natively against 1.633e16 (0x5a6814b4), which is tan(pi/2) in binary64. The x87 computes transcendentals with a 64-bit significand whatever the precision control; the translation uses doubles. Known precision limit at an ill-conditioned input, not a translation error. Re-computed on 2026-12-17: `fpatan` then `fptan` of 3.4e31 with control word 0x37f gives (the test runs at 0x27f and got the same value; precision control does not apply to these instructions) -3.6893488147419103e19 (-2^65, float 0xe0000000), `tan(atan(3.4e31))` in binary64 gives 1.633e16 (float 0x5a6814b4), the two values of the finding.

Cases skipped because the recompiled code faulted are not checked at all: a translation error that makes the recompiled code fault where the original would not stays invisible to this test.

### Aligned pointers and pointer-heavy redraws (2026-12-17)

- Random pointers into scratch are now 16-byte aligned, which removes the six aligned-SSE artefacts above. With only that change: 680 functions never compared, 9,818 cases compared.
- A function where no case got through after the normal redraws gets as many again, drawn pointer-heavy: four in five values are scratch pointers, the rest small integers. Many near-null faults came from a small integer as one link of a pointer chain (0x11090 faulted at address 6: an argument of 2 plus 4). The round also doubles the number of draws, so the gain cannot be split between more pointers and more tries. Near-null faults fell from 394 to 162 there. Globals still null account for others: the third round below cut them from 162 to 89. Never compared 680 → 272 (162 near address 0, 110 at random addresses, 18 of them just past the end of scratch), cases compared 10,422, and 26 functions stopped by the watchdog. All 26 also hang when run alone, so no earlier function causes them; 16 are in XGRPH (0x263b60-0x26591b). Three were read: 0x263b60 (swizzle mask loop) doubles `edx` until it exceeds the mask, which never happens for a random mask of 2^31 or more, because `edx` shifts out to 0. 0x22b860 and its caller 0x21430 walk an index chain at 0x2fc2dc/0x2fc2e8 that ends at -1. In the freshly loaded `.bss` every link is 0, so entry 0 points to itself. Both would loop in the original too. The other 23 were not read. Of them, 14 XGRPH functions (0x26428e-0x2651d5) call 0x263b60 or its twin 0x263b89, which runs the same loop on `[ecx+0x10]`. That they hang there was not checked.
- When the original faults, the harness now names where: a vectored handler prints `native fault <code> at <eip> addr <address>`, and the runner adds it to the `FAULT` line. An unhandled-exception filter was tried first, but after the original of 0x137850 runs on random input, Windows no longer calls it. The cause was not found; the TEB is unchanged.
- The runner lists the hanging functions on stderr next to the never-compared ones.

Findings of three runs of the same build:
- 0x196f60: the tan(pi/2) precision limit above.
- 0x15320d is not a real entry point. It is the tail of 0x153200 after its `cmp`, its `pop ebx` takes the `ebx` that 0x153200 pushed, and nothing in the translated code enters it directly. Called alone, `ret 0xc` returns to an argument, and the original executes scratch (`native fault c0000005 at 30011bf0`), while the C function returns to its caller. Harness artefact. Since then it is tested like 0x21e500, with a 4-byte frame slot for that `ebx` and valid pointers in ECX, EAX and the source argument. 20 cases matched. Only its ZF=0 path is covered: the native call enters with ZF clear, and the translation starts with `zf = 0`.
- 0x9a460 (one run in three): `[esi+8]` is incremented with `esi` built from random values. When it lands in host memory outside the restored ranges, the recompiled run's increment is still there when the original reads it (eax 0x6f vs 0x6e). It depends on the process layout and does not show when run alone.

Originals on random input also write into host memory that the harness does not restore (0x9a460, 0x137850). This is one more source of run-to-run differences, besides the three layout-dependent functions above. Cases compared in the three runs: 10,415, 10,421 and 10,422; never compared: 272 each time.

### Fault check (2026-12-17)

Cases where the recompiled code faults used to be skipped unchecked. Now the original runs on the same input as well. When it returns, that is a finding: `recompiled code faulted (code, addr), the original returned`. A fault in the original cannot be caught by `__try`, because the guest stack lies above the frames that would catch it, and Windows refuses that unwind (`0xc0000029`). So the vectored handler moves the original to a stub in `native_call` instead, which restores the host stack and registers. A hang there counts as a loop on random input.

- Positive control (temporary change, not kept): with the recompiled result forced to "faulted" on 0x9a460, the check reported the original returning in 6 of 62 draws, about the rate at which that function runs through normally.
- Full runs: no translation finding. One artefact, now excluded: 0x9a4b0 touched a guard page of a host thread's stack (`0x80000001`). The page loses its guard on that first touch, so the original then passes. Faults with that code are not checked.
- Not covered: a fault the original handles with its own SEH counts as a fault, so such a case is not reported.

Final run: 10,425 cases compared, 61,929 skipped and checked, 272 never compared, 26 loops; findings 0x196f60 and 0x15320d, both explained above. `recomp-test.cmd` still passes.

### Random globals and read-only code (2026-12-17)

- A function that still has no case through after the pointer-heavy round gets a third round. There, every zero word of `.data` (0x2bdfc0-0x30925c), mostly globals the game sets at run time, also gets a random value. Never compared 272 → 124.
- That round found an artefact: the original of 0x139e00 executed garbage at 0x2bdfc0. Its callee 0x139870 zeroes `[ecx+0x28]` times 16 bytes at `[ecx+4]`, with both random. The recompiled run overwrote code, and the per-case restore does not cover `.text`, so the original ran the damaged code. `.text` and `.rdata` are now read-only during runs, as the XBE flags them (whole pages inside the sections). A write there faults in both, and 0x139e00 compares.
- The writable library sections D3D, XGRPH, DSOUND and XPP (the pages 0x250000-0x278000 between read-only `.text` and `.rdata`) hold globals. The translated code writes 345 fixed addresses there, for example the D3D state from 0x261140. Like `.data`, they are now restored per case and compared (`library section data differs at <address>`). A temporary flipped byte at 0x261140 was reported. No new finding.
- Final runs, before and after adding the library sections: 10,645 and 10,653 cases compared, 128 never compared (about 90 near address 0, the rest elsewhere), 27 loops, findings 0x196f60 and 0x15320d. A repeat of each gave the same findings and the same never-compared and looping functions, with 10,644 and 10,652 cases compared (the first repeat with a 20,000-character environment). With 0x15320d set up, the only finding left is 0x196f60 (10,652 compared, same never-compared and looping functions). All 27 loops are in the recompiled code. None is in a fault check: there, an original that runs on where the recompiled code faulted would be a divergence, not a loop.

### Thread precision (2026-12-17)

- The translation rounds every x87 result to binary64, that is 53 bits. The main thread matches: `_cinit` (0x15cb52) calls `_fpmath` (0x239988), which calls `_controlfp(_PC_53, _MCW_PC)` through 0x23cea5. Every `fldcw` in the XBE is in LIBCMT.
- Other threads start with the Xbox kernel's control word, which is not in the XBE. A temporary hook in the runtime's x87 helpers logged which thread computes where. The run went from boot through a whole match to its end screen. Only the timer thread (0x244404) and the sound mixer (0x175050) did x87 arithmetic. Precision control affects only add, subtract, multiply, divide (including their integer and reversed forms) and square root, and every translated one of those goes through these helpers.
- At those sites 64 instead of 53 bits could change at most the last bit of a float. In two sound path methods (0x22212b, 0x223042), a tick count converted to milliseconds could also truncate 1 ms apart. The other operations there are exact at either precision. This covers the code that run reached. Both threads get much of their code through function pointers. One sound path method the run did not reach, 0x2227e4, scales seven integers by a computed ratio, and those could also differ by 1.

This work used AI assistance (Claude) and was checked locally against the original binary.

## Milestones
1. One leaf function (`hash_djb2` 0x229010) translates, compiles and matches the original on test inputs. Done.
2. All functions translate, compile and link; missing pieces become logged stubs. Done, see Status.
3. Host runtime runs the entry point until the first unimplemented shim call. Done: see the status below.

## Status (2026-12-09)
- 11,350 functions translated (11,109 from the symbol lists plus targets found while decoding), 703,697 instructions; 48 `host_trap` sites (privileged instructions, `int3` padding, one `paddb` form). The C compiles with MSVC x86 without warnings and links.
- Differential test, 10 random cases per function: 4,475 self-contained functions, 18,299 cases compared, 25,673 skipped because the random input made the recompiled code fault, 22 functions skipped because they loop forever on random input.
- Findings: 50 functions differ in a result, 36 of them only in bits 0-5 of `eax` after `fnstsw` (x87 exception flags, not modelled yet). The other 14: x87 extremes where the original gives NaN and the translation infinity (0x11a10, 0x159260, 0x26c001), a borderline x87 compare (0x2c110, 0x2c160, likely 80-bit vs double precision), CRT float helpers around 0x23a220-0x23da7c, and memory differences in 0x17e70 and 0x1a6a10. 23 functions fault only in the original code; the ones checked are artefacts of random input (unchecked jump-table index, `movaps` on an unaligned random pointer, Ghidra function starts that are epilogue fragments).
- Milestone 3: with function starts from taken addresses the count is 12,137 functions and 729,357 instructions (73 `host_trap` sites; some are functions reached only from data-like code and never run). `fifastreet.exe` runs the entry point, XAPI start-up (thread, cache partition table, T:/U:/Z: drives, title metadata), the CRT initialisers and the game's `main` up to Direct3D initialisation, which writes the NV2A registers at 0xFD000000. The differential test numbers above are from milestone 2. A re-run on the current build with 3 cases per function (2026-12-11): 4,236 functions, 5,323 cases compared, 7,286 skipped, 8 looping; 31 functions differ, 23 of them only in the x87 exception flags. The other 8 are the x87 and CRT float cases listed above (0x2c160, 0x23be61-0x23da7c), 0x1a6a10 again (its translation matches the five instructions one to one, so the difference is taken to come from the random pointer arguments), and 0x11fae0, a float matrix builder (see the x87 differential test above). 11 functions faulted only in the original code.
- Milestone 4: 13,201 functions and 737,482 instructions (57 `host_trap` sites); the D3D, DSOUND and XPP sections run through the host layers (`runtime.md`). `fifastreet.exe` gets through Direct3D, sound and input set-up and the game's data loading into its frame loop (`Clear`, draws, `Swap` every frame).
- The test found and fixed three translation errors: `fxch` swapped the wrong register, `fsin`/`fcos`/`fptan`/`fsincos` must leave |x| >= 2^63 unchanged and set C2, and `fscale` overflowed its exponent.

## Known limits
- x87 status bits 0-5 accumulate across operations. Scalar arithmetic, square root and float stores isolate MXCSR and use the guest rounding direction. Float loads detect denormals before widening. The translation still has binary64 range and precision limits. Transcendental flags, unmasked exceptions and full C1 rounding behavior are incomplete. The tests supply the live x87 operands needed at 0x23be61 and 0x23c8f4. The exception helper at 0x23da7c exercises all 64 request masks. The precision flag checks at 0x23d1b2 and 0x240de5 are behind a check that the precision exception is unmasked. Both test settings and the runtime's initial guest control word (`0x037f`) mask it.
- x87 values are doubles, not 80-bit; precision control in the FCW is ignored.
- `call_guest` only finds function starts; a computed jump into the middle of a function is logged (and stops `fifastreet.exe`, where it would corrupt the stack).
- SEH via `FS:[0]` is translated as plain memory accesses; exception dispatch itself is a later runtime task.
