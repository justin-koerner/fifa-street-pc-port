/* Exercise the mixer offline, without opening a device or starting a guest thread. */
#include <assert.h>
#include "../src/runtime/sound.c"

const struct guest_func g_funcs[] = {{0}};
const unsigned g_nfuncs = 0;
uint32_t mem_alloc(uint32_t size, uint32_t align) { abort(); }

int main(void)
{
    static uint8_t memory[1024];
    int16_t out[BLOCK * BINS];
    struct cpu c = {0};
    struct buf *b = &bufs[0];
    g_mem = memory;
    InitializeCriticalSection(&lock);
    nbufs = 1;
    b->ch = 1;
    b->format_rate = RATE / 2;
    b->gain[0] = 1;
    WR32(4, 32); /* buffer object with index 0 */
    WR32(8, 128);
    WR32(12, 8);
    ds_set_buffer_data(&c);
    WR16(128, 100); WR16(130, 200); WR16(132, 400); WR16(134, 800);
    WR32(8, RATE);
    ds_set_frequency(&c);
    assert(b->step == 1);
    WR32(8, 0);
    ds_set_frequency(&c);
    assert(b->step == 0.5);

    /* Intro, then repeat samples 1 and 2, including the fractional seam. */
    WR32(8, 2); WR32(12, 4);
    ds_set_loop_region(&c);
    assert(!c.eax);
    b->flags = PLAYING | LOOPING;
    mix(out);
    assert(out[0] == 100 && out[BINS] == 150);
    const int loop[] = {200, 300, 400, 300};
    for (int i = 2; i < BLOCK; i++) assert(out[i * BINS] == loop[(i - 2) % 4]);
    mix(out);
    assert(out[0] == 400 && out[BINS] == 300);
    b->flags = PLAYING;
    b->pos = 0;
    mix(out);
    assert(out[6 * BINS] == 800 && out[7 * BINS] == 400 && out[8 * BINS] == 0);
    assert(!b->flags);

    WR32(8, 6); WR32(12, 4);
    ds_set_loop_region(&c);
    assert(c.eax && b->loop_start == 1 && b->loop_end == 3);
    WR32(12, 0);
    ds_set_loop_region(&c);
    assert(!c.eax && b->loop_start == 3 && b->loop_end == 4);
    b->pos = 3;
    b->flags = PLAYING | LOOPING;
    mix(out);
    assert(b->pos == 3 && out[(BLOCK - 1) * BINS] == 800);

    b->adpcm = 1; b->spb = 64;
    WR32(8, 128); WR32(12, 72);
    ds_set_buffer_data(&c);
    assert(!b->loop_end && !b->loop_start);
    /* Two constant ADPCM blocks. The last half-step wraps to the first block. */
    memset(memory + 128, 0, 72);
    WR16(128, 100); WR16(164, 500);
    b->flags = PLAYING | LOOPING;
    mix(out);
    assert(out[127 * BINS] == 300 && out[255 * BINS] == 300 && out[256 * BINS] == 100);
    /* A loop can exclude the last block of the allocation. */
    WR32(8, 0); WR32(12, 36);
    ds_set_loop_region(&c);
    b->pos = 0;
    mix(out);
    for (int i = 0; i < BLOCK; i++) assert(out[i * BINS] == 100);
    WR32(8, 36); WR32(12, 0);
    ds_set_loop_region(&c);
    assert(!c.eax && b->loop_start == 64 && b->loop_end == 128);
    DeleteCriticalSection(&lock);
    puts("sound: frequency reset, PCM loop and ADPCM boundaries ok");
    return 0;
}
