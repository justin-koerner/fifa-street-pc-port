/* Guest memory and CPU state used by recompiled code (docs/recompiler.md). */
#pragma once
#include <stdint.h>
#include <string.h>

struct cpu { uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi; };

extern uint8_t *g_mem; /* guest address a lives at g_mem + a */

static inline uint32_t RD32(uint32_t a) { uint32_t v; memcpy(&v, g_mem + a, 4); return v; }
static inline uint32_t RD16(uint32_t a) { uint16_t v; memcpy(&v, g_mem + a, 2); return v; }
static inline uint32_t RD8(uint32_t a) { return g_mem[a]; }
static inline void WR32(uint32_t a, uint32_t v) { memcpy(g_mem + a, &v, 4); }
static inline void WR16(uint32_t a, uint32_t v) { uint16_t w = (uint16_t)v; memcpy(g_mem + a, &w, 2); }
static inline void WR8(uint32_t a, uint32_t v) { g_mem[a] = (uint8_t)v; }

#define LOAD() (eax = c->eax, ecx = c->ecx, edx = c->edx, ebx = c->ebx, esp = c->esp, ebp = c->ebp, esi = c->esi, edi = c->edi)
#define SAVE() (c->eax = eax, c->ecx = ecx, c->edx = edx, c->ebx = ebx, c->esp = esp, c->ebp = ebp, c->esi = esi, c->edi = edi)
