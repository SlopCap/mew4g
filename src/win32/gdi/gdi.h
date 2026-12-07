#pragma once

#include "core/common.h"
#include "win32/win32.h"

void gdi32_init(void);
u32 gdi_dc_hwnd(u32 hdc);

// Allocate a 32-bpp GDI bitmap handle (used by user32's LoadImage).
u32 gdi_bitmap_new(i32 w, i32 h);

// Load a .bmp from the guest VFS into a GDI bitmap. Returns 0 on failure.
u32 gdi_bitmap_load_file(const char* win_path);
// Borrow the bitmap's ARGB pixels for immediate copying by the UI bridge.
bool gdi_bitmap_pixels(u32 bitmap, const u32** pixels, i32* w, i32* h, i32* pitch);

// DrawState(), user32 export backed by the GDI bitmap objects.
u32 gdi_draw_state(u32 hdc, u32 hbrush, u32 proc, u32 lparam, u32 wparam,
                   i32 x, i32 y, i32 cx, i32 cy, u32 flags);

// Helpers used by user32's drawing exports.
BOOL gdi_region_bounds(u32 hrgn, RECT* out);
void gdi_region_set_rect(u32 hrgn, const RECT* r);
bool gdi_draw_text(u32 hdc, i32 x, i32 y, const char* text, i32 count);
bool gdi_text_extent(u32 hdc, const char* text, i32 count, i32* w, i32* h);
bool gdi_draw_bitmap(u32 hdc, u32 hbm, i32 x, i32 y, i32 w, i32 h);
bool gdi_draw_focus_rect(u32 hdc, const RECT* r);
bool gdi_draw_edge(u32 hdc, const RECT* r, u32 edge, u32 flags);
bool gdi_draw_frame_control(u32 hdc, const RECT* r, u32 type, u32 state);
