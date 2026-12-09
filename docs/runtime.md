# Host runtime: loader and kernel shim

The recompiled game code (see [recompiler.md](recompiler.md)) needs what the Xbox gave it: its
image in memory, a kernel behind the import thunks, threads with the Xbox `fs` layout, and files
on a disc. `src/runtime/main.c` and `src/runtime/kernel.c` provide that on Windows.

```
fifastreet.exe <default.xbe> <extracted disc dir> [data dir, default .\xbox-data]
```

Set `XBOX_TRACE=1` to log every kernel call, file open and symbolic link to stderr.

## Loader (main.c)

- Guest memory is one 192 MiB host block (`g_mem`); guest address `a` is `g_mem + a`.
- The XBE header (`0x108` bytes from 0x10000) and every section are copied to their virtual
  addresses, as the Xbox loader does. The entry point and the kernel thunk table address are
  stored XOR-ed with the retail keys (`0xA8FC57AB`, `0x5B6D40B6`).
- Each thunk entry `0x80000000 | ordinal` is replaced by `kernel_thunk_value`: data exports get
  the guest address of a host-made object, function imports keep the ordinal. A recompiled
  `call [thunk]` reaches `call_guest` with that value, which hands ordinals to `kernel_call`.
- A host crash prints the access address (also as a guest address) and the host call stack; the
  recompiled functions are named `f_<guest address>`, so the stack shows the guest call chain.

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
  or reads a file. The program ends when the last guest thread ends.
- **`fs` layout**, as the game reads it: `fs:[0]` exception list, `fs:[4]` stack base,
  `fs:[0x20]` PRCB (= KPCR + 0x28, whose first field is the current thread), `fs:[0x24]` IRQL,
  `fs:[0x28]` current KTHREAD. The thread-local storage block sits directly below the stack base
  (`KTHREAD + 0x28` points at it); the game indexes it with a negative TLS index relative to
  `fs:[4]`.
- **Memory.** `NtAllocateVirtualMemory`, `MmAllocateContiguousMemory(Ex)` and
  `ExAllocatePoolWithTag` take pages from the allocator; guest addresses double as physical
  addresses.
- **Objects.** Events and mutants are host events and mutexes behind a handle table. Dispatcher
  objects the game initialises itself (a `KEVENT` passed to `KeWaitForSingleObject`) get a host
  event on first use, keyed by their address.
- **Files.** `\Device\CdRom0` is the extracted disc directory; `\Device\Harddisk0\PartitionN` is
  `<data dir>\partitionN`. Drive letters (`\??\D:` and so on) resolve through the symbolic links
  the game creates with `IoCreateSymbolicLink`; XAPI `CreateFile` passes names like `t:\x` with
  the root directory handle `-3`, the `\??` directory. `Partition0` is the raw disk: the file
  `<data dir>\disk0.bin` holds its 512 KiB config area, where XAPI keeps the cache partition table
  (sector 4, magic 0x97315286). Volume queries report FATX geometry (16 KiB clusters), which XAPI
  checks before it mounts a partition.
- **Timers and DPCs.** `KeSetTimer(Ex)` arms a host thread-pool timer; when it fires, the timer is
  signalled and its DPC routine runs in a separate guest context at DISPATCH_LEVEL under the global
  lock. `KeInsertQueueDpc` queues the routine the same way.
- **Settings.** `ExQueryNonVolatileSetting` answers language English, AV region PAL and game
  region "rest of world" (the PAL disc). `XboxKrnlVersion` reports 1.0.5838.1.

## Host-provided guest functions

A few game functions program Xbox hardware directly (GDT, PCI, GPU registers). The recompiler
leaves their bodies out (`HOST_FUNCS` in `tools/recomp.py`) and `runtime.c` defines them:

| Function | Original behaviour | Host |
|---|---|---|
| 0x15cbd3 | XAPI init: maps the kernel INIT section (found through the kernel PE header at 0x80010000) into GDT entry 1, saves the old entry at 0x308eb8 | `ret`; the restore path at 0x160664 skips while the saved entry is 0 |
| 0x160cdd | XAPI FATX format, `BOOL (ANSI_STRING *volume, ULONG cluster_size)`: writes superblock, FAT and root directory through the raw volume | empties the partition's host directory, returns TRUE |

## Status

See the milestone list in [recompiler.md](recompiler.md).
