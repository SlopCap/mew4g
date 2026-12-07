#include "win32/gdi/gdi_internal.h"

// ---------------------------------------------------------------------------
// Palettes and palettised bitmaps
// ---------------------------------------------------------------------------

u32 MEW4GAPI CreatePalette(const void* logpal) {
    if (!logpal)
        return 0;
    const u8* p = (const u8*)logpal;
    u16 version = *(const u16*)p;
    u16 count = *(const u16*)(p + 2);
    if (count > 256)
        count = 256;
    PaletteObj* pal = (PaletteObj*)calloc(1, sizeof(PaletteObj));
    if (!pal)
        return 0;
    pal->version = version;
    pal->count = count;
    memcpy(pal->entries, p + 4, (usize)count * 4);
    u32 h = handle_alloc(HANDLE_PALETTE, pal);
    if (!h) {
        free(pal);
        return 0;
    }
    return h;
}

u32 MEW4GAPI SelectPalette(u32 hdc, u32 hpal, BOOL force_bk) {
    (void)force_bk;
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return 0;
    u32 old = dc->palette;
    if (palette_from_handle(hpal) || hpal == 0)
        dc->palette = hpal;
    return old;
}

u32 MEW4GAPI RealizePalette(u32 hdc) {
    (void)hdc;
    return 0;
}

u32 MEW4GAPI GetPaletteEntries(u32 hpal, u32 start, u32 count, void* out) {
    PaletteObj* pal = palette_from_handle(hpal);
    if (!pal || !out)
        return 0;
    if (start >= pal->count)
        return 0;
    u32 n = pal->count - start;
    if (n > count)
        n = count;
    memcpy(out, pal->entries + start, (usize)n * 4);
    return n;
}

u32 MEW4GAPI GetNearestPaletteIndex(u32 hpal, u32 color) {
    PaletteObj* pal = palette_from_handle(hpal);
    if (!pal || !pal->count)
        return 0;
    u32 r = color & 0xff, g = (color >> 8) & 0xff, b = (color >> 16) & 0xff;
    u32 best = 0;
    u32 best_d = 0xffffffffu;
    for (u32 i = 0; i < pal->count; i++) {
        const PaletteEntry_& e = pal->entries[i];
        i32 dr = (i32)e.peRed - (i32)r;
        i32 dg = (i32)e.peGreen - (i32)g;
        i32 db = (i32)e.peBlue - (i32)b;
        u32 d = (u32)(dr * dr + dg * dg + db * db);
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return best;
}

u32 MEW4GAPI GetSystemPaletteEntries(u32 hdc, u32 start, u32 count, void* out) {
    (void)hdc;
    static const PaletteEntry_ sys[256] = {
        {0,0,0,0},{128,0,0,0},{0,128,0,0},{128,128,0,0},{0,0,128,0},{128,0,128,0},
        {0,128,128,0},{192,192,192,0},{128,128,128,0},{255,0,0,0},{0,255,0,0},
        {255,255,0,0},{0,0,255,0},{255,0,255,0},{0,255,255,0},{255,255,255,0},
    };
    if (!out || start >= 256)
        return 0;
    u32 n = 256 - start;
    if (n > count)
        n = count;
    memcpy(out, sys + start, (usize)n * 4);
    return n;
}

u32 MEW4GAPI GetDIBColorTable(u32 hdc, u32 start, u32 count, u32* out) {
    DcObj* dc = dc_from_handle(hdc);
    BitmapObj* b = dc ? bitmap_from_handle(dc->selected_bitmap) : nullptr;
    if (!b || !out)
        return 0;
    u32 max_entries = 256;
    const u32* src = b->color_table;
    if (b->surface && b->surface->dib_palette_count) {
        src = b->surface->dib_palette;
        max_entries = b->surface->dib_palette_count;
    }
    if (start >= max_entries)
        return 0;
    u32 n = max_entries - start;
    if (n > count)
        n = count;
    memcpy(out, src + start, (usize)n * 4);
    return n;
}

u32 MEW4GAPI SetDIBColorTable(u32 hdc, u32 start, u32 count, const u32* in) {
    DcObj* dc = dc_from_handle(hdc);
    BitmapObj* b = dc ? bitmap_from_handle(dc->selected_bitmap) : nullptr;
    if (!b || !in)
        return 0;
    if (start >= 256)
        return 0;
    u32 n = 256 - start;
    if (n > count)
        n = count;
    for (u32 i = 0; i < n; i++)
        b->color_table[start + i] = in[i] & 0xffffffu;
    if (start + n > b->color_count)
        b->color_count = start + n;
    if (b->surface) {
        for (u32 i = 0; i < n; i++)
            b->surface->dib_palette[start + i] = in[i] & 0xffffffu;
        if (start + n > b->surface->dib_palette_count)
            b->surface->dib_palette_count = start + n;
        surface_dib_sync(b->surface);
    }
    return n;
}

u32 MEW4GAPI SetPaletteEntries(u32 hpal, u32 start, u32 count, const void* in) {
    PaletteObj* pal = palette_from_handle(hpal);
    if (!pal || !in || start >= pal->count)
        return 0;
    u32 n = pal->count - start;
    if (n > count)
        n = count;
    memcpy(pal->entries + start, in, (usize)n * 4);
    return n;
}

u32 MEW4GAPI GetSystemPaletteUse(u32 hdc) {
    (void)hdc;
    return 1; // SYSPAL_STATIC
}

u32 MEW4GAPI SetSystemPaletteUse(u32 hdc, u32 use) {
    (void)hdc;
    (void)use;
    return 1;
}

BOOL MEW4GAPI UnrealizeObject(u32 obj) {
    (void)obj;
    return TRUE_;
}

u32 MEW4GAPI CreateHalftonePalette(u32 hdc) {
    (void)hdc;
    u8 buf[4 + 256 * 4] = {};
    *(u16*)(buf + 0) = 0x300;
    *(u16*)(buf + 2) = 256;
    for (u32 i = 0; i < 256; i++) {
        u8 gray = (u8)i;
        buf[4 + i * 4 + 0] = gray;
        buf[4 + i * 4 + 1] = gray;
        buf[4 + i * 4 + 2] = gray;
        buf[4 + i * 4 + 3] = 0;
    }
    return CreatePalette(buf);
}

u32 MEW4GAPI GetNearestColor(u32 hdc, u32 color) {
    (void)hdc;
    return color;
}
