/* Host input layer for the statically linked XAPI input library (XPP section, docs/runtime.md).
   On the Xbox, XInitDevices starts the library's own USB stack (OHCI host controller, hub, XID and
   memory-unit drivers) and the XInput calls talk to it. The PC has none of that hardware, so the
   game-facing XInput entry points run here on Windows XInput instead. Structure layouts are the XDK's,
   checked against the game's callers (pad_ctor 0x158ea0, pad_poll 0x157f40, pad_update_rumble 0x157a80). */
#include "kernel.h"
#include <windows.h>
#include <xinput.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ARG(n) RD32(c->esp + 4 + 4 * (n))
#define GAMEPAD_TYPE 0x0026f314u /* XDEVICE_TYPE_GAMEPAD: {current, changed, previous} port bitmasks */
#define ERROR_IO_PENDING_ 997u

/* The keyboard plays pad 0 while no controller is in port 0 (host mapping, not from the original):
   WASD left stick, arrow keys d-pad, IJKL right stick, Space A, E B, Q X, R Y, C Black, Z White,
   Left Shift left trigger, Left Alt right trigger (named alike on German keyboards, where Ctrl is Strg), Enter START, Escape BACK, F and V the stick clicks.
   Keys count only while the game window has the focus. */
static void keyboard(XINPUT_STATE *s)
{
    static XINPUT_GAMEPAD last;
    static DWORD packet;
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    memset(s, 0, sizeof *s);
    if (pid == GetCurrentProcessId()) {
        static const struct { int vk; WORD bit; } keys[] = {
            {VK_UP, XINPUT_GAMEPAD_DPAD_UP}, {VK_DOWN, XINPUT_GAMEPAD_DPAD_DOWN}, {VK_LEFT, XINPUT_GAMEPAD_DPAD_LEFT},
            {VK_RIGHT, XINPUT_GAMEPAD_DPAD_RIGHT}, {VK_RETURN, XINPUT_GAMEPAD_START}, {VK_ESCAPE, XINPUT_GAMEPAD_BACK},
            {'F', XINPUT_GAMEPAD_LEFT_THUMB}, {'V', XINPUT_GAMEPAD_RIGHT_THUMB}, {'Z', XINPUT_GAMEPAD_LEFT_SHOULDER},
            {'C', XINPUT_GAMEPAD_RIGHT_SHOULDER}, {VK_SPACE, XINPUT_GAMEPAD_A}, {'E', XINPUT_GAMEPAD_B},
            {'Q', XINPUT_GAMEPAD_X}, {'R', XINPUT_GAMEPAD_Y}};
        for (unsigned k = 0; k < sizeof keys / sizeof *keys; k++)
            if (GetAsyncKeyState(keys[k].vk) & 0x8000) s->Gamepad.wButtons |= keys[k].bit;
#define AXIS(neg, pos) (SHORT)((GetAsyncKeyState(pos) & 0x8000 ? 32767 : 0) - (GetAsyncKeyState(neg) & 0x8000 ? 32767 : 0))
        s->Gamepad.sThumbLX = AXIS('A', 'D'); s->Gamepad.sThumbLY = AXIS('S', 'W');
        s->Gamepad.sThumbRX = AXIS('J', 'L'); s->Gamepad.sThumbRY = AXIS('K', 'I');
#undef AXIS
        s->Gamepad.bLeftTrigger = GetAsyncKeyState(VK_LSHIFT) & 0x8000 ? 255 : 0;
        s->Gamepad.bRightTrigger = GetAsyncKeyState(VK_LMENU) & 0x8000 ? 255 : 0;
    }
    if (memcmp(&last, &s->Gamepad, sizeof last)) { last = s->Gamepad; packet++; }
    s->dwPacketNumber = packet;
}

/* FS_PAD=ms:buttons,... (buttons in hex, Windows XINPUT_GAMEPAD bits): a scripted pad 0 for test runs
   without a controller; from ms after the first poll it holds those buttons until the next entry */
static DWORD pad_get(DWORD i, XINPUT_STATE *s)
{
    static const char *script = (const char *)1;
    static ULONGLONG start, checked;
    static int controller0;
    if (script == (const char *)1) script = getenv("FS_PAD");
    if (i) return XInputGetState(i, s);
    if (!script) {
        ULONGLONG now = GetTickCount64(); /* XInputGetState on an empty port is slow: look for a controller once a second */
        if (!checked || now - checked >= 1000) { checked = now; controller0 = XInputGetState(0, s) == ERROR_SUCCESS; }
        if (controller0 && XInputGetState(0, s) == ERROR_SUCCESS) return ERROR_SUCCESS;
        controller0 = 0;
        keyboard(s);
        return ERROR_SUCCESS;
    }
    if (!start) start = GetTickCount64();
    ULONGLONG now = GetTickCount64() - start;
    unsigned long long at;
    unsigned buttons = 0, b;
    int n;
    for (const char *p = script; sscanf(p, "%llu:%x%n", &at, &b, &n) == 2 && at <= now; p += n + (p[n] == ',')) buttons = b;
    memset(s, 0, sizeof *s);
    s->dwPacketNumber = (DWORD)(now / 16);
    s->Gamepad.wButtons = (WORD)buttons;
    return ERROR_SUCCESS;
}

static uint32_t cached_pads;
static uint32_t connected_pads(void)
{
    static ULONGLONG last;
    ULONGLONG now = GetTickCount64();
    if (last && now - last < 1000) return cached_pads; /* XInputGetState on an empty slot is slow */
    last = now;
    cached_pads = 0;
    for (DWORD i = 0; i < 4; i++) {
        XINPUT_STATE s;
        if (pad_get(i, &s) == ERROR_SUCCESS) cached_pads |= 1u << i;
    }
    return cached_pads;
}

/* XPP latches changes at +4 until XGetDevices or XGetDeviceChanges consumes them.
   A removal followed by insertion before the next query must still be visible. */
static uint32_t pad_handles[4], open_pads, removed_pads;
static void update_pads(uint32_t mask)
{
    uint32_t changed = RD32(GAMEPAD_TYPE) ^ mask;
    removed_pads |= open_pads & changed & ~mask;
    WR32(GAMEPAD_TYPE + 4, RD32(GAMEPAD_TYPE + 4) | changed);
    WR32(GAMEPAD_TYPE, mask);
}
void xpp_refresh_devices(void) { update_pads(connected_pads()); }

/* XInitDevices(count, types): starts the USB stack. Host: nothing to start */
void xpp_init_devices(struct cpu *c) { (void)c; xpp_refresh_devices(); WR32(GAMEPAD_TYPE + 8, 0); }

/* One open per device (0x271671). Keep the XID packet and report in guest memory.
   Windows supplies reports directly, so the USB transfer machinery stays on the host. */
static unsigned pad_port(uint32_t handle)
{
    for (unsigned i = 0; i < 4; i++)
        if ((open_pads & (1u << i)) && pad_handles[i] == handle) return i;
    return 4;
}

void xpp_input_open(struct cpu *c)
{
    uint32_t port = ARG(1);
    xpp_refresh_devices();
    DWORD error = 0;
    if (ARG(0) != GAMEPAD_TYPE) error = ERROR_INVALID_PARAMETER;
    else if (port >= 4 || ARG(2) == 1 || !(RD32(GAMEPAD_TYPE) & (1u << port))) error = ERROR_DEVICE_NOT_CONNECTED;
    else if (open_pads & (1u << port)) error = ERROR_SHARING_VIOLATION;
    if (error) {
        c->esp -= 8;
        WR32(c->esp, 0); WR32(c->esp + 4, error);
        call_guest(c, 0x15b3c7); /* SetLastError in the guest TLS */
        c->eax = 0;
        return;
    }
    if (!pad_handles[port]) pad_handles[port] = kalloc(0xab);
    else memset(g_mem + pad_handles[port], 0, 0xab);
    open_pads |= 1u << port;
    removed_pads &= ~(1u << port);
    c->eax = pad_handles[port];
}

void xpp_input_close(struct cpu *c)
{
    unsigned port = pad_port(ARG(0));
    if (port < 4) open_pads &= ~(1u << port);
}

static int live_pad(unsigned port) { return port < 4 && !(removed_pads & (1u << port)); }
static int read_pad(unsigned port, XINPUT_STATE *s)
{
    if (!live_pad(port)) return 0;
    if (pad_get(port, s) == ERROR_SUCCESS) return 1;
    /* Polling an open device can notice removal before the next device scan. */
    cached_pads &= ~(1u << port);
    update_pads(cached_pads);
    return 0;
}

/* XInputGetCapabilities(h, caps): XDK XINPUT_CAPABILITIES is packed: SubType 0, Reserved 1, In.Gamepad 3
   (0x12 bytes), Out.Rumble 0x15 (left, right motor); pad_ctor reads +0x15/+0x17 for rumble support */
void xpp_input_get_capabilities(struct cpu *c)
{
    if (!live_pad(pad_port(ARG(0)))) { c->eax = ERROR_DEVICE_NOT_CONNECTED; return; }
    uint32_t caps = ARG(1);
    for (uint32_t i = 0; i < 0x19; i++) WR8(caps + i, 0);
    WR8(caps, 1);                                           /* XINPUT_DEVSUBTYPE_GC_GAMEPAD */
    WR16(caps + 3, 0x00ff);                                 /* the eight digital buttons */
    for (uint32_t i = 0; i < 8; i++) WR8(caps + 5 + i, 0xff);
    for (uint32_t i = 0; i < 4; i++) WR16(caps + 0xd + 2 * i, 0xffff);
    WR16(caps + 0x15, 0xffff); WR16(caps + 0x17, 0xffff);
    c->eax = 0;
}

/* XInputGetState(h, state): XINPUT_STATE {packet 0, wButtons 4, bAnalogButtons[8] 6 (A, B, X, Y, Black,
   White, LT, RT), sThumbLX/LY/RX/RY 0xe}. The low eight button bits match Windows XInput. The analog face
   buttons are digital on a PC pad (0 or 255). Black and White have no PC button; they sit on the right and
   left shoulder (host mapping, not from the original) */
void xpp_input_get_state(struct cpu *c)
{
    uint32_t h = ARG(0), st = ARG(1);
    unsigned port = pad_port(h);
    XINPUT_STATE s;
    if (!read_pad(port, &s)) { c->eax = ERROR_DEVICE_NOT_CONNECTED; return; }
    WORD b = s.Gamepad.wButtons;
    WR32(h + 8, s.dwPacketNumber);
    uint32_t report = h + 0x14;
    WR16(report, b & 0xff);
    WORD bits[6] = {XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y,
                    XINPUT_GAMEPAD_RIGHT_SHOULDER, XINPUT_GAMEPAD_LEFT_SHOULDER};
    for (int i = 0; i < 6; i++) WR8(report + 2 + i, b & bits[i] ? 0xff : 0);
    WR8(report + 8, s.Gamepad.bLeftTrigger);
    WR8(report + 9, s.Gamepad.bRightTrigger);
    WR16(report + 10, (uint16_t)s.Gamepad.sThumbLX);
    WR16(report + 12, (uint16_t)s.Gamepad.sThumbLY);
    WR16(report + 14, (uint16_t)s.Gamepad.sThumbRX);
    WR16(report + 16, (uint16_t)s.Gamepad.sThumbRY);
    WR32(st, RD32(h + 8));
    memcpy(g_mem + st + 4, g_mem + report, 18);
    c->eax = ERROR_SUCCESS;
}

/* XInputSetState(h, feedback): XINPUT_FEEDBACK {dwStatus 0, hEvent 4, ..., Rumble 0x42 (left, right)}.
   The Xbox sends it asynchronously (returns ERROR_IO_PENDING, dwStatus pending until done; the game skips
   a new send while dwStatus is 997). Windows sets the motors at once, so the request is done on return. */
void xpp_input_set_state(struct cpu *c)
{
    unsigned port = pad_port(ARG(0));
    uint32_t fb = ARG(1);
    XINPUT_STATE s;
    if (!read_pad(port, &s)) { c->eax = ERROR_DEVICE_NOT_CONNECTED; return; }
    XINPUT_VIBRATION v = {RD16(fb + 0x42), RD16(fb + 0x44)};
    if (port || !getenv("FS_PAD")) XInputSetState(port, &v);
    WR32(fb, ERROR_SUCCESS);
    c->eax = ERROR_IO_PENDING_;
}
