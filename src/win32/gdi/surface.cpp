#include "win32/gdi/gdi_internal.h"

Surface* surface_create(i32 w, i32 h) {
    if (w <= 0 || h <= 0 || (usize)w > (usize)-1 / 4 / (usize)h)
        return nullptr;
    Surface* s = (Surface*)calloc(1, sizeof(Surface));
    if (!s)
        return nullptr;
    s->pixels = (u32*)calloc((usize)w * (usize)h, 4);
    if (!s->pixels) {
        free(s);
        return nullptr;
    }
    s->width = w;
    s->height = h;
    s->pitch = w;
    s->owns_pixels = true;
    return s;
}

void surface_destroy(Surface* s) {
    if (!s)
        return;
    if (s->owns_pixels)
        free(s->pixels);
    free(s->dib_bits);
    free(s);
}

u32 dib_mask_shift(u32 mask) {
    u32 shift = 0;
    while (shift < 32 && !(mask & (1u << shift)))
        shift++;
    return shift;
}

u32 dib_unpack(u32 v, u32 mask) {
    if (!mask)
        return 0;
    u32 shift = dib_mask_shift(mask);
    u32 max = mask >> shift;
    u32 c = (v & mask) >> shift;
    return max == 255 ? c : (c * 255 + max / 2) / max;
}

u32 dib_pack(u32 c, u32 mask) {
    if (!mask)
        return 0;
    u32 shift = dib_mask_shift(mask);
    u32 max = mask >> shift;
    return ((c * max + 127) / 255) << shift;
}

u32 dib_palette_color(const DibFormat* f, u32 idx) {
    if (idx >= f->palette_count)
        return 0;
    return f->palette[idx] & 0xffffffu;
}

u32 dib_decode_pixel(const u8* row, const DibFormat* f, i32 x) {
    switch (f->bpp) {
    case 32: {
        u32 v;
        memcpy(&v, row + (usize)x * 4, 4);
        if (f->bitfields)
            return 0xff000000u | (dib_unpack(v, f->rmask) << 16) |
                   (dib_unpack(v, f->gmask) << 8) | dib_unpack(v, f->bmask);
        // BI_RGB 32-bpp keeps the fourth byte: games store sprite alpha in it
        // and expect GetDIBits/*ppvBits to round-trip it unchanged.
        return ((u32)row[(usize)x * 4 + 3] << 24) | ((u32)row[(usize)x * 4 + 2] << 16) |
               ((u32)row[(usize)x * 4 + 1] << 8) | row[(usize)x * 4];
    }
    case 24: {
        const u8* p = row + (usize)x * 3;
        return 0xff000000u | ((u32)p[2] << 16) | ((u32)p[1] << 8) | p[0];
    }
    case 16: {
        u16 v;
        memcpy(&v, row + (usize)x * 2, 2);
        if (f->bitfields)
            return 0xff000000u | (dib_unpack(v, f->rmask) << 16) |
                   (dib_unpack(v, f->gmask) << 8) | dib_unpack(v, f->bmask);
        return 0xff000000u | (((u32)((v >> 10) & 0x1f) * 255 / 31) << 16) |
               (((u32)((v >> 5) & 0x1f) * 255 / 31) << 8) |
               ((u32)(v & 0x1f) * 255 / 31);
    }
    case 8:
        return 0xff000000u | dib_palette_color(f, row[x]);
    case 4: {
        u8 v = row[x / 2];
        u32 idx = (x & 1) ? (v & 0x0f) : (v >> 4);
        return 0xff000000u | dib_palette_color(f, idx);
    }
    case 1: {
        u8 v = row[x / 8];
        u32 idx = (v >> (7 - (x & 7))) & 1;
        return 0xff000000u | dib_palette_color(f, idx);
    }
    default:
        return 0xff000000u;
    }
}

void dib_encode_pixel(u8* row, const DibFormat* f, i32 x, u32 color) {
    u32 r = (color >> 16) & 0xff;
    u32 g = (color >> 8) & 0xff;
    u32 b = color & 0xff;
    switch (f->bpp) {
    case 32: {
        u32 v;
        if (f->bitfields) {
            v = dib_pack(r, f->rmask) | dib_pack(g, f->gmask) | dib_pack(b, f->bmask);
        } else {
            row[(usize)x * 4] = (u8)b;
            row[(usize)x * 4 + 1] = (u8)g;
            row[(usize)x * 4 + 2] = (u8)r;
            row[(usize)x * 4 + 3] = (u8)(color >> 24);
            return;
        }
        memcpy(row + (usize)x * 4, &v, 4);
        return;
    }
    case 24: {
        u8* p = row + (usize)x * 3;
        p[0] = (u8)b;
        p[1] = (u8)g;
        p[2] = (u8)r;
        return;
    }
    case 16: {
        u16 v = f->bitfields
                    ? (u16)(dib_pack(r, f->rmask) | dib_pack(g, f->gmask) | dib_pack(b, f->bmask))
                    : (u16)(((r * 31 + 127) / 255) << 10 | ((g * 31 + 127) / 255) << 5 |
                            ((b * 31 + 127) / 255));
        memcpy(row + (usize)x * 2, &v, 2);
        return;
    }
    case 8:
    case 4:
    case 1: {
        u32 idx = 0;
        if (f->palette_count) {
            u32 best = 0xffffffffu;
            for (u32 i = 0; i < f->palette_count; i++) {
                u32 pc = f->palette[i];
                i32 dr = (i32)r - (i32)((pc >> 16) & 0xff);
                i32 dg = (i32)g - (i32)((pc >> 8) & 0xff);
                i32 db = (i32)b - (i32)(pc & 0xff);
                u32 d = (u32)(dr * dr + dg * dg + db * db);
                if (d < best) {
                    best = d;
                    idx = i;
                }
            }
        } else {
            u32 lum = (r * 30 + g * 59 + b * 11) / 100;
            idx = f->bpp == 8 ? lum : lum >> (8 - f->bpp);
        }
        if (f->bpp == 8) {
            row[x] = (u8)idx;
        } else if (f->bpp == 4) {
            u8* p = &row[x / 2];
            if (x & 1)
                *p = (u8)((*p & 0xf0) | (idx & 0x0f));
            else
                *p = (u8)((*p & 0x0f) | ((idx & 0x0f) << 4));
        } else {
            u8* p = &row[x / 8];
            u8 bit = (u8)(1u << (7 - (x & 7)));
            if (idx & 1)
                *p |= bit;
            else
                *p &= (u8)~bit;
        }
        return;
    }
    default:
        return;
    }
}

DibFormat surface_dib_format(const Surface* s) {
    DibFormat f{};
    f.bpp = (u16)s->dib_bpp;
    f.bitfields = s->dib_bitfields;
    f.rmask = s->dib_red_mask;
    f.gmask = s->dib_green_mask;
    f.bmask = s->dib_blue_mask;
    f.palette = s->dib_palette;
    f.palette_count = s->dib_palette_count;
    return f;
}

u8* surface_dib_row(const Surface* s, i32 y) {
    i32 row = s->dib_top_down ? y : (s->height - 1 - y);
    return s->dib_bits + (usize)row * (usize)s->dib_pitch;
}

u32 surface_dib_get(const Surface* s, i32 x, i32 y) {
    if (!s->dib_bits || x < 0 || y < 0 || x >= s->width || y >= s->height)
        return 0;
    DibFormat f = surface_dib_format(s);
    return dib_decode_pixel(surface_dib_row(s, y), &f, x);
}

void surface_dib_set(Surface* s, i32 x, i32 y, u32 color) {
    if (!s->dib_bits || x < 0 || y < 0 || x >= s->width || y >= s->height)
        return;
    DibFormat f = surface_dib_format(s);
    dib_encode_pixel(surface_dib_row(s, y), &f, x, color);
}

// Rebuild the 32-bpp view from the guest's DIB storage. GDI writes are mirrored
// into both, so this only matters after the guest wrote *ppvBits directly.
void surface_dib_sync(Surface* s) {
    if (!s || !s->dib_bits)
        return;
    for (i32 y = 0; y < s->height; y++) {
        for (i32 x = 0; x < s->width; x++)
            s->pixels[(usize)y * (usize)s->pitch + (usize)x] = surface_dib_get(s, x, y);
    }
}

// Number of bytes a DIB scan line occupies, DWORD aligned like Windows.
i32 dib_pitch_for(i32 width, u32 bpp) {
    if (width <= 0 || bpp == 0)
        return 0;
    u64 pitch = ((((u64)(u32)width * (u64)bpp) + 31ull) / 32ull) * 4ull;
    if (pitch > 0x7fffffffu)
        return 0;
    return (i32)pitch;
}

// Reads a caller-supplied BITMAPINFO: pixel format and palette.
bool dib_format_from_bmi(const BITMAPINFO* bmi, DibFormat* f, u32* palette) {
    const BITMAPINFOHEADER* hdr = &bmi->bmiHeader;
    // A BITMAPCOREHEADER is only 12 bytes; reading BITMAPINFOHEADER fields
    // from it runs past the caller's structure. The core-header callers are
    // rejected rather than read out of bounds.
    if (hdr->biSize < 40)
        return false;
    memset(f, 0, sizeof(*f));
    f->bpp = hdr->biBitCount ? hdr->biBitCount : 32;
    if (f->bpp != 1 && f->bpp != 4 && f->bpp != 8 && f->bpp != 16 && f->bpp != 24 &&
        f->bpp != 32)
        return false;
    // A BITMAPV2INFOHEADER or later carries the channel masks inside the
    // header; only a plain BITMAPINFOHEADER with BI_BITFIELDS places them
    // between the header and the colour table.
    u32 color_offset = hdr->biSize >= 40 ? hdr->biSize : 40;
    if (hdr->biCompression == BI_BITFIELDS || hdr->biCompression == 6) {
        if (f->bpp != 16 && f->bpp != 32)
            return false;
        f->bitfields = true;
        if (hdr->biSize >= 52) {
            const u8* base = (const u8*)hdr;
            memcpy(&f->rmask, base + 40, 4);
            memcpy(&f->gmask, base + 44, 4);
            memcpy(&f->bmask, base + 48, 4);
        } else {
            const u32* masks = (const u32*)((const u8*)hdr + color_offset);
            f->rmask = masks[0];
            f->gmask = masks[1];
            f->bmask = masks[2];
            color_offset += (hdr->biCompression == 6) ? 4 * sizeof(u32) : 3 * sizeof(u32);
        }
    }
    const u32* colors = (const u32*)((const u8*)bmi + color_offset);
    if (f->bpp <= 8) {
        u32 count = hdr->biClrUsed ? hdr->biClrUsed : (1u << f->bpp);
        if (count > 256)
            count = 256;
        for (u32 i = 0; i < count; i++)
            palette[i] = colors[i] & 0xffffffu; // RGBQUAD is already 0x00RRGGBB
        f->palette = palette;
        f->palette_count = count;
    }
    return true;
}
