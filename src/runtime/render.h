/* Render abstraction layer: what the D3D8 host layer (d3d.c) needs from a PC graphics API.
   The backend (render_d3d11.c first) owns the window and the swap chain; colors are D3DCOLOR (A8R8G8B8). */
#pragma once
#include <stdint.h>

int render_init(unsigned width, unsigned height); /* opens the window; 0 on failure */
void render_clear(int target, uint32_t color, int zbuffer, float z, int stencil, unsigned stencil_value);
void render_present(void);
