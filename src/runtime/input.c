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

static uint32_t connected_pads(void)
{
    static ULONGLONG last;
    static uint32_t mask;
    ULONGLONG now = GetTickCount64();
    if (last && now - last < 1000) return mask; /* XInputGetState on an empty slot is slow; poll once a second */
    last = now;
    mask = 0;
    for (DWORD i = 0; i < 4; i++) {
        XINPUT_STATE s;
        if (pad_get(i, &s) == ERROR_SUCCESS) mask |= 1u << i;
    }
    return mask;
}

/* the original XGetDevices/XGetDeviceChanges (0x270579, 0x27059b) only read the type's bitmasks, which the
   USB stack keeps current on hot-plug; the host keeps the gamepad's current mask instead */
void xpp_refresh_devices(void) { WR32(GAMEPAD_TYPE, connected_pads()); }

/* XInitDevices(count, types): starts the USB stack. Host: nothing to start */
void xpp_init_devices(struct cpu *c) { (void)c; xpp_refresh_devices(); WR32(GAMEPAD_TYPE + 8, 0); }

/* XInputOpen(type, port, slot, polling) -> handle. shortcut: the handle is port + 1, not an XID device
   object; fine while the game only hands it back to these functions */
void xpp_input_open(struct cpu *c)
{
    uint32_t port = ARG(1);
    c->eax = ARG(0) == GAMEPAD_TYPE && port < 4 && (connected_pads() >> port & 1) ? port + 1 : 0;
}

void xpp_input_close(struct cpu *c) { (void)c; }

/* XInputGetCapabilities(h, caps): XDK XINPUT_CAPABILITIES is packed: SubType 0, Reserved 1, In.Gamepad 3
   (0x12 bytes), Out.Rumble 0x15 (left, right motor); pad_ctor reads +0x15/+0x17 for rumble support */
void xpp_input_get_capabilities(struct cpu *c)
{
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
    XINPUT_STATE s;
    if (h < 1 || h > 4 || pad_get(h - 1, &s) != ERROR_SUCCESS) { c->eax = ERROR_DEVICE_NOT_CONNECTED; return; }
    WORD b = s.Gamepad.wButtons;
    WR32(st, s.dwPacketNumber);
    WR16(st + 4, b & 0xff);
    WORD bits[6] = {XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y,
                    XINPUT_GAMEPAD_RIGHT_SHOULDER, XINPUT_GAMEPAD_LEFT_SHOULDER};
    for (int i = 0; i < 6; i++) WR8(st + 6 + i, b & bits[i] ? 0xff : 0);
    WR8(st + 0xc, s.Gamepad.bLeftTrigger);
    WR8(st + 0xd, s.Gamepad.bRightTrigger);
    WR16(st + 0xe, (uint16_t)s.Gamepad.sThumbLX);
    WR16(st + 0x10, (uint16_t)s.Gamepad.sThumbLY);
    WR16(st + 0x12, (uint16_t)s.Gamepad.sThumbRX);
    WR16(st + 0x14, (uint16_t)s.Gamepad.sThumbRY);
    c->eax = ERROR_SUCCESS;
}

/* XInputSetState(h, feedback): XINPUT_FEEDBACK {dwStatus 0, hEvent 4, ..., Rumble 0x42 (left, right)}.
   The Xbox sends it asynchronously (returns ERROR_IO_PENDING, dwStatus pending until done; the game skips
   a new send while dwStatus is 997). Windows sets the motors at once, so the request is done on return. */
void xpp_input_set_state(struct cpu *c)
{
    uint32_t h = ARG(0), fb = ARG(1);
    XINPUT_VIBRATION v = {RD16(fb + 0x42), RD16(fb + 0x44)};
    XINPUT_STATE s;
    if (h < 1 || h > 4 || pad_get(h - 1, &s) != ERROR_SUCCESS) { c->eax = ERROR_DEVICE_NOT_CONNECTED; return; }
    XInputSetState(h - 1, &v); /* the scripted pad has no motors */
    WR32(fb, ERROR_SUCCESS);
    c->eax = ERROR_IO_PENDING_;
}
