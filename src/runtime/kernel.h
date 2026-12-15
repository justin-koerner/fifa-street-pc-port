/* Xbox kernel (xboxkrnl.exe) shim for recompiled code (docs/runtime.md). */
#pragma once
#include "guest.h"

#define GUEST_MEM_SIZE 0x0c000000u   /* 192 MiB of guest address space */
#define KERNEL_AREA 0x00320000u      /* kernel objects, data exports, thread blocks */
#define KERNEL_AREA_END 0x00400000u
#define HEAP_BASE 0x00400000u        /* NtAllocateVirtualMemory, contiguous memory, pool */

void kernel_init(const char *disc_dir, const char *data_dir);
extern int g_widescreen; /* widescreen setting (fifastreet.ini): the game renders 16:9 */
extern int g_language;   /* XC_LANGUAGE value the game asks for: 1 English, 3 German, 4 French */
void kernel_quit(void); /* end the process once no guest file is open for writing (window closed) */
void kernel_call(struct cpu *c, uint32_t ordinal);  /* stdcall/fastcall entry from call_guest */
uint32_t kernel_thunk_value(uint32_t ordinal);      /* what the loader writes into the thunk table */
uint32_t kalloc(uint32_t size);                     /* zeroed memory in the kernel area */
uint32_t mem_alloc(uint32_t size, uint32_t align);  /* zeroed pages from the heap, 0 when full */
void kernel_boot(uint32_t entry, uint32_t stack_size); /* runs the XBE entry point on the first guest thread; returns when it ends */
void kernel_dpc_call(uint32_t func, uint32_t this_ptr); /* runs a guest thiscall routine in DPC context (host thread, takes the lock) */
void kernel_wait_change(volatile long *v, long seen);  /* the calling guest thread waits until *v != seen, other threads run */
