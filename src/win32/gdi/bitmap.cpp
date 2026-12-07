#include "win32/gdi/gdi_internal.h"

u32 MEW4GAPI CreateCompatibleBitmap(u32 hdc, i32 w, i32 h) {
    (void)hdc;
    Surface* s = surface_create(w, h);
    if (!s)
        return 0;
    BitmapObj* b = (BitmapObj*)calloc(1, sizeof(BitmapObj));
    if (!b) {
        surface_destroy(s);
        return 0;
    }
    b->surface = s;
    b->owns = true;
    u32 handle = handle_alloc(HANDLE_BITMAP, b);
    if (!handle) {
        surface_destroy(s);
        free(b);
        return 0;
    }
    return handle;
}

u32 gdi_bitmap_new(i32 w, i32 h) {
    if (w <= 0)
        w = 1;
    if (h <= 0)
        h = 1;
    Surface* s = surface_create(w, h);
    if (!s)
        return 0;
    BitmapObj* b = (BitmapObj*)calloc(1, sizeof(BitmapObj));
    if (!b) {
        surface_destroy(s);
        return 0;
    }
    b->surface = s;
    b->owns = true;
    u32 handle = handle_alloc(HANDLE_BITMAP, b);
    if (!handle) {
        surface_destroy(s);
        free(b);
        return 0;
    }
    return handle;
}

bool gdi_bitmap_pixels(u32 bitmap, const u32** pixels, i32* w, i32* h, i32* pitch) {
    BitmapObj* b = bitmap_from_handle(bitmap);
    if (!b || !b->surface || !b->surface->pixels) return false;
    if (b->surface->dib_bits)
        surface_dib_sync(b->surface);
    *pixels = b->surface->pixels;
    *w = b->surface->width;
    *h = b->surface->height;
    *pitch = b->surface->pitch;
    return true;
}

static bool dib_bpp_valid(u32 bpp) {
    return bpp == 1 || bpp == 4 || bpp == 8 || bpp == 16 || bpp == 24 || bpp == 32;
}

// Loads a Windows .bmp (uncompressed, 1/4/8/16/24/32 bpp) into a 32-bpp GDI
// bitmap. LoadImage(LR_LOADFROMFILE) needs the real dimensions: UE3 sizes the
// splash window from GetObject() on the returned bitmap.
u32 gdi_bitmap_load_file(const char* win_path) {
    if (!win_path || !*win_path)
        return 0;
    char host[1024];
    if (!vfs_resolve(win_path, host, sizeof(host), false))
        return 0;
    FILE* f = fopen(host, "rb");
    if (!f)
        return 0;
    u8 hdr[54];
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) || hdr[0] != 'B' || hdr[1] != 'M') {
        fclose(f);
        return 0;
    }
    u32 data_off = (u32)hdr[10] | ((u32)hdr[11] << 8) | ((u32)hdr[12] << 16) | ((u32)hdr[13] << 24);
    i32 w = (i32)((u32)hdr[18] | ((u32)hdr[19] << 8) | ((u32)hdr[20] << 16) | ((u32)hdr[21] << 24));
    i32 h = (i32)((u32)hdr[22] | ((u32)hdr[23] << 8) | ((u32)hdr[24] << 16) | ((u32)hdr[25] << 24));
    u16 bpp = (u16)(hdr[28] | (hdr[29] << 8));
    u32 compression = (u32)hdr[30] | ((u32)hdr[31] << 8) | ((u32)hdr[32] << 16) | ((u32)hdr[33] << 24);
    if (h == (-2147483647 - 1)) {
        fclose(f);
        return 0;
    }
    bool top_down = h < 0;
    if (h < 0)
        h = -h;
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192 || compression != 0 || !dib_bpp_valid(bpp)) {
        fclose(f);
        return 0;
    }
    u8 palette[256 * 4];
    u32 palette_entries = 0;
    if (bpp <= 8) {
        palette_entries = 1u << bpp;
        if (fseek(f, 54, SEEK_SET) != 0 ||
            fread(palette, 4, palette_entries, f) != palette_entries) {
            fclose(f);
            return 0;
        }
    }
    u32 handle = gdi_bitmap_new(w, h);
    BitmapObj* b = bitmap_from_handle(handle);
    if (!b) {
        fclose(f);
        return 0;
    }
    u32 row_size = ((u32)w * bpp + 31) / 32 * 4;
    u8* row = (u8*)malloc(row_size);
    if (!row) {
        DeleteObject(handle);
        fclose(f);
        return 0;
    }
    if (fseek(f, (long)data_off, SEEK_SET) != 0) {
        free(row);
        DeleteObject(handle);
        fclose(f);
        return 0;
    }
    for (i32 y = 0; y < h; y++) {
        if (fread(row, 1, row_size, f) != row_size)
            break;
        i32 dy = top_down ? y : (h - 1 - y);
        u32* dst = b->surface->pixels + (usize)dy * (usize)b->surface->pitch;
        for (i32 x = 0; x < w; x++) {
            u8 r, g, bl;
            switch (bpp) {
            case 32: {
                const u8* p = row + (usize)x * 4;
                bl = p[0]; g = p[1]; r = p[2];
                break;
            }
            case 24: {
                const u8* p = row + (usize)x * 3;
                bl = p[0]; g = p[1]; r = p[2];
                break;
            }
            case 16: {
                u16 v = (u16)(row[(usize)x * 2] | (row[(usize)x * 2 + 1] << 8));
                r = (u8)(((v >> 10) & 0x1f) * 255 / 31);
                g = (u8)(((v >> 5) & 0x1f) * 255 / 31);
                bl = (u8)((v & 0x1f) * 255 / 31);
                break;
            }
            case 8:
            case 4:
            case 1: {
                u32 idx;
                if (bpp == 8) {
                    idx = row[x];
                } else if (bpp == 4) {
                    u8 v = row[x / 2];
                    idx = (x & 1) ? (v & 0x0f) : (v >> 4);
                } else {
                    u8 v = row[x / 8];
                    idx = (v >> (7 - (x & 7))) & 1;
                }
                if (idx >= palette_entries)
                    idx = 0;
                const u8* p = palette + idx * 4;
                bl = p[0]; g = p[1]; r = p[2];
                break;
            }
            default:
                r = g = bl = 0;
                break;
            }
            dst[x] = 0xff000000u | ((u32)r << 16) | ((u32)g << 8) | (u32)bl;
        }
    }
    free(row);
    fclose(f);
    return handle;
}

// DrawState(): UE3's splash window paints its bitmap with
// DrawStateW(hdc, NULL, NULL, hbm, 0, 0, 0, 0, 0, DST_BITMAP).
u32 gdi_draw_state(u32 hdc, u32 hbrush, u32 proc, u32 lparam, u32 wparam,
                   i32 x, i32 y, i32 cx, i32 cy, u32 flags) {
    (void)hbrush;
    (void)proc;
    (void)wparam;
    constexpr u32 DST_BITMAP = 0x00000004;
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->surface)
        return 0;
    if (!(flags & DST_BITMAP))
        return 1;
    BitmapObj* b = bitmap_from_handle(lparam);
    if (!b || !b->surface)
        return 0;
    Surface* src = b->surface;
    i32 dw = cx > 0 ? cx : src->width;
    i32 dh = cy > 0 ? cy : src->height;
    for (i32 dy = 0; dy < dh; dy++) {
        i32 ty = y + dy;
        if (ty < 0 || ty >= dc->surface->height)
            continue;
        i32 sy = dh > 1 ? (i32)((i64)dy * src->height / dh) : 0;
        if (sy >= src->height)
            sy = src->height - 1;
        for (i32 dx = 0; dx < dw; dx++) {
            i32 tx = x + dx;
            if (tx < 0 || tx >= dc->surface->width)
                continue;
            i32 sx = dw > 1 ? (i32)((i64)dx * src->width / dw) : 0;
            if (sx >= src->width)
                sx = src->width - 1;
            put_pixel(dc->surface, tx, ty, get_pixel(src, sx, sy));
        }
    }
    return 1;
}

// Default colour table for device-dependent bitmaps, which carry no palette of
// their own: Windows maps their indices through the system palette. The 8-bpp
// table is the 16 VGA colours followed by a 6x6x6 colour cube and a grey ramp.
static void dib_default_palette(u32 bpp, u32* palette, u32* count) {
    static const u32 vga16[16] = {
        0x000000, 0x800000, 0x008000, 0x808000, 0x000080, 0x800080, 0x008080, 0xc0c0c0,
        0x808080, 0xff0000, 0x00ff00, 0xffff00, 0x0000ff, 0xff00ff, 0x00ffff, 0xffffff,
    };
    if (bpp == 1) {
        palette[0] = 0x000000;
        palette[1] = 0xffffff;
        *count = 2;
        return;
    }
    for (u32 i = 0; i < 16; i++)
        palette[i] = vga16[i];
    if (bpp == 4) {
        *count = 16;
        return;
    }
    u32 n = 16;
    for (u32 r = 0; r < 6; r++)
        for (u32 g = 0; g < 6; g++)
            for (u32 b = 0; b < 6; b++)
                palette[n++] = ((r * 255 / 5) << 16) | ((g * 255 / 5) << 8) | (b * 255 / 5);
    for (u32 i = 0; i < 24; i++) {
        u32 v = i * 255 / 23;
        palette[n++] = (v << 16) | (v << 8) | v;
    }
    *count = n;
}

// Expands packed scan lines into the 32-bpp canvas shared by every bitmap.
static void bitmap_fill_from_packed(Surface* s, const u8* bits, i32 stride,
                                    const DibFormat* f, bool top_down) {
    for (i32 y = 0; y < s->height; y++) {
        i32 sy = top_down ? y : (s->height - 1 - y);
        const u8* row = bits + (usize)sy * (usize)stride;
        for (i32 x = 0; x < s->width; x++)
            s->pixels[(usize)y * (usize)s->pitch + (usize)x] = dib_decode_pixel(row, f, x);
    }
}

u32 MEW4GAPI CreateBitmap(i32 w, i32 h, u32 planes, u32 bpp, const void* bits) {
    if (planes != 1 || w <= 0 || h <= 0 || !dib_bpp_valid(bpp)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    u64 stride64 = ((((u64)(u32)w * (u64)bpp) + 15ull) / 16ull) * 2ull;
    if (stride64 > 0x7fffffffu) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    Surface* s = surface_create(w, h);
    if (!s)
        return 0;
    if (bits) {
        DibFormat f{};
        u32 palette[256];
        f.bpp = (u16)bpp;
        if (bpp <= 8) {
            dib_default_palette(bpp, palette, &f.palette_count);
            f.palette = palette;
        }
        // CreateBitmap scan lines are word aligned, not DWORD aligned.
        bitmap_fill_from_packed(s, (const u8*)bits, (i32)stride64, &f, true);
    }
    BitmapObj* b = (BitmapObj*)calloc(1, sizeof(BitmapObj));
    if (!b) {
        surface_destroy(s);
        return 0;
    }
    b->surface = s;
    b->owns = true;
    u32 handle = handle_alloc(HANDLE_BITMAP, b);
    if (!handle) {
        surface_destroy(s);
        free(b);
        return 0;
    }
    return handle;
}

u32 MEW4GAPI CreateDIBSection(u32 hdc, const BITMAPINFO* bmi, u32 usage, void** bits,
                            u32 section, u32 offset) {
    (void)hdc;
    (void)usage;
    (void)section;
    (void)offset;
    if (!bmi) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    i32 w = bmi->bmiHeader.biWidth;
    i32 signed_h = bmi->bmiHeader.biHeight;
    u32 bpp = bmi->bmiHeader.biBitCount;
    u32 compression = bmi->bmiHeader.biCompression;
    if (bpp == 0)
        bpp = 32;
    if (w <= 0 || signed_h == 0 || signed_h == (-2147483647 - 1) ||
        (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (compression != BI_RGB && compression != BI_BITFIELDS && compression != 6) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (compression != BI_RGB && bpp != 16 && bpp != 32) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    i32 h = signed_h < 0 ? -signed_h : signed_h;
    u64 pitch = (((u64)(u32)w * bpp + 31) / 32) * 4;
    if (pitch > 0x7fffffffu || pitch * (u32)h > (usize)-1) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    Surface* s = surface_create(w, h);
    if (!s) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    s->dib_pitch = (i32)pitch;
    s->dib_bpp = bpp;
    s->dib_top_down = signed_h < 0;
    s->dib_bits = (u8*)calloc((usize)s->dib_pitch * (usize)h, 1);
    if (!s->dib_bits) {
        surface_destroy(s);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    // Share the mask/palette decoding with GetDIBits and friends: V4/V5
    // headers keep their masks in the header, plain headers put them after it.
    {
        DibFormat fmt{};
        u32 palette[256];
        if (!dib_format_from_bmi(bmi, &fmt, palette)) {
            surface_destroy(s);
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
        s->dib_bitfields = fmt.bitfields;
        s->dib_red_mask = fmt.rmask;
        s->dib_green_mask = fmt.gmask;
        s->dib_blue_mask = fmt.bmask;
        s->dib_palette_count = fmt.palette_count;
        for (u32 i = 0; i < fmt.palette_count; i++)
            s->dib_palette[i] = palette[i];
    }
    BitmapObj* b = (BitmapObj*)calloc(1, sizeof(BitmapObj));
    if (!b) {
        surface_destroy(s);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    b->surface = s;
    b->owns = true;
    b->is_dib = true;
    b->dib_height = signed_h;
    b->color_count = s->dib_palette_count;
    for (u32 i = 0; i < s->dib_palette_count; i++)
        b->color_table[i] = s->dib_palette[i];
    u32 handle = handle_alloc(HANDLE_BITMAP, b);
    if (!handle) {
        surface_destroy(s);
        free(b);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    if (bits)
        *bits = s->dib_bits;
    return handle;
}

static u32 get_object_size(u32 obj, bool wide) {
    if (font_from_handle(obj))
        return wide ? (u32)sizeof(LOGFONTW) : (u32)sizeof(LOGFONTA);
    if (pen_from_handle(obj))
        return (u32)sizeof(LOGPEN);
    if (brush_from_handle(obj))
        return (u32)sizeof(LOGBRUSH);
    if (palette_from_handle(obj))
        return sizeof(u16);
    if (bitmap_from_handle(obj))
        return (u32)sizeof(BITMAP);
    return 0;
}

static u32 get_object_impl(u32 obj, i32 size, void* out, bool wide) {
    if (!out)
        return get_object_size(obj, wide);
    if (size <= 0)
        return 0;
    if (FontObj* f = font_from_handle(obj)) {
        if (wide) {
            if (size < (i32)sizeof(LOGFONTW))
                return 0;
            LOGFONTW lf{};
            lf.lfHeight = f->lf_height;
            lf.lfWeight = f->weight;
            lf.lfItalic = f->italic ? 1 : 0;
            lf.lfCharSet = 1; // DEFAULT_CHARSET
            utf8_to_utf16(f->face_name, -1, lf.lfFaceName, 32);
            memcpy(out, &lf, sizeof(lf));
            return (u32)sizeof(lf);
        }
        if (size < (i32)sizeof(LOGFONTA))
            return 0;
        LOGFONTA lf{};
        lf.lfHeight = f->lf_height;
        lf.lfWeight = f->weight;
        lf.lfItalic = f->italic ? 1 : 0;
        lf.lfCharSet = 1; // DEFAULT_CHARSET
        strncpy(lf.lfFaceName, f->face_name, sizeof(lf.lfFaceName) - 1);
        memcpy(out, &lf, sizeof(lf));
        return (u32)sizeof(lf);
    }
    if (PenObj* p = pen_from_handle(obj)) {
        if (size < (i32)sizeof(LOGPEN))
            return 0;
        LOGPEN lp{};
        lp.lopnStyle = p->style;
        lp.lopnWidth.x = p->width;
        lp.lopnColor = p->color;
        memcpy(out, &lp, sizeof(lp));
        return (u32)sizeof(lp);
    }
    if (BrushObj* br = brush_from_handle(obj)) {
        if (size < (i32)sizeof(LOGBRUSH))
            return 0;
        LOGBRUSH lb{};
        lb.lbStyle = br->style;
        lb.lbColor = br->color;
        memcpy(out, &lb, sizeof(lb));
        return (u32)sizeof(lb);
    }
    if (PaletteObj* pal = palette_from_handle(obj)) {
        if (size < (i32)sizeof(u16))
            return 0;
        *(u16*)out = (u16)pal->count;
        return sizeof(u16);
    }
    if (BitmapObj* b = bitmap_from_handle(obj)) {
        Surface* s = b->surface;
        if (!s)
            return 0;
        if (b->is_dib && size >= (i32)sizeof(DIBSECTION)) {
            DIBSECTION* ds = (DIBSECTION*)out;
            memset(ds, 0, sizeof(*ds));
            ds->dsBm.bmWidth = s->width;
            ds->dsBm.bmHeight = s->height;
            ds->dsBm.bmWidthBytes = (u32)s->dib_pitch;
            ds->dsBm.bmPlanes = 1;
            ds->dsBm.bmBitsPixel = (u16)s->dib_bpp;
            ds->dsBm.bmBits = s->dib_bits;
            ds->dsBmih.biSize = sizeof(BITMAPINFOHEADER);
            ds->dsBmih.biWidth = s->width;
            ds->dsBmih.biHeight = b->dib_height;
            ds->dsBmih.biPlanes = 1;
            ds->dsBmih.biBitCount = (u16)s->dib_bpp;
            ds->dsBmih.biCompression = s->dib_bitfields ? BI_BITFIELDS : BI_RGB;
            ds->dsBmih.biSizeImage = (u32)s->dib_pitch * (u32)s->height;
            ds->dsBmih.biClrUsed = s->dib_palette_count;
            if (s->dib_bitfields) {
                ds->dsBitfields[0] = s->dib_red_mask;
                ds->dsBitfields[1] = s->dib_green_mask;
                ds->dsBitfields[2] = s->dib_blue_mask;
            }
            return (u32)sizeof(DIBSECTION);
        }
        if (size < (i32)sizeof(BITMAP))
            return 0;
        BITMAP* bm = (BITMAP*)out;
        bm->bmType = 0;
        bm->bmWidth = s->width;
        bm->bmHeight = s->height;
        bm->bmWidthBytes = b->is_dib ? (u32)s->dib_pitch : (u32)s->width * 4;
        bm->bmPlanes = 1;
        bm->bmBitsPixel = b->is_dib ? (u16)s->dib_bpp : 32;
        bm->bmBits = b->is_dib ? (void*)s->dib_bits : nullptr;
        return (u32)sizeof(BITMAP);
    }
    return 0;
}

u32 MEW4GAPI GetObjectA(u32 obj, i32 size, void* out) {
    return get_object_impl(obj, size, out, false);
}

// Internal helper for ImageList: an image list owns its copies, so the caller
// may delete the bitmap it passed to ImageList_Add. Returns a new HBITMAP.
u32 MEW4GAPI gdi_bitmap_clone(u32 hbm) {
    BitmapObj* src = bitmap_from_handle(hbm);
    if (!src || !src->surface)
        return 0;
    Surface* ss = src->surface;
    surface_dib_sync(ss);
    Surface* s = surface_create(ss->width, ss->height);
    if (!s)
        return 0;
    for (i32 y = 0; y < ss->height; y++)
        memcpy(s->pixels + (usize)y * (usize)s->pitch,
               ss->pixels + (usize)y * (usize)ss->pitch, (usize)ss->width * 4);
    BitmapObj* b = (BitmapObj*)calloc(1, sizeof(BitmapObj));
    if (!b) {
        surface_destroy(s);
        return 0;
    }
    b->surface = s;
    b->owns = true;
    u32 handle = handle_alloc(HANDLE_BITMAP, b);
    if (!handle) {
        surface_destroy(s);
        free(b);
    }
    return handle;
}

u32 MEW4GAPI GetObjectW(u32 obj, i32 size, void* out) {
    return get_object_impl(obj, size, out, true);
}

i32 MEW4GAPI GetDIBits(u32 hdc, u32 hbm, u32 start, u32 lines, void* bits,
                     BITMAPINFO* bmi, u32 usage) {
    (void)hdc;
    (void)usage;
    BitmapObj* b = bitmap_from_handle(hbm);
    if (!b || !b->surface || !bmi)
        return 0;
    Surface* s = b->surface;
    i32 w = s->width;
    i32 h = s->height;
    // Query mode (bits == NULL): fill header (and color table if biBitCount != 0 && <= 8).
    if (!bits) {
        u16 req_bpp = bmi->bmiHeader.biBitCount;
        u16 out_bpp = req_bpp ? req_bpp : (b->is_dib ? (u16)s->dib_bpp : 32);
        if (!dib_bpp_valid(out_bpp)) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
        i32 pitch = dib_pitch_for(w, out_bpp);
        if (pitch <= 0) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
        bool bitfields = (req_bpp == 0 && b->is_dib && s->dib_bitfields) ||
                         (req_bpp != 0 && (bmi->bmiHeader.biCompression == BI_BITFIELDS ||
                                           bmi->bmiHeader.biCompression == 6));
        bmi->bmiHeader.biWidth = w;
        bmi->bmiHeader.biHeight = bmi->bmiHeader.biHeight < 0 ? -h : h;
        bmi->bmiHeader.biPlanes = 1;
        bmi->bmiHeader.biBitCount = out_bpp;
        bmi->bmiHeader.biCompression = bitfields ? BI_BITFIELDS : BI_RGB;
        bmi->bmiHeader.biSizeImage = (u32)pitch * (u32)h;
        if (req_bpp == 0 && b->is_dib && s->dib_bitfields) {
            // The caller asked for the bitmap's native format; report its masks
            // in the BITMAPINFO mask slots instead of leaving them uninitialised.
            u32* masks = (u32*)((u8*)bmi + 40);
            masks[0] = s->dib_red_mask;
            masks[1] = s->dib_green_mask;
            masks[2] = s->dib_blue_mask;
        }
        if (req_bpp != 0 && out_bpp <= 8) {
            u32 pal[256];
            u32 cnt = 0;
            if (s->dib_palette_count > 0 && s->dib_bpp == out_bpp) {
                cnt = s->dib_palette_count;
                memcpy(pal, s->dib_palette, cnt * 4);
            } else {
                dib_default_palette(out_bpp, pal, &cnt);
            }
            u32 color_off = bmi->bmiHeader.biSize >= 40 ? bmi->bmiHeader.biSize : 40;
            u32* dst_pal = (u32*)((u8*)bmi + color_off);
            for (u32 i = 0; i < cnt; i++)
                dst_pal[i] = pal[i] & 0xffffffu;
            bmi->bmiHeader.biClrUsed = cnt;
        }
        return 1;
    }
    DibFormat fmt{};
    u32 palette[256];
    if (!dib_format_from_bmi(bmi, &fmt, palette)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (fmt.bpp <= 8) {
        if (s->dib_palette_count > 0 && s->dib_bpp == fmt.bpp) {
            fmt.palette_count = s->dib_palette_count;
            memcpy(palette, s->dib_palette, fmt.palette_count * 4);
            fmt.palette = palette;
        } else {
            dib_default_palette(fmt.bpp, palette, &fmt.palette_count);
            fmt.palette = palette;
        }
        u32 color_off = bmi->bmiHeader.biSize >= 40 ? bmi->bmiHeader.biSize : 40;
        u32* dst_pal = (u32*)((u8*)bmi + color_off);
        for (u32 i = 0; i < fmt.palette_count; i++)
            dst_pal[i] = palette[i] & 0xffffffu;
    }
    if (start >= (u32)h) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    u32 wanted = lines ? lines : (u32)h;
    if (wanted > (u32)h - start)
        wanted = (u32)h - start;
    if (s->dib_bits)
        surface_dib_sync(s);
    i32 pitch = dib_pitch_for(w, fmt.bpp);
    if (pitch <= 0) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    u8* dst = (u8*)bits;
    for (u32 y = 0; y < wanted; y++) {
        i32 sy = (bmi->bmiHeader.biHeight > 0) ? (h - 1 - (i32)(start + y))
                                                : (i32)(start + y);
        u8* row = dst + (usize)y * (usize)pitch;
        memset(row, 0, (usize)pitch);
        for (i32 x = 0; x < w; x++)
            dib_encode_pixel(row, &fmt, x,
                             s->pixels[(usize)sy * (usize)s->pitch + (usize)x]);
    }
    bmi->bmiHeader.biWidth = w;
    bmi->bmiHeader.biHeight = bmi->bmiHeader.biHeight < 0 ? -h : h;
    bmi->bmiHeader.biPlanes = 1;
    bmi->bmiHeader.biBitCount = fmt.bpp;
    bmi->bmiHeader.biCompression = fmt.bitfields ? BI_BITFIELDS : BI_RGB;
    bmi->bmiHeader.biSizeImage = (u32)pitch * wanted;
    return (i32)wanted;
}

i32 MEW4GAPI SetDIBits(u32 hdc, u32 hbm, u32 start, u32 lines, const void* bits,
                     const BITMAPINFO* bmi, u32 usage) {
    (void)hdc;
    (void)usage;
    BitmapObj* b = bitmap_from_handle(hbm);
    if (!b || !b->surface || !bmi || !bits)
        return 0;
    Surface* s = b->surface;
    i32 h = s->height;
    DibFormat fmt{};
    u32 palette[256];
    if (!dib_format_from_bmi(bmi, &fmt, palette)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    i32 bw = bmi->bmiHeader.biWidth > 0 ? bmi->bmiHeader.biWidth : s->width;
    i32 signed_bh = bmi->bmiHeader.biHeight;
    if (signed_bh == (-2147483647 - 1)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    i32 bh = signed_bh < 0 ? -signed_bh : signed_bh;
    if (bw <= 0 || bh <= 0) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (start >= (u32)h || start >= (u32)bh) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    u32 wanted = lines ? lines : (u32)h;
    if (wanted > (u32)h - start)
        wanted = (u32)h - start;
    if (wanted > (u32)bh - start)
        wanted = (u32)bh - start;
    i32 copy_w = bw < s->width ? bw : s->width;
    i32 pitch = dib_pitch_for(bw, fmt.bpp);
    if (pitch <= 0) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    const u8* src = (const u8*)bits;
    for (u32 y = 0; y < wanted; y++) {
        i32 dy = (bmi->bmiHeader.biHeight > 0) ? (h - 1 - (i32)(start + y))
                                                : (i32)(start + y);
        const u8* row = src + (usize)y * (usize)pitch;
        for (i32 x = 0; x < copy_w; x++)
            put_pixel(s, x, dy, dib_decode_pixel(row, &fmt, x));
    }
    return (i32)wanted;
}

i32 MEW4GAPI SetDIBitsToDevice(u32 hdc, i32 x, i32 y, u32 w, u32 h, i32 srcx, i32 srcy,
                             u32 start, u32 lines, const void* bits,
                             const BITMAPINFO* bmi, u32 usage) {
    (void)usage;
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->surface || !bits || !bmi)
        return 0;
    DibFormat fmt{};
    u32 palette[256];
    if (!dib_format_from_bmi(bmi, &fmt, palette)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    i32 bw = bmi->bmiHeader.biWidth;
    i32 signed_bh = bmi->bmiHeader.biHeight;
    if (signed_bh == (-2147483647 - 1))
        return 0;
    i32 bh = signed_bh < 0 ? -signed_bh : signed_bh;
    if (bw <= 0 || bh <= 0 || w == 0 || h == 0)
        return 0;
    i32 pitch = dib_pitch_for(bw, fmt.bpp);
    if (pitch <= 0)
        return 0;
    u32 avail_lines = lines ? lines : (u32)bh;
    bool bottom_up = bmi->bmiHeader.biHeight > 0;
    const u8* base = (const u8*)bits;
    i32 copied = 0;
    for (u32 row = 0; row < h; row++) {
        i32 scan = bottom_up ? (srcy + (i32)(h - 1 - row)) : (srcy + (i32)row);
        if (scan < 0 || scan >= bh)
            continue;
        i32 idx = scan - (i32)start;
        if (idx < 0 || (u32)idx >= avail_lines)
            continue;
        const u8* rp = base + (usize)idx * (usize)pitch;
        for (u32 col = 0; col < w; col++) {
            i32 sx = srcx + (i32)col;
            if (sx < 0 || sx >= bw)
                continue;
            put_pixel(dc->surface, x + (i32)col, y + (i32)row,
                      dib_decode_pixel(rp, &fmt, sx));
        }
        copied++;
    }
    return copied;
}

i32 MEW4GAPI StretchDIBits(u32 hdc, i32 x, i32 y, i32 w, i32 h, i32 srcx, i32 srcy,
                         i32 srcw, i32 srch, const void* bits,
                         const BITMAPINFO* bmi, u32 usage, u32 rop) {
    (void)usage;
    (void)rop;
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->surface || !bits || !bmi || w <= 0 || h <= 0 || srcw <= 0 || srch <= 0)
        return 0;
    DibFormat fmt{};
    u32 palette[256];
    if (!dib_format_from_bmi(bmi, &fmt, palette)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    i32 bw = bmi->bmiHeader.biWidth;
    i32 signed_bh = bmi->bmiHeader.biHeight;
    if (signed_bh == (-2147483647 - 1))
        return 0;
    i32 bh = signed_bh < 0 ? -signed_bh : signed_bh;
    if (bw <= 0 || bh <= 0)
        return 0;
    i32 pitch = dib_pitch_for(bw, fmt.bpp);
    if (pitch <= 0)
        return 0;
    const u8* base = (const u8*)bits;
    bool bottom_up = signed_bh > 0;
    for (i32 row = 0; row < h; row++) {
        i32 syy = bottom_up ? (srcy + srch - 1 - (i32)((i64)row * srch / h))
                            : (srcy + (i32)((i64)row * srch / h));
        if (syy < 0 || syy >= bh)
            continue;
        const u8* rp = base + (usize)syy * (usize)pitch;
        for (i32 col = 0; col < w; col++) {
            i32 sx = srcx + (i32)((i64)col * srcw / w);
            if (sx < 0 || sx >= bw)
                continue;
            put_pixel(dc->surface, x + col, y + row,
                      dib_decode_pixel(rp, &fmt, sx));
        }
    }
    return h;
}

u32 MEW4GAPI GetPixel(u32 hdc, i32 x, i32 y) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->surface || x < 0 || y < 0 || x >= dc->surface->width ||
        y >= dc->surface->height)
        return 0xffffffffu;
    return argb_to_colorref(get_pixel(dc->surface, x, y));
}

u32 MEW4GAPI SetPixel(u32 hdc, i32 x, i32 y, u32 color) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->surface || x < 0 || y < 0 || x >= dc->surface->width ||
        y >= dc->surface->height)
        return 0xffffffffu;
    put_pixel(dc->surface, x, y, colorref_to_argb(color));
    return color & 0xffffffu;
}

// ---------------------------------------------------------------------------
// Extra bitmap, brush and pen constructors
// ---------------------------------------------------------------------------

u32 gdi_bitmap_from_surface(Surface* surface, bool take_ownership);

u32 MEW4GAPI CreateBitmapIndirect(const BITMAP* bm) {
    if (!bm || bm->bmWidth <= 0 || bm->bmHeight <= 0 || bm->bmPlanes != 1 ||
        !dib_bpp_valid(bm->bmBitsPixel)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    Surface* s = surface_create(bm->bmWidth, bm->bmHeight);
    if (!s)
        return 0;
    if (bm->bmBits) {
        DibFormat f{};
        u32 palette[256];
        f.bpp = (u16)bm->bmBitsPixel;
        if (f.bpp <= 8) {
            dib_default_palette(f.bpp, palette, &f.palette_count);
            f.palette = palette;
        }
        // bmWidthBytes describes this bitmap's own (word-aligned) stride; only
        // fall back to the packed size if the caller left it inconsistent.
        u64 min_stride64 = ((((u64)(u32)bm->bmWidth * (u64)f.bpp) + 15ull) / 16ull) * 2ull;
        if (min_stride64 > 0x7fffffffu) {
            surface_destroy(s);
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
        i32 min_stride = (i32)min_stride64;
        i32 declared = (i32)bm->bmWidthBytes;
        i32 stride = declared >= min_stride ? declared : min_stride;
        bitmap_fill_from_packed(s, (const u8*)bm->bmBits, stride, &f, true);
    }
    return gdi_bitmap_from_surface(s, true);
}

u32 MEW4GAPI CreateDIBitmap(u32 hdc, const BITMAPINFOHEADER* header, u32 init,
                            const void* bits, const BITMAPINFO* bmi, u32 usage) {
    (void)hdc; (void)usage;
    if (!header || header->biWidth <= 0 || header->biSize < 40 ||
        header->biHeight == (-2147483647 - 1))
        return 0;
    i32 w = header->biWidth;
    i32 h = header->biHeight < 0 ? -header->biHeight : header->biHeight;
    u32 bpp = header->biBitCount ? header->biBitCount : 32;
    if (h <= 0 || !dib_bpp_valid(bpp) ||
        (header->biCompression != BI_RGB && header->biCompression != BI_BITFIELDS &&
         header->biCompression != 6) ||
        (header->biCompression != BI_RGB && bpp != 16 && bpp != 32))
        return 0;
    Surface* s = surface_create(w, h);
    if (!s)
        return 0;
    if ((init & 4) && bits) {
        // A caller may pass just the header; the mask table (if any) follows it
        // in memory, and low-colour images get the default palette.
        u8 stack_info[sizeof(BITMAPINFOHEADER) + 16];
        DibFormat f{};
        u32 palette[256];
        bool ok;
        if (!bmi) {
            memset(stack_info, 0, sizeof(stack_info));
            memcpy(stack_info, header, 40);
            BITMAPINFOHEADER* sh = (BITMAPINFOHEADER*)stack_info;
            sh->biSize = 40;
            if (header->biCompression == BI_BITFIELDS || header->biCompression == 6) {
                if (header->biSize >= 52) {
                    memcpy(stack_info + 40, (const u8*)header + 40, 12);
                } else {
                    u32* masks = (u32*)(stack_info + 40);
                    if (bpp == 16) {
                        masks[0] = 0xf800u; masks[1] = 0x07e0u; masks[2] = 0x001fu;
                    } else {
                        masks[0] = 0x00ff0000u; masks[1] = 0x0000ff00u; masks[2] = 0x000000ffu;
                    }
                }
            }
            if (bpp <= 8) {
                f.bpp = (u16)bpp;
                dib_default_palette(bpp, palette, &f.palette_count);
                f.palette = palette;
                ok = true;
            } else {
                ok = dib_format_from_bmi((const BITMAPINFO*)stack_info, &f, palette);
            }
        } else {
            ok = dib_format_from_bmi(bmi, &f, palette);
        }
        if (ok) {
            i32 stride = dib_pitch_for(w, f.bpp);
            if (stride > 0)
                bitmap_fill_from_packed(s, (const u8*)bits, stride, &f, header->biHeight < 0);
        }
    }
    return gdi_bitmap_from_surface(s, true);
}

u32 gdi_bitmap_from_surface(Surface* surface, bool take_ownership) {
    if (!surface)
        return 0;
    BitmapObj* b = (BitmapObj*)calloc(1, sizeof(BitmapObj));
    if (!b) {
        if (take_ownership)
            surface_destroy(surface);
        return 0;
    }
    b->surface = surface;
    b->owns = take_ownership;
    u32 h = handle_alloc(HANDLE_BITMAP, b);
    if (!h) {
        if (take_ownership)
            surface_destroy(surface);
        free(b);
        return 0;
    }
    return h;
}

u32 MEW4GAPI SetBitmapBits(u32 hbm, u32 bytes, const void* bits) {
    BitmapObj* b = bitmap_from_handle(hbm);
    if (!b || !b->surface || !bits)
        return 0;
    Surface* s = b->surface;
    if (s->dib_bits) {
        usize total = (usize)s->dib_pitch * (usize)s->height;
        usize n = bytes < total ? bytes : total;
        memcpy(s->dib_bits, bits, n);
        surface_dib_sync(s);
        return (u32)n;
    }
    usize total = (usize)s->width * (usize)s->height * 4;
    usize n = bytes < total ? bytes : total;
    memcpy(s->pixels, bits, n);
    for (i32 i = 0; i < s->width * s->height; i++)
        s->pixels[i] |= 0xff000000u;
    return (u32)n;
}

u32 MEW4GAPI GetBitmapBits(u32 hbm, u32 bytes, void* bits) {
    BitmapObj* b = bitmap_from_handle(hbm);
    if (!b || !b->surface || !bits)
        return 0;
    Surface* s = b->surface;
    if (s->dib_bits) {
        usize total = (usize)s->dib_pitch * (usize)s->height;
        usize n = bytes < total ? bytes : total;
        memcpy(bits, s->dib_bits, n);
        return (u32)n;
    }
    usize total = (usize)s->width * (usize)s->height * 4;
    usize n = bytes < total ? bytes : total;
    memcpy(bits, s->pixels, n);
    return (u32)n;
}

BOOL MEW4GAPI SetPixelV(u32 hdc, i32 x, i32 y, u32 color) {
    SetPixel(hdc, x, y, color);
    return TRUE_;
}

BOOL MEW4GAPI GetBitmapDimensionEx(u32 hbm, SIZE* out) {
    BitmapObj* b = bitmap_from_handle(hbm);
    if (!b || !b->surface || !out)
        return FALSE_;
    out->cx = b->surface->width;
    out->cy = b->surface->height;
    return TRUE_;
}
