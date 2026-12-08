# Recompiler design (milestone 1)

Goal: translate the x86 code of the user's own `default.xbe` into C at build time. The generated C is never committed; it is produced on the user's machine from their disc.

## Inputs
- `default.xbe` from the user's extracted disc (read at build time only).
- `symbols/functions.tsv`: function start addresses and sizes (addresses only, no code bytes).

## Generated code model
- **Guest memory**: one byte array `g_mem`; a guest address `a` is `g_mem + a`. Loads and stores go through `RD8/16/32` and `WR8/16/32` (`src/runtime/guest.h`). Guest pointers stay 32-bit values, so the same code works in 32- and 64-bit hosts.
- **CPU state**: `struct cpu` holds the eight general registers and the flags. Each generated function `void f_XXXXXXXX(struct cpu *c)` copies the registers it uses into C locals, works on locals and writes them back before returning or calling. The C compiler removes flag computations nobody reads.
- **Stack**: lives in guest memory, `esp` is a guest address, so the original stack layout (arguments at `[esp+4]`, saved registers) is kept exactly. A direct `call` pushes a return-address placeholder, calls the C function, and the callee's `ret n` pops it plus `n` bytes.
- **Control flow**: one C label per instruction that is a jump target; `jcc` becomes `if (cond) goto L_<addr>`.
- **Flags**: computed per instruction into locals (ZF, SF, CF, OF); conditions use the x86 definitions (e.g. `jl` = SF != OF).
- **Unsupported instructions**: the generator stops with the address and mnemonic. Coverage grows instruction by instruction; nothing is guessed.

## Verification
`tests/recomp_test.c` (32-bit build) checks a translated function against the original machine code: the test copies the original bytes of the function from the user's XBE into executable memory and calls them directly (x86 on x86), then calls the generated C with the same inputs in guest memory and compares the results. Only leaf functions without absolute addresses can be run this way; it is a test oracle, not part of the port.

## Milestones
1. One leaf function (`hash_djb2` 0x229010) translates, compiles and matches the original on test inputs.
2. All functions translate and link (missing pieces become logged stubs).
3. Host runtime runs the entry point until the first unimplemented shim call.

## Open (later milestones)
x87 (80-bit temporaries, FNSTSW/SAHF compares), indirect calls and the 224 indirect tail jumps, switch tables, SEH via `FS:[0]`, SSE/MMX.
