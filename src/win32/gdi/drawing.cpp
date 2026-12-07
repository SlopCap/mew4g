#include "win32/gdi/gdi_internal.h"

u32 MEW4GAPI CreateSolidBrush(u32 color) {
    return make_brush(color & 0xffffff, BS_SOLID);
}

u32 MEW4GAPI CreateBrushIndirect(const LOGBRUSH* lb) {
    if (!lb)
        return 0;
    return make_brush(lb->lbColor & 0xffffff, lb->lbStyle);
}

u32 MEW4GAPI CreatePen(i32 style, i32 width, u32 color) {
    return make_pen(color & 0xffffff, width, (u32)style);
}

u32 MEW4GAPI GetStockObject(i32 index) {
    if (index < 0 || index >= (i32)ARRAY_SIZE(g_stock_objects))
        return 0;
    mew4g_mutex_lock(&g_gdi_stock_lock);
    if (g_stock_objects[index]) {
        u32 h = g_stock_objects[index];
        mew4g_mutex_unlock(&g_gdi_stock_lock);
        return h;
    }
    switch (index) {
    case 0: // WHITE_BRUSH
        g_stock_objects[index] = make_brush(0xffffff, BS_SOLID);
        break;
    case 1: // LTGRAY_BRUSH
        g_stock_objects[index] = make_brush(0xc0c0c0, BS_SOLID);
        break;
    case 2: // GRAY_BRUSH
        g_stock_objects[index] = make_brush(0x808080, BS_SOLID);
        break;
    case 3: // DKGRAY_BRUSH
        g_stock_objects[index] = make_brush(0x404040, BS_SOLID);
        break;
    case 4: // BLACK_BRUSH
        g_stock_objects[index] = make_brush(0x000000, BS_SOLID);
        break;
    case 5: // NULL_BRUSH
        g_stock_objects[index] = make_brush(0, BS_NULL);
        break;
    case 6: // WHITE_PEN
        g_stock_objects[index] = make_pen(0xffffff, 1, PS_SOLID);
        break;
    case 7: // BLACK_PEN
        g_stock_objects[index] = make_pen(0x000000, 1, PS_SOLID);
        break;
    case 8: // NULL_PEN
        g_stock_objects[index] = make_pen(0, 1, PS_NULL);
        break;
    case 10: // OEM_FIXED_FONT
    case 11: // ANSI_FIXED_FONT
    case 12: // ANSI_VAR_FONT
    case 13: // SYSTEM_FONT
    case 14: // DEVICE_DEFAULT_FONT
    case 16: // SYSTEM_FIXED_FONT
    case 17: // DEFAULT_GUI_FONT
        if (!g_stock_objects[17])
            g_stock_objects[17] = create_font_handle(12, FW_NORMAL, false, "DejaVu Sans");
        g_stock_objects[index] = g_stock_objects[17];
        break;
    case 15: { // DEFAULT_PALETTE
        PaletteObj* pal = (PaletteObj*)calloc(1, sizeof(PaletteObj));
        if (pal) {
            pal->version = 0x300;
            pal->count = 20;
            u32 h = handle_alloc(HANDLE_PALETTE, pal);
            if (!h) free(pal);
            else g_stock_objects[index] = h;
        }
        break;
    }
    case 18: // DC_BRUSH
        g_stock_objects[index] = make_brush(0xffffff, BS_SOLID);
        break;
    case 19: // DC_PEN
        g_stock_objects[index] = make_pen(0x000000, 1, PS_SOLID);
        break;
    default:
        mew4g_mutex_unlock(&g_gdi_stock_lock);
        return 0;
    }
    u32 h = g_stock_objects[index];
    mew4g_mutex_unlock(&g_gdi_stock_lock);
    return h;
}

static inline void draw_line(Surface* s, i32 x0, i32 y0, i32 x1, i32 y1, u32 color,
                             const RECT* clip = nullptr) {
    u32 argb = colorref_to_argb(color);
    i32 dx = x1 > x0 ? x1 - x0 : x0 - x1;
    i32 sx = x0 < x1 ? 1 : -1;
    i32 dy = y1 > y0 ? y0 - y1 : y1 - y0;
    i32 sy = y0 < y1 ? 1 : -1;
    i32 err = dx + dy;
    for (;;) {
        if (!clip || (x0 >= clip->left && x0 < clip->right &&
                      y0 >= clip->top && y0 < clip->bottom))
            put_pixel(s, x0, y0, argb);
        if (x0 == x1 && y0 == y1)
            break;
        i32 e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

BOOL MEW4GAPI MoveToEx(u32 hdc, i32 x, i32 y, POINT* old) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return FALSE_;
    if (old) {
        old->x = dc->cur_x;
        old->y = dc->cur_y;
    }
    dc->cur_x = x;
    dc->cur_y = y;
    return TRUE_;
}

BOOL MEW4GAPI LineTo(u32 hdc, i32 x, i32 y) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->surface)
        return FALSE_;
    u32 color = dc->pen ? dc->pen->color : 0;
    const RECT* clip = dc->has_clip ? &dc->clip : nullptr;
    if (!dc->pen || dc->pen->style != PS_NULL)
        draw_line(dc->surface, dc->cur_x, dc->cur_y, x, y, color, clip);
    dc->cur_x = x;
    dc->cur_y = y;
    return TRUE_;
}

BOOL MEW4GAPI Rectangle(u32 hdc, i32 left, i32 top, i32 right, i32 bottom) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->surface)
        return FALSE_;
    RECT r = {left, top, right, bottom};
    RECT fill = r;
    if (dc_clip_span(dc, &fill) && (!dc->brush || dc->brush->style != BS_NULL))
        fill_rect(dc->surface, fill, colorref_to_argb(dc->brush ? dc->brush->color : 0xffffffu));
    u32 color = dc->pen ? dc->pen->color : 0;
    const RECT* clip = dc->has_clip ? &dc->clip : nullptr;
    if (!dc->pen || dc->pen->style != PS_NULL) {
        if (right > left && bottom > top) {
            i32 r1 = right - 1;
            i32 b1 = bottom - 1;
            draw_line(dc->surface, left, top, r1, top, color, clip);
            draw_line(dc->surface, r1, top, r1, b1, color, clip);
            draw_line(dc->surface, r1, b1, left, b1, color, clip);
            draw_line(dc->surface, left, b1, left, top, color, clip);
        }
    }
    return TRUE_;
}

BOOL MEW4GAPI Ellipse(u32 hdc, i32 left, i32 top, i32 right, i32 bottom) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->surface)
        return FALSE_;
    i32 cx = (left + right) / 2;
    i32 cy = (top + bottom) / 2;
    i32 rx = (right - left) / 2;
    i32 ry = (bottom - top) / 2;
    u32 fill = colorref_to_argb(dc->brush ? dc->brush->color : 0xffffffu);
    u32 border = colorref_to_argb(dc->pen ? dc->pen->color : 0);
    bool has_fill = !dc->brush || dc->brush->style != BS_NULL;
    bool has_border = !dc->pen || dc->pen->style != PS_NULL;
    for (i32 y = top; y <= bottom; y++) {
        for (i32 x = left; x <= right; x++) {
            if (!dc_clip_point(dc, x, y))
                continue;
            i64 dx = x - cx, dy = y - cy;
            if (rx <= 0 || ry <= 0)
                continue;
            i64 v = (dx * dx) * (ry * ry) + (dy * dy) * (rx * rx);
            i64 edge = (i64)rx * rx * ry * ry;
            if (v <= edge) {
                bool near_edge = false;
                if (has_border) {
                    i64 nx = dx + (dx > 0 ? 1 : -1);
                    i64 ny = dy + (dy > 0 ? 1 : -1);
                    near_edge = ((nx * nx) * (ry * ry) + (dy * dy) * (rx * rx) > edge) ||
                                ((dx * dx) * (ry * ry) + (ny * ny) * (rx * rx) > edge);
                }
                if (near_edge)
                    put_pixel(dc->surface, x, y, border);
                else if (has_fill)
                    put_pixel(dc->surface, x, y, fill);
            }
        }
    }
    return TRUE_;
}

u32 MEW4GAPI GetSysColor(i32 index);

i32 MEW4GAPI FillRect(u32 hdc, const RECT* rect, u32 hbrush) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->surface || !rect)
        return FALSE_;
    u32 color = 0;
    if (hbrush >= 1u && hbrush <= 31u) {
        // System color pseudo-handle (HBRUSH)(COLOR_* + 1).
        color = GetSysColor((i32)(hbrush - 1u));
    } else {
        BrushObj* b = brush_from_handle(hbrush);
        if (!b)
            return FALSE_;
        if (b->style == BS_NULL)
            return TRUE_;
        color = b->color;
    }
    RECT r = *rect;
    if (dc_clip_span(dc, &r))
        fill_rect(dc->surface, r, colorref_to_argb(color));
    return TRUE_;
}

i32 MEW4GAPI FrameRect(u32 hdc, const RECT* rect, u32 hbrush) {
    DcObj* dc = dc_from_handle(hdc);
    BrushObj* b = brush_from_handle(hbrush);
    if (!dc || !dc->surface || !rect || !b)
        return FALSE_;
    u32 col = colorref_to_argb(b->color);
    RECT top = {rect->left, rect->top, rect->right, rect->top + 1};
    RECT bottom = {rect->left, rect->bottom - 1, rect->right, rect->bottom};
    RECT left = {rect->left, rect->top, rect->left + 1, rect->bottom};
    RECT right = {rect->right - 1, rect->top, rect->right, rect->bottom};
    fill_rect(dc->surface, top, col);
    fill_rect(dc->surface, bottom, col);
    fill_rect(dc->surface, left, col);
    fill_rect(dc->surface, right, col);
    return TRUE_;
}

BOOL MEW4GAPI PatBlt(u32 hdc, i32 x, i32 y, i32 w, i32 h, u32 rop);

// BitBlt clips on the destination DC only, like Windows. The rectangle is
// intersected up front so the per-pixel loop can walk a clipped span.
BOOL MEW4GAPI BitBlt(u32 hdcDest, i32 x, i32 y, i32 w, i32 h, u32 hdcSrc, i32 sx, i32 sy,
                   u32 rop) {
    if (rop == BLACKNESS || rop == WHITENESS || rop == PATCOPY_ || rop == PATINVERT_ ||
        rop == DSTINVERT_)
        return PatBlt(hdcDest, x, y, w, h, rop);
    DcObj* dst = dc_from_handle(hdcDest);
    DcObj* src = dc_from_handle(hdcSrc);
    if (!dst || !dst->surface || !src || !src->surface)
        return FALSE_;
    RECT span = {x, y, x + w, y + h};
    if (!dc_clip_span(dst, &span))
        return TRUE_;
    bool overlap = (dst->surface == src->surface);
    bool rev_y = overlap && (y > sy);
    bool rev_x = overlap && (y == sy && x > sx);
    i32 y_start = rev_y ? (span.bottom - 1) : span.top;
    i32 y_end = rev_y ? (span.top - 1) : span.bottom;
    i32 y_step = rev_y ? -1 : 1;
    i32 x_start = rev_x ? (span.right - 1) : span.left;
    i32 x_end = rev_x ? (span.left - 1) : span.right;
    i32 x_step = rev_x ? -1 : 1;
    for (i32 dy = y_start; dy != y_end; dy += y_step) {
        i32 row = dy - y;
        for (i32 dx = x_start; dx != x_end; dx += x_step) {
            i32 col = dx - x;
            i32 sxx = sx + col;
            i32 syy = sy + row;
            if (dx < 0 || dy < 0 || dx >= dst->surface->width || dy >= dst->surface->height)
                continue;
            if (sxx < 0 || syy < 0 || sxx >= src->surface->width ||
                syy >= src->surface->height)
                continue;
            u32 sp = get_pixel(src->surface, sxx, syy);
            u32 dp = get_pixel(dst->surface, dx, dy);
            switch (rop) {
            case SRCAND: dp &= sp; break;
            case SRCINVERT: dp ^= sp; break;
            case SRCPAINT: dp |= sp; break;
            default: dp = sp; break;
            }
            put_pixel(dst->surface, dx, dy, dp);
        }
    }
    return TRUE_;
}

BOOL MEW4GAPI StretchBlt(u32 hdcDest, i32 x, i32 y, i32 w, i32 h, u32 hdcSrc, i32 sx, i32 sy,
                       i32 sw, i32 sh, u32 rop) {
    DcObj* dst = dc_from_handle(hdcDest);
    DcObj* src = dc_from_handle(hdcSrc);
    if (!dst || !dst->surface || !src || !src->surface || w <= 0 || h <= 0)
        return FALSE_;
    RECT span = {x, y, x + w, y + h};
    if (!dc_clip_span(dst, &span))
        return TRUE_;
    for (i32 dy = span.top; dy < span.bottom; dy++) {
        i32 row = dy - y;
        i32 syy = sy + (i32)((i64)row * sh / h);
        for (i32 dx = span.left; dx < span.right; dx++) {
            i32 col = dx - x;
            i32 sxx = sx + (i32)((i64)col * sw / w);
            if (dx < 0 || dy < 0 || dx >= dst->surface->width || dy >= dst->surface->height)
                continue;
            if (sxx < 0 || syy < 0 || sxx >= src->surface->width ||
                syy >= src->surface->height)
                continue;
            u32 sp = get_pixel(src->surface, sxx, syy);
            put_pixel(dst->surface, dx, dy,
                      (rop == BLACKNESS) ? 0xff000000u : (rop == WHITENESS) ? 0xffffffffu : sp);
        }
    }
    return TRUE_;
}

// PatBlt paints with the brush selected into the DC (not the background
// colour), combined with the destination by the pattern ROP.
BOOL MEW4GAPI PatBlt(u32 hdc, i32 x, i32 y, i32 w, i32 h, u32 rop) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->surface)
        return FALSE_;
    RECT r = {x, y, x + w, y + h};
    if (!dc_clip_span(dc, &r))
        return TRUE_;
    if (rop == BLACKNESS) {
        fill_rect(dc->surface, r, 0xff000000u);
    } else if (rop == WHITENESS) {
        fill_rect(dc->surface, r, 0xffffffffu);
    } else if (rop == DSTINVERT_) {
        for (i32 yy = r.top; yy < r.bottom; yy++)
            for (i32 xx = r.left; xx < r.right; xx++)
                put_pixel(dc->surface, xx, yy, ~get_pixel(dc->surface, xx, yy) | 0xff000000u);
    } else {
        u32 brush = colorref_to_argb(dc->brush ? dc->brush->color : dc->bk_color);
        if (rop == PATINVERT_) {
            for (i32 yy = r.top; yy < r.bottom; yy++)
                for (i32 xx = r.left; xx < r.right; xx++)
                    put_pixel(dc->surface, xx, yy,
                              (get_pixel(dc->surface, xx, yy) ^ brush) | 0xff000000u);
        } else {
            fill_rect(dc->surface, r, brush); // PATCOPY (and unknown ROPs)
        }
    }
    return TRUE_;
}


u32 MEW4GAPI CreateHatchBrush(i32 style, u32 color) {
    return make_brush(color & 0xffffff, style ? 0x2u : BS_SOLID);
}

u32 MEW4GAPI CreatePatternBrush(u32 hbm) {
    if (!bitmap_from_handle(hbm))
        return 0;
    return make_brush(0x808080, BS_SOLID);
}

u32 MEW4GAPI ExtCreatePen(u32 style, i32 width, const LOGBRUSH* brush, u32 count,
                          const u32* dashes) {
    (void)count; (void)dashes;
    u32 color = brush ? brush->lbColor : 0;
    return make_pen(color & 0xffffff, width ? width : 1, style & 0x0fu);
}

// ---------------------------------------------------------------------------
// Extra drawing primitives
// ---------------------------------------------------------------------------

static void draw_ellipse_arc_(DcObj* dc, i32 l, i32 t, i32 r, i32 b, i32 start,
                              i32 end, bool to_center) {
    if (!dc || !dc->surface)
        return;
    i32 cx = (l + r) / 2, cy = (t + b) / 2;
    i32 rx = (r - l) / 2, ry = (b - t) / 2;
    if (rx <= 0 || ry <= 0)
        return;
    u32 color = dc->pen ? dc->pen->color : 0;
    i32 steps = 180;
    i32 px = 0, py = 0;
    for (i32 i = 0; i <= steps; i++) {
        i32 a16 = start + ((end - start) * i) / steps;
        // Angles are 1/16 degree in Windows, measured counter-clockwise.
        double a = (double)a16 * 3.14159265358979 / 2880.0;
        i32 x = cx + (i32)(rx * __builtin_cos(a));
        i32 y = cy - (i32)(ry * __builtin_sin(a));
        if (i && (!dc->pen || dc->pen->style != PS_NULL))
            draw_line(dc->surface, px, py, x, y, color);
        px = x;
        py = y;
    }
    if (to_center && (!dc->pen || dc->pen->style != PS_NULL)) {
        draw_line(dc->surface, cx, cy, px, py, color);
        i32 a16 = start;
        double a = (double)a16 * 3.14159265358979 / 2880.0;
        draw_line(dc->surface, cx, cy, cx + (i32)(rx * __builtin_cos(a)),
                  cy - (i32)(ry * __builtin_sin(a)), color);
    }
}

BOOL MEW4GAPI Arc(u32 hdc, i32 l, i32 t, i32 r, i32 b, i32 xs, i32 ys,
                  i32 xe, i32 ye) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->surface)
        return FALSE_;
    i32 cx = (l + r) / 2, cy = (t + b) / 2;
    i32 rx = (r - l) / 2, ry = (b - t) / 2;
    if (rx == 0 || ry == 0)
        return TRUE_;
    // Convert the two points to 1/16-degree angles on the arc.
    i32 sa = (i32)(__builtin_atan2((double)(cy - ys) / ry, (double)(xs - cx) / rx) *
                   2880.0 / 3.14159265358979);
    i32 ea = (i32)(__builtin_atan2((double)(cy - ye) / ry, (double)(xe - cx) / rx) *
                   2880.0 / 3.14159265358979);
    draw_ellipse_arc_(dc, l, t, r, b, sa, ea, false);
    return TRUE_;
}

BOOL MEW4GAPI Pie(u32 hdc, i32 l, i32 t, i32 r, i32 b, i32 xs, i32 ys,
                  i32 xe, i32 ye) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->surface)
        return FALSE_;
    i32 cx = (l + r) / 2, cy = (t + b) / 2;
    i32 rx = (r - l) / 2, ry = (b - t) / 2;
    if (rx == 0 || ry == 0)
        return TRUE_;
    i32 sa = (i32)(__builtin_atan2((double)(cy - ys) / ry, (double)(xs - cx) / rx) *
                   2880.0 / 3.14159265358979);
    i32 ea = (i32)(__builtin_atan2((double)(cy - ye) / ry, (double)(xe - cx) / rx) *
                   2880.0 / 3.14159265358979);
    draw_ellipse_arc_(dc, l, t, r, b, sa, ea, true);
    return TRUE_;
}

BOOL MEW4GAPI RoundRect(u32 hdc, i32 l, i32 t, i32 r, i32 b, i32 ew, i32 eh) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->surface)
        return FALSE_;
    if (ew <= 0) ew = 8;
    if (eh <= 0) eh = 8;
    if (ew * 2 > r - l) ew = (r - l) / 2;
    if (eh * 2 > b - t) eh = (b - t) / 2;
    RECT body = {l + ew / 2, t, r - ew / 2, b};
    if (!dc->brush || dc->brush->style != BS_NULL)
        fill_rect(dc->surface, body, colorref_to_argb(dc->brush ? dc->brush->color : 0xffffffu));
    u32 color = dc->pen ? dc->pen->color : 0;
    if (!dc->pen || dc->pen->style != PS_NULL) {
        draw_line(dc->surface, l + ew / 2, t, r - ew / 2, t, color);
        draw_line(dc->surface, l + ew / 2, b - 1, r - ew / 2, b - 1, color);
        draw_line(dc->surface, l, t + eh / 2, l, b - eh / 2, color);
        draw_line(dc->surface, r - 1, t + eh / 2, r - 1, b - eh / 2, color);
        draw_ellipse_arc_(dc, l, t, l + ew, t + eh, 1440, 2880, false);
        draw_ellipse_arc_(dc, r - ew, t, r, t + eh, 0, 1440, false);
        draw_ellipse_arc_(dc, r - ew, b - eh, r, b, 2880, 4320, false);
        draw_ellipse_arc_(dc, l, b - eh, l + ew, b, 4320, 5760, false);
    }
    return TRUE_;
}

BOOL MEW4GAPI Polygon(u32 hdc, const POINT* pts, i32 count) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->surface || !pts || count < 2)
        return FALSE_;
    if (!dc->brush || dc->brush->style != BS_NULL) {
        RegionObj tmp = {};
        region_from_polygon(&tmp, pts, (u32)count);
        u32 color = colorref_to_argb(dc->brush ? dc->brush->color : 0xffffffu);
        for (u32 i = 0; i < tmp.count; i++)
            fill_rect(dc->surface, tmp.rects[i], color);
    }
    u32 color = dc->pen ? dc->pen->color : 0;
    if (!dc->pen || dc->pen->style != PS_NULL) {
        for (i32 i = 0; i < count; i++) {
            const POINT& a = pts[i];
            const POINT& b = pts[(i + 1) % count];
            draw_line(dc->surface, a.x, a.y, b.x, b.y, color);
        }
    }
    return TRUE_;
}

BOOL MEW4GAPI Polyline(u32 hdc, const POINT* pts, i32 count) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->surface || !pts || count < 2)
        return FALSE_;
    u32 color = dc->pen ? dc->pen->color : 0;
    if (dc->pen && dc->pen->style == PS_NULL)
        return TRUE_;
    for (i32 i = 0; i + 1 < count; i++)
        draw_line(dc->surface, pts[i].x, pts[i].y, pts[i + 1].x, pts[i + 1].y, color);
    return TRUE_;
}

BOOL MEW4GAPI PolyBezier(u32 hdc, const POINT* pts, u32 count) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->surface || !pts || count < 4)
        return FALSE_;
    u32 color = dc->pen ? dc->pen->color : 0;
    if (dc->pen && dc->pen->style == PS_NULL)
        return TRUE_;
    for (u32 i = 0; i + 3 < count; i += 3) {
        const POINT& p0 = pts[i];
        const POINT& p1 = pts[i + 1];
        const POINT& p2 = pts[i + 2];
        const POINT& p3 = pts[i + 3];
        i32 px = p0.x, py = p0.y;
        for (i32 s = 1; s <= 32; s++) {
            double t = (double)s / 32.0;
            double mt = 1.0 - t;
            double x = mt * mt * mt * p0.x + 3 * mt * mt * t * p1.x +
                       3 * mt * t * t * p2.x + t * t * t * p3.x;
            double y = mt * mt * mt * p0.y + 3 * mt * mt * t * p1.y +
                       3 * mt * t * t * p2.y + t * t * t * p3.y;
            i32 nx = (i32)x, ny = (i32)y;
            draw_line(dc->surface, px, py, nx, ny, color);
            px = nx;
            py = ny;
        }
    }
    return TRUE_;
}

BOOL MEW4GAPI PolyPolygon(u32 hdc, const POINT* pts, const i32* counts, i32 polygons) {
    if (!pts || !counts || polygons <= 0)
        return FALSE_;
    i32 at = 0;
    for (i32 i = 0; i < polygons; i++) {
        i32 n = counts[i];
        if (n > 0)
            Polygon(hdc, pts + at, n);
        at += n;
    }
    return TRUE_;
}

BOOL MEW4GAPI ExtFloodFill(u32 hdc, i32 x, i32 y, u32 color, u32 fill_type) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->surface)
        return FALSE_;
    Surface* s = dc->surface;
    if (x < 0 || y < 0 || x >= s->width || y >= s->height)
        return FALSE_;
    u32 target = get_pixel(s, x, y);
    u32 new_color = colorref_to_argb(color);
    if (target == new_color)
        return TRUE_;
    if (fill_type == FLOODFILLSURFACE && target != new_color &&
        fill_type != FLOODFILLBORDER) {
        // Surface fill targets the given color; the check above keeps the
        // common case (matching target) moving.
    }
    if (fill_type == FLOODFILLBORDER && target == new_color)
        return TRUE_;
    const i32 cap = 1 << 16;
    POINT* stack = (POINT*)malloc(sizeof(POINT) * (usize)cap);
    if (!stack)
        return FALSE_;
    i32 sp = 0;
    stack[sp].x = x;
    stack[sp].y = y;
    sp++;
    i32 budget = 4 << 20;
    while (sp > 0 && budget-- > 0) {
        POINT p = stack[--sp];
        if (p.x < 0 || p.y < 0 || p.x >= s->width || p.y >= s->height)
            continue;
        if (get_pixel(s, p.x, p.y) != target)
            continue;
        put_pixel(s, p.x, p.y, new_color);
        if (sp + 4 < cap) {
            stack[sp].x = p.x + 1; stack[sp].y = p.y; sp++;
            stack[sp].x = p.x - 1; stack[sp].y = p.y; sp++;
            stack[sp].x = p.x; stack[sp].y = p.y + 1; sp++;
            stack[sp].x = p.x; stack[sp].y = p.y - 1; sp++;
        }
    }
    free(stack);
    return TRUE_;
}

bool gdi_draw_bitmap(u32 hdc, u32 hbm, i32 x, i32 y, i32 w, i32 h) {
    DcObj* dc = dc_from_handle(hdc);
    BitmapObj* b = bitmap_from_handle(hbm);
    if (!dc || !dc->surface || !b || !b->surface)
        return false;
    Surface* d = dc->surface;
    Surface* s = b->surface;
    if (w <= 0) w = s->width;
    if (h <= 0) h = s->height;
    for (i32 row = 0; row < h; row++) {
        i32 sy = (h == s->height) ? row : (row * s->height) / h;
        for (i32 col = 0; col < w; col++) {
            i32 sx = (w == s->width) ? col : (col * s->width) / w;
            if (sx < 0 || sy < 0 || sx >= s->width || sy >= s->height)
                continue;
            u32 p = get_pixel(s, sx, sy);
            if ((p >> 24) == 0)
                continue;
            put_pixel(d, x + col, y + row, p | 0xff000000u);
        }
    }
    return true;
}

bool gdi_draw_focus_rect(u32 hdc, const RECT* r) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->surface || !r)
        return false;
    u32 color = colorref_to_argb(dc->text_color ^ 0xffffffu);
    for (i32 x = r->left; x < r->right; x += 2) {
        put_pixel(dc->surface, x, r->top, color);
        put_pixel(dc->surface, x, r->bottom - 1, color);
    }
    for (i32 y = r->top; y < r->bottom; y += 2) {
        put_pixel(dc->surface, r->left, y, color);
        put_pixel(dc->surface, r->right - 1, y, color);
    }
    return true;
}

bool gdi_draw_edge(u32 hdc, const RECT* r, u32 edge, u32 flags) {
    (void)flags;
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->surface || !r)
        return false;
    u32 light = 0xffffffffu, dark = 0xff404040u;
    bool raised_outer = (edge & 1) != 0;
    bool sunken_outer = (edge & 2) != 0;
    bool raised_inner = (edge & 4) != 0;
    bool sunken_inner = (edge & 8) != 0;
    u32 tl = (raised_outer || raised_inner) ? light : dark;
    u32 br = (sunken_outer || sunken_inner) ? light : dark;
    if (sunken_outer || sunken_inner) {
        u32 t = tl; tl = br; br = t;
    }
    RECT top = {r->left, r->top, r->right, r->top + 1};
    RECT left = {r->left, r->top, r->left + 1, r->bottom};
    RECT bottom = {r->left, r->bottom - 1, r->right, r->bottom};
    RECT right = {r->right - 1, r->top, r->right, r->bottom};
    fill_rect(dc->surface, top, tl);
    fill_rect(dc->surface, left, tl);
    fill_rect(dc->surface, bottom, br);
    fill_rect(dc->surface, right, br);
    return true;
}

bool gdi_draw_frame_control(u32 hdc, const RECT* r, u32 type, u32 state) {
    if (!r)
        return false;
    u32 edge = 1 | 4; // EDGE_RAISED
    if (type == 4 && (state & 0x10)) // DFC_BUTTON + DFCS_BUTTONPUSH
        edge = (state & 0x1) ? (2 | 8) : (1 | 4);
    return gdi_draw_edge(hdc, r, edge, 0);
}

BOOL MEW4GAPI gdi_draw_edge_proc(u32 hdc, const RECT* r, u32 edge, u32 flags) {
    return gdi_draw_edge(hdc, r, edge, flags) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI gdi_draw_focus_rect_proc(u32 hdc, const RECT* r) {
    return gdi_draw_focus_rect(hdc, r) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI gdi_draw_frame_control_proc(u32 hdc, const RECT* r, u32 type, u32 state) {
    return gdi_draw_frame_control(hdc, r, type, state) ? TRUE_ : FALSE_;
}

u32 MEW4GAPI CreatePenIndirect(const void* pen) {
    if (!pen)
        return 0;
    const u8* p = (const u8*)pen;
    u32 style = *(const u32*)p;
    i32 width = *(const i32*)(p + 4);
    u32 color = *(const u32*)(p + 12);
    return CreatePen((i32)style, width > 0 ? width : 1, color);
}

u32 MEW4GAPI CreateDIBPatternBrushPt(const void* packed, u32 usage) {
    (void)packed; (void)usage;
    return CreateSolidBrush(0);
}

u32 MEW4GAPI PolyBezierTo(u32 hdc, const POINT* pts, u32 count) {
    return PolyBezier(hdc, pts, count) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI PolylineTo(u32 hdc, const POINT* pts, u32 count) {
    return Polyline(hdc, pts, (i32)count);
}

BOOL MEW4GAPI PolyDraw(u32 hdc, const POINT* pts, const u8* types, i32 count) {
    (void)types;
    return Polyline(hdc, pts, count);
}

i32 MEW4GAPI SetArcDirection(u32 hdc, i32 direction) {
    (void)hdc;
    (void)direction;
    return 1;
}

BOOL MEW4GAPI ArcTo(u32 hdc, i32 l, i32 t, i32 r, i32 b, i32 xs, i32 ys, i32 xe, i32 ye) {
    return Arc(hdc, l, t, r, b, xs, ys, xe, ye);
}

BOOL MEW4GAPI PlgBlt(u32 dst, const POINT* dst_pts, u32 src, i32 sx, i32 sy, i32 sw, i32 sh,
                     u32 mask, i32 mx, i32 my) {
    (void)mask; (void)mx; (void)my;
    if (!dst_pts)
        return FALSE_;
    i32 dx = dst_pts[0].x;
    i32 dy = dst_pts[0].y;
    i32 dw = dst_pts[1].x - dst_pts[0].x;
    i32 dh = dst_pts[2].y - dst_pts[0].y;
    if (dw <= 0) dw = sw;
    if (dh <= 0) dh = sh;
    return StretchBlt(dst, dx, dy, dw, dh, src, sx, sy, sw, sh, SRCCOPY);
}
