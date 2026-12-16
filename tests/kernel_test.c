/* Exercise private runtime state without booting a game or requiring a controller. */
#include <assert.h>
#include "../src/runtime/kernel.c"
#include <xinput.h>

static int second_pad;
static DWORD test_pad_get(DWORD port, XINPUT_STATE *state)
{
    memset(state, 0, sizeof *state);
    return port == 1 && second_pad ? ERROR_SUCCESS : ERROR_DEVICE_NOT_CONNECTED;
}
#define XInputGetState test_pad_get
#include "../src/runtime/input.c"

uint8_t *g_mem;
void (*g_kernel)(struct cpu *, uint32_t);
static uint32_t last_error;
void call_guest(struct cpu *c, uint32_t target)
{
    assert(target == 0x15b3c7); /* SetLastError */
    last_error = ARG(0);
    c->esp += 8;
}

static void test_pool(void)
{
    struct cpu c = {0};
    WR32(4, 17);
    uint32_t a = (uint32_t)k_ExAllocatePoolWithTag(&c);
    uint32_t b = (uint32_t)k_ExAllocatePoolWithTag(&c);
    assert(a && a != b && (a >> 12) == (b >> 12));
    WR32(a, 123); WR32(b, 456);
    WR32(4, a);
    assert(k_ExQueryPoolBlockSize(&c) == 32);
    k_ExFreePool(&c);
    assert(k_ExFreePool(&c) == STATUS_INVALID_PARAMETER);
    WR32(4, 4096);
    uint32_t large = (uint32_t)k_ExAllocatePoolWithTag(&c);
    assert(large && RD32(b) == 456);
    WR32(4, 32);
    assert(k_ExAllocatePoolWithTag(&c) == a && !RD32(a));
    for (unsigned i = 0; i < 3; i++) {
        WR32(4, i == 0 ? b : i == 1 ? a : large);
        assert(k_ExQueryPoolBlockSize(&c) == (i == 2 ? 4096 : 32));
        k_ExFreePool(&c);
    }
    WR32(4, 4080);
    a = (uint32_t)k_ExAllocatePoolWithTag(&c);
    b = (uint32_t)k_ExAllocatePoolWithTag(&c);
    assert(a == HEAP_BASE + 16 && b == a + 4096);
    WR32(4, a); k_ExFreePool(&c);
    WR32(4, b); k_ExFreePool(&c);
    assert(!page_used[0] && !page_used[1]);
    WR32(4, UINT32_MAX);
    assert(!k_ExAllocatePoolWithTag(&c));
}

static uint32_t order[4];
static unsigned count;
static DWORD WINAPI contender(void *arg)
{
    self = arg;
    gil_enter();
    order[count++] = current_kthread();
    gil_leave();
    return 0;
}

static void test_scheduler(void)
{
    count = 0;
    struct gthread owner = {0}, t[3] = {0};
    HANDLE workers[4];
    owner.kthread = kalloc(0x200);
    owner.kpcr = kalloc(0x300);
    self = &owner;
    gil_enter();
    for (int i = 0; i < 4; i++) {
        if (i < 3) t[i].kthread = kalloc(0x200);
        workers[i] = CreateThread(NULL, 0, contender, i < 3 ? &t[i] : NULL, 0, NULL);
        assert(workers[i]);
        ULONGLONG deadline = GetTickCount64() + 3000;
        while (g_gil_waiting != i + 1) {
            assert(GetTickCount64() < deadline);
            SwitchToThread();
        }
        if (!i) assert(!gil_release(1)); /* equal priority waits for a full slice */
    }
    /* Reprioritize already queued threads. Equal priorities retain FIFO order. */
    for (int i = 0; i < 3; i++) {
        WR32(4, t[i].kthread); WR32(8, i ? 2 : -1);
        assert(k_KeSetBasePriorityThread(&owner.c) == 0);
        assert(k_KeQueryBasePriorityThread(&owner.c) == RD32(8));
    }
    WR8(owner.kpcr + 0x24, 2);
    for (int i = 0; i < 64; i++) kernel_preempt();
    assert(!count);
    WR8(owner.kpcr + 0x24, 0);
    assert(gil_release(1));
    assert(WaitForMultipleObjects(4, workers, TRUE, 3000) == WAIT_OBJECT_0);
    assert(count == 4 && !order[0] && order[1] == t[1].kthread);
    assert(order[2] == t[2].kthread && order[3] == t[0].kthread);
    for (int i = 0; i < 4; i++) CloseHandle(workers[i]);
    assert(!g_gil_waiting && !gil_busy);
    self = NULL;
}

static void test_input(void)
{
    struct cpu c = {0};
    c.esp = 256;
    _putenv_s("FS_PAD", "0:1000");
    xpp_init_devices(&c);
    uint32_t mask = RD32(GAMEPAD_TYPE);
    assert(mask & 1);
    WR32(260, GAMEPAD_TYPE); WR32(264, 0); WR32(268, 0);
    xpp_input_open(&c);
    uint32_t h = c.eax;
    assert(h >= KERNEL_AREA && h < KERNEL_AREA_END);
    xpp_input_open(&c);
    assert(!c.eax && last_error == ERROR_SHARING_VIOLATION && c.esp == 256);
    WR32(260, h); WR32(264, 512);
    xpp_input_get_state(&c);
    assert(!c.eax && RD8(518) == 255);
    WR32(GAMEPAD_TYPE + 4, 0);
    update_pads(mask & ~1u);
    update_pads(mask);
    assert(RD32(GAMEPAD_TYPE + 4) == 1);
    xpp_input_get_state(&c);
    assert(c.eax == ERROR_DEVICE_NOT_CONNECTED);
    xpp_input_close(&c);
    WR32(260, GAMEPAD_TYPE); WR32(264, 0);
    xpp_input_open(&c);
    assert(c.eax == h);
    WR32(260, h); WR32(264, 512);
    xpp_input_get_capabilities(&c);
    assert(!c.eax && RD8(512) == 1);
    xpp_input_close(&c);
    xpp_input_get_capabilities(&c);
    assert(c.eax == ERROR_DEVICE_NOT_CONNECTED);
    xpp_input_get_state(&c);
    assert(c.eax == ERROR_DEVICE_NOT_CONNECTED);
    xpp_input_set_state(&c);
    assert(c.eax == ERROR_DEVICE_NOT_CONNECTED);

    /* A direct read can detect unplugging before the one-second device scan. */
    second_pad = 1;
    cached_pads = 3;
    WR32(260, GAMEPAD_TYPE); WR32(264, 1);
    xpp_input_open(&c);
    assert(c.eax && c.eax != h);
    WR32(260, c.eax); WR32(264, 512);
    xpp_input_get_state(&c);
    assert(!c.eax);
    second_pad = 0;
    xpp_input_get_state(&c);
    assert(c.eax == ERROR_DEVICE_NOT_CONNECTED && !(RD32(GAMEPAD_TYPE) & 2));
    xpp_input_close(&c);
}

int main(void)
{
    g_mem = calloc(1, GUEST_MEM_SIZE);
    assert(g_mem);
    test_pool();
    for (int i = 0; i < 100; i++) test_scheduler();
    test_input();
    free(g_mem);
    puts("kernel: pool reuse, priority handoff and controller lifecycle ok");
    return 0;
}
