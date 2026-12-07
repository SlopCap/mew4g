#include "win32/gdi/gdi_internal.h"

// ---------------------------------------------------------------------------
// Regions
// ---------------------------------------------------------------------------

struct Span_ {
    i32 l, r;
};

static bool rect_is_empty_(const RECT& r) {
    return r.right <= r.left || r.bottom <= r.top;
}

static u32 region_spans_y(const RegionObj* reg, i32 y, Span_* out, u32 cap) {
    u32 n = 0;
    for (u32 i = 0; i < reg->count && n < cap; i++) {
        const RECT& r = reg->rects[i];
        if (y < r.top || y >= r.bottom || r.right <= r.left)
            continue;
        out[n].l = r.left;
        out[n].r = r.right;
        n++;
    }
    for (u32 i = 1; i < n; i++) {
        Span_ k = out[i];
        u32 j = i;
        while (j > 0 && out[j - 1].l > k.l) {
            out[j] = out[j - 1];
            j--;
        }
        out[j] = k;
    }
    u32 m = 0;
    for (u32 i = 0; i < n; i++) {
        if (m && out[i].l <= out[m - 1].r) {
            if (out[i].r > out[m - 1].r)
                out[m - 1].r = out[i].r;
        } else {
            out[m++] = out[i];
        }
    }
    return m;
}

static void region_bounds_(const RegionObj* reg, RECT* out) {
    out->left = out->top = 0x7fffffff;
    out->right = out->bottom = -0x7fffffff;
    for (u32 i = 0; i < reg->count; i++) {
        const RECT& r = reg->rects[i];
        if (rect_is_empty_(r))
            continue;
        if (r.left < out->left) out->left = r.left;
        if (r.top < out->top) out->top = r.top;
        if (r.right > out->right) out->right = r.right;
        if (r.bottom > out->bottom) out->bottom = r.bottom;
    }
    if (out->left > out->right) {
        out->left = out->top = out->right = out->bottom = 0;
    }
}

static void region_add_row_(RegionObj* reg, const Span_* spans, u32 n, i32 y,
                            Span_* prev, u32* prev_n) {
    if (reg->count + n > ARRAY_SIZE(reg->rects)) {
        // Saturate rather than overflow: the bounding box is still correct.
        return;
    }
    bool same = (*prev_n == n);
    for (u32 i = 0; same && i < n; i++)
        same = prev[i].l == spans[i].l && prev[i].r == spans[i].r;
    if (same && reg->count >= n) {
        for (u32 i = 0; i < n; i++)
            reg->rects[reg->count - n + i].bottom = y + 1;
    } else {
        for (u32 i = 0; i < n; i++) {
            RECT r = {spans[i].l, y, spans[i].r, y + 1};
            reg->rects[reg->count++] = r;
        }
    }
    for (u32 i = 0; i < n; i++)
        prev[i] = spans[i];
    *prev_n = n;
}

void region_from_polygon(RegionObj* reg, const POINT* pts, u32 n) {
    reg->count = 0;
    if (!pts || n < 3)
        return;
    i32 top = pts[0].y, bottom = pts[0].y;
    for (u32 i = 1; i < n; i++) {
        if (pts[i].y < top) top = pts[i].y;
        if (pts[i].y > bottom) bottom = pts[i].y;
    }
    i32 xs[64];
    Span_ prev[64], spans[64];
    u32 prev_n = 0;
    for (i32 y = top; y < bottom; y++) {
        u32 nx = 0;
        for (u32 i = 0; i < n && nx < ARRAY_SIZE(xs); i++) {
            const POINT& a = pts[i];
            const POINT& b = pts[(i + 1) % n];
            if ((a.y <= y && b.y > y) || (b.y <= y && a.y > y)) {
                i64 dy = (i64)b.y - a.y;
                xs[nx++] = (i32)(a.x + ((i64)(y - a.y) * ((i64)b.x - a.x)) / dy);
            }
        }
        for (u32 i = 1; i < nx; i++) {
            i32 k = xs[i];
            u32 j = i;
            while (j > 0 && xs[j - 1] > k) {
                xs[j] = xs[j - 1];
                j--;
            }
            xs[j] = k;
        }
        u32 ns = 0;
        for (u32 i = 0; i + 1 < nx; i += 2) {
            if (xs[i + 1] > xs[i]) {
                spans[ns].l = xs[i];
                spans[ns].r = xs[i + 1];
                ns++;
            }
        }
        region_add_row_(reg, spans, ns, y, prev, &prev_n);
    }
}

u32 MEW4GAPI CreateRectRgn(i32 l, i32 t, i32 r, i32 b) {
    RegionObj* reg = (RegionObj*)calloc(1, sizeof(RegionObj));
    if (!reg)
        return 0;
    if (!(r <= l || b <= t)) {
        reg->rects[0].left = l;
        reg->rects[0].top = t;
        reg->rects[0].right = r;
        reg->rects[0].bottom = b;
        reg->count = 1;
    }
    u32 h = handle_alloc(HANDLE_REGION, reg);
    if (!h) {
        free(reg);
        return 0;
    }
    return h;
}

u32 MEW4GAPI CreateRectRgnIndirect(const RECT* rc) {
    if (!rc)
        return 0;
    return CreateRectRgn(rc->left, rc->top, rc->right, rc->bottom);
}

u32 MEW4GAPI CreatePolygonRgn(const POINT* pts, i32 count, i32 mode) {
    (void)mode;
    RegionObj* reg = (RegionObj*)calloc(1, sizeof(RegionObj));
    if (!reg)
        return 0;
    if (pts && count > 0)
        region_from_polygon(reg, pts, (u32)count);
    u32 h = handle_alloc(HANDLE_REGION, reg);
    if (!h) {
        free(reg);
        return 0;
    }
    return h;
}

u32 MEW4GAPI ExtCreateRegion(const void* xform, u32 bytes, const void* data) {
    (void)xform;
    RegionObj* reg = (RegionObj*)calloc(1, sizeof(RegionObj));
    if (!reg)
        return 0;
    if (data && bytes >= 32) {
        const u8* p = (const u8*)data;
        u32 head = *(const u32*)(p + 0);
        if (head < 32) head = 32;
        if (head <= bytes) {
            u32 count = *(const u32*)(p + 8);
            u32 avail = (bytes - head) / (u32)sizeof(RECT);
            if (count > avail)
                count = avail;
            if (count > ARRAY_SIZE(reg->rects))
                count = ARRAY_SIZE(reg->rects);
            if (count) {
                memcpy(reg->rects, p + head, (usize)count * sizeof(RECT));
                reg->count = count;
            }
        }
    }
    u32 h = handle_alloc(HANDLE_REGION, reg);
    if (!h) {
        free(reg);
        return 0;
    }
    return h;
}

static u32 spans_union_(const Span_* a, u32 na, const Span_* b, u32 nb, Span_* out) {
    Span_ all[128];
    u32 n = 0;
    for (u32 i = 0; i < na && n < ARRAY_SIZE(all); i++) all[n++] = a[i];
    for (u32 i = 0; i < nb && n < ARRAY_SIZE(all); i++) all[n++] = b[i];
    for (u32 i = 1; i < n; i++) {
        Span_ k = all[i];
        u32 j = i;
        while (j > 0 && all[j - 1].l > k.l) { all[j] = all[j - 1]; j--; }
        all[j] = k;
    }
    u32 m = 0;
    for (u32 i = 0; i < n; i++) {
        if (m && all[i].l <= all[m - 1].r) {
            if (all[i].r > all[m - 1].r) all[m - 1].r = all[i].r;
        } else {
            out[m++] = all[i];
        }
    }
    return m;
}

static u32 spans_and_(const Span_* a, u32 na, const Span_* b, u32 nb, Span_* out) {
    u32 n = 0;
    for (u32 i = 0; i < na; i++) {
        for (u32 j = 0; j < nb; j++) {
            i32 l = a[i].l > b[j].l ? a[i].l : b[j].l;
            i32 r = a[i].r < b[j].r ? a[i].r : b[j].r;
            if (r > l && n < 64) out[n].l = l, out[n].r = r, n++;
        }
    }
    return n;
}

static u32 spans_diff_(const Span_* a, u32 na, const Span_* b, u32 nb, Span_* out) {
    u32 n = 0;
    for (u32 i = 0; i < na; i++) {
        Span_ cur = a[i];
        for (u32 j = 0; j < nb && cur.r > cur.l; j++) {
            if (b[j].r <= cur.l || b[j].l >= cur.r)
                continue;
            if (b[j].l > cur.l && n < 64) {
                out[n].l = cur.l;
                out[n].r = b[j].l;
                n++;
            }
            if (b[j].r > cur.l)
                cur.l = b[j].r;
        }
        if (cur.r > cur.l && n < 64) out[n++] = cur;
    }
    return n;
}

i32 MEW4GAPI CombineRgn(u32 dst, u32 src1, u32 src2, i32 mode) {
    RegionObj* d = region_from_handle(dst);
    if (!d)
        return RGN_ERROR;
    RegionObj* a = region_from_handle(src1);
    RegionObj* b = (mode == RGN_COPY) ? nullptr : region_from_handle(src2);
    RegionObj tmp = {};
    if (!a && !b) {
        *d = tmp;
        return RGN_NULL;
    }
    RECT ba = {0, 0, 0, 0}, bb = {0, 0, 0, 0};
    if (a) region_bounds_(a, &ba);
    if (b) region_bounds_(b, &bb);
    i32 top = -0x7fffffff, bottom = 0x7fffffff;
    if (a) { top = ba.top; bottom = ba.bottom; }
    if (b) {
        if (b == a) { /* same region: bounds already applied */ }
        i32 t2 = bb.top < top ? bb.top : top;
        i32 b2 = bb.bottom > bottom ? bb.bottom : bottom;
        if (a) { top = t2; bottom = b2; }
        else { top = bb.top; bottom = bb.bottom; }
    }
    if (top >= bottom) {
        *d = tmp;
        return RGN_NULL;
    }
    Span_ sa[64], sb[64], so[128], prev[128];
    u32 prev_n = 0;
    for (i32 y = top; y < bottom; y++) {
        u32 na = a ? region_spans_y(a, y, sa, 64) : 0;
        u32 nb = b ? region_spans_y(b, y, sb, 64) : 0;
        u32 no = 0;
        switch (mode) {
        case RGN_COPY: no = na; for (u32 i = 0; i < na; i++) so[i] = sa[i]; break;
        case RGN_AND: no = spans_and_(sa, na, sb, nb, so); break;
        case RGN_DIFF: no = spans_diff_(sa, na, sb, nb, so); break;
        case RGN_XOR: {
            Span_ t1[64], t2[64];
            u32 n1 = spans_diff_(sa, na, sb, nb, t1);
            u32 n2 = spans_diff_(sb, nb, sa, na, t2);
            no = spans_union_(t1, n1, t2, n2, so);
            break;
        }
        default: no = spans_union_(sa, na, sb, nb, so); break;
        }
        if (no > ARRAY_SIZE(prev))
            no = (u32)ARRAY_SIZE(prev);
        region_add_row_(&tmp, so, no, y, prev, &prev_n);
    }
    *d = tmp;
    if (!d->count)
        return RGN_NULL;
    return d->count == 1 ? RGN_SIMPLE : RGN_COMPLEX;
}

BOOL MEW4GAPI EqualRgn(u32 r1, u32 r2) {
    RegionObj* a = region_from_handle(r1);
    RegionObj* b = region_from_handle(r2);
    if (!a || !b)
        return FALSE_;
    if (a->count != b->count)
        return FALSE_;
    for (u32 i = 0; i < a->count; i++) {
        const RECT& x = a->rects[i];
        const RECT& y = b->rects[i];
        if (x.left != y.left || x.top != y.top || x.right != y.right ||
            x.bottom != y.bottom)
            return FALSE_;
    }
    return TRUE_;
}

i32 MEW4GAPI OffsetRgn(u32 hrgn, i32 dx, i32 dy) {
    RegionObj* r = region_from_handle(hrgn);
    if (!r)
        return RGN_ERROR;
    for (u32 i = 0; i < r->count; i++) {
        r->rects[i].left += dx;
        r->rects[i].right += dx;
        r->rects[i].top += dy;
        r->rects[i].bottom += dy;
    }
    if (!r->count)
        return RGN_NULL;
    return r->count == 1 ? RGN_SIMPLE : RGN_COMPLEX;
}

u32 MEW4GAPI GetRegionData(u32 hrgn, u32 size, void* data) {
    RegionObj* r = region_from_handle(hrgn);
    if (!r)
        return 0;
    u32 rgn_bytes = (u32)r->count * (u32)sizeof(RECT);
    u32 need = 32 + rgn_bytes;
    if (!data)
        return need;
    if (size < need) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    u8* p = (u8*)data;
    RECT bound;
    region_bounds_(r, &bound);
    *(u32*)(p + 0) = 32; // dwSize = sizeof(RGNDATAHEADER)
    *(u32*)(p + 4) = RDH_RECTANGLES;
    *(u32*)(p + 8) = r->count;
    *(u32*)(p + 12) = rgn_bytes;
    memcpy(p + 16, &bound, sizeof(RECT));
    if (rgn_bytes)
        memcpy(p + 32, r->rects, rgn_bytes);
    return need;
}

i32 MEW4GAPI GetRgnBox(u32 hrgn, RECT* out) {
    RegionObj* r = region_from_handle(hrgn);
    if (!r || !out)
        return RGN_ERROR;
    region_bounds_(r, out);
    if (!r->count)
        return RGN_NULL;
    return r->count == 1 ? RGN_SIMPLE : RGN_COMPLEX;
}

BOOL gdi_region_bounds(u32 hrgn, RECT* out) {
    RegionObj* r = region_from_handle(hrgn);
    if (!r || !out)
        return false;
    region_bounds_(r, out);
    return r->count != 0;
}

void gdi_region_set_rect(u32 hrgn, const RECT* r) {
    RegionObj* reg = region_from_handle(hrgn);
    if (!reg)
        return;
    reg->count = 0;
    if (!r || rect_is_empty_(*r))
        return;
    reg->rects[0] = *r;
    reg->count = 1;
}

BOOL MEW4GAPI PtInRegion(u32 hrgn, i32 x, i32 y) {
    RegionObj* r = region_from_handle(hrgn);
    if (!r)
        return FALSE_;
    for (u32 i = 0; i < r->count; i++) {
        const RECT& rc = r->rects[i];
        if (x >= rc.left && x < rc.right && y >= rc.top && y < rc.bottom)
            return TRUE_;
    }
    return FALSE_;
}

BOOL MEW4GAPI RectInRegion(u32 hrgn, const RECT* rc) {
    RegionObj* r = region_from_handle(hrgn);
    if (!r || !rc)
        return FALSE_;
    i32 l = rc->left < rc->right ? rc->left : rc->right;
    i32 rr = rc->left < rc->right ? rc->right : rc->left;
    i32 t = rc->top < rc->bottom ? rc->top : rc->bottom;
    i32 b = rc->top < rc->bottom ? rc->bottom : rc->top;
    if (l >= rr || t >= b)
        return FALSE_;
    for (u32 i = 0; i < r->count; i++) {
        const RECT& c = r->rects[i];
        if (rr > c.left && l < c.right && b > c.top && t < c.bottom)
            return TRUE_;
    }
    return FALSE_;
}

// ---------------------------------------------------------------------------
// Clip state, mapping and saved DCs
// ---------------------------------------------------------------------------

i32 MEW4GAPI SelectClipRgn(u32 hdc, u32 hrgn) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return RGN_ERROR;
    if (!hrgn) {
        dc->has_clip = false;
        return RGN_SIMPLE;
    }
    RECT b;
    if (!gdi_region_bounds(hrgn, &b)) {
        RECT empty = {0, 0, 0, 0};
        dc->has_clip = true;
        dc->clip = empty;
        return RGN_NULL;
    }
    dc->has_clip = true;
    dc->clip = b;
    return RGN_SIMPLE;
}

i32 MEW4GAPI ExtSelectClipRgn(u32 hdc, u32 hrgn, i32 mode) {
    if (mode == RGN_COPY)
        return SelectClipRgn(hdc, hrgn);
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return RGN_ERROR;
    RECT b;
    bool has_b = hrgn && gdi_region_bounds(hrgn, &b);
    if (mode == RGN_AND) {
        if (!has_b) {
            dc->has_clip = true;
            dc->clip = {0, 0, 0, 0};
            return RGN_NULL;
        }
        if (!dc->has_clip) {
            dc->has_clip = true;
            dc->clip = b;
        } else {
            if (b.left > dc->clip.left) dc->clip.left = b.left;
            if (b.top > dc->clip.top) dc->clip.top = b.top;
            if (b.right < dc->clip.right) dc->clip.right = b.right;
            if (b.bottom < dc->clip.bottom) dc->clip.bottom = b.bottom;
        }
        return rect_is_empty_(dc->clip) ? RGN_NULL : RGN_SIMPLE;
    }
    if (mode == RGN_DIFF) {
        if (!has_b)
            return dc->has_clip && rect_is_empty_(dc->clip) ? RGN_NULL : RGN_SIMPLE;
        if (dc->has_clip) {
            if (b.left <= dc->clip.left && b.top <= dc->clip.top &&
                b.right >= dc->clip.right && b.bottom >= dc->clip.bottom) {
                dc->clip = {0, 0, 0, 0};
                return RGN_NULL;
            }
            return rect_is_empty_(dc->clip) ? RGN_NULL : RGN_SIMPLE;
        }
        return RGN_SIMPLE;
    }
    if (mode == RGN_OR) {
        if (!dc->has_clip)
            return RGN_SIMPLE;
        if (has_b) {
            if (rect_is_empty_(dc->clip)) {
                dc->clip = b;
            } else {
                if (b.left < dc->clip.left) dc->clip.left = b.left;
                if (b.top < dc->clip.top) dc->clip.top = b.top;
                if (b.right > dc->clip.right) dc->clip.right = b.right;
                if (b.bottom > dc->clip.bottom) dc->clip.bottom = b.bottom;
            }
        }
        return rect_is_empty_(dc->clip) ? RGN_NULL : RGN_SIMPLE;
    }
    // RGN_XOR or unknown
    return dc->has_clip && rect_is_empty_(dc->clip) ? RGN_NULL : RGN_SIMPLE;
}

i32 MEW4GAPI ExcludeClipRect(u32 hdc, i32 l, i32 t, i32 r, i32 b) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return RGN_ERROR;
    (void)l; (void)t; (void)r; (void)b;
    // A single rectangular clip cannot express a hole; keep the clip intact.
    return RGN_SIMPLE;
}

i32 MEW4GAPI GetClipBox(u32 hdc, RECT* out) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !out)
        return RGN_ERROR;
    if (dc->has_clip) {
        *out = dc->clip;
        return RGN_SIMPLE;
    }
    if (dc->surface) {
        out->left = 0;
        out->top = 0;
        out->right = dc->surface->width;
        out->bottom = dc->surface->height;
        return RGN_SIMPLE;
    }
    out->left = out->top = out->right = out->bottom = 0;
    return RGN_NULL;
}

BOOL MEW4GAPI PtVisible(u32 hdc, i32 x, i32 y) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return FALSE_;
    if (!dc->has_clip)
        return TRUE_;
    return x >= dc->clip.left && x < dc->clip.right && y >= dc->clip.top &&
           y < dc->clip.bottom;
}

BOOL MEW4GAPI RectVisible(u32 hdc, const RECT* rc) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !rc)
        return FALSE_;
    if (!dc->has_clip)
        return TRUE_;
    return rc->right > dc->clip.left && rc->left < dc->clip.right &&
           rc->bottom > dc->clip.top && rc->top < dc->clip.bottom;
}

i32 MEW4GAPI IntersectClipRect(u32 hdc, i32 l, i32 t, i32 r, i32 b) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return RGN_ERROR;
    RECT rc = {l, t, r, b};
    if (!dc->has_clip) {
        dc->clip = rc;
        dc->has_clip = true;
        return rc.left >= rc.right || rc.top >= rc.bottom ? RGN_NULL : RGN_SIMPLE;
    }
    RECT& c = dc->clip;
    if (l > c.left) c.left = l;
    if (t > c.top) c.top = t;
    if (r < c.right) c.right = r;
    if (b < c.bottom) c.bottom = b;
    return c.left >= c.right || c.top >= c.bottom ? RGN_NULL : RGN_SIMPLE;
}

BOOL MEW4GAPI SetRectRgn(u32 hrgn, i32 l, i32 t, i32 r, i32 b) {
    RegionObj* rgn = region_from_handle(hrgn);
    if (!rgn)
        return FALSE_;
    if (l >= r || t >= b) {
        rgn->count = 0;
        return TRUE_;
    }
    rgn->count = 1;
    rgn->rects[0].left = l;
    rgn->rects[0].top = t;
    rgn->rects[0].right = r;
    rgn->rects[0].bottom = b;
    return TRUE_;
}

BOOL MEW4GAPI SelectClipPath(u32 hdc, i32 mode) {
    (void)mode;
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return FALSE_;
    if (!dc->has_clip) {
        dc->clip.left = 0;
        dc->clip.top = 0;
        dc->clip.right = dc->surface ? dc->surface->width : 0;
        dc->clip.bottom = dc->surface ? dc->surface->height : 0;
        dc->has_clip = true;
    }
    return TRUE_;
}

i32 MEW4GAPI GetClipRgn(u32 hdc, u32 hrgn) {
    DcObj* dc = dc_from_handle(hdc);
    RegionObj* rgn = region_from_handle(hrgn);
    if (!dc || !rgn)
        return -1;
    if (!dc->has_clip)
        return 0;
    rgn->count = 1;
    rgn->rects[0] = dc->clip;
    return 1;
}

i32 MEW4GAPI OffsetClipRgn(u32 hdc, i32 dx, i32 dy) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return RGN_ERROR;
    if (!dc->has_clip)
        return RGN_SIMPLE;
    dc->clip.left += dx;
    dc->clip.right += dx;
    dc->clip.top += dy;
    dc->clip.bottom += dy;
    return rect_is_empty_(dc->clip) ? RGN_NULL : RGN_SIMPLE;
}

u32 MEW4GAPI CreateRoundRectRgn(i32 l, i32 t, i32 r, i32 b, i32 ew, i32 eh) {
    (void)ew; (void)eh;
    return CreateRectRgn(l, t, r, b);
}

u32 MEW4GAPI CreateEllipticRgn(i32 l, i32 t, i32 r, i32 b) {
    u32 handle = CreateRectRgn(0, 0, 0, 0);
    RegionObj* reg = region_from_handle(handle);
    if (!reg || r <= l || b <= t) return handle;
    // Rasterize at pixel centers. The fixed region representation can hold
    // 256 distinct bands; fail rather than silently returning a partial shape.
    double width = (double)r - l, height = (double)b - t;
    if (height > 1000000.0) { DeleteObject(handle); return 0; }
    for (i32 y = t; y < b; ++y) {
        double dy = ((double)y + 0.5 - t) * 2.0 / height - 1.0;
        double dx = sqrt(1.0 - dy * dy) * width * 0.5;
        double center = ((double)l + r) * 0.5;
        i32 left = (i32)ceil(center - dx - 0.5);
        i32 right = (i32)ceil(center + dx - 0.5);
        if (right <= left) continue;
        if (reg->count && reg->rects[reg->count - 1].bottom == y &&
            reg->rects[reg->count - 1].left == left && reg->rects[reg->count - 1].right == right) {
            reg->rects[reg->count - 1].bottom = y + 1;
        } else {
            if (reg->count == ARRAY_SIZE(reg->rects)) { DeleteObject(handle); return 0; }
            reg->rects[reg->count++] = {left, y, right, y + 1};
        }
    }
    return handle;
}

BOOL MEW4GAPI FillRgn(u32 hdc, u32 hrgn, u32 hbrush) {
    DcObj* dc = dc_from_handle(hdc);
    RegionObj* rgn = region_from_handle(hrgn);
    BrushObj* br = brush_from_handle(hbrush);
    if (!dc || !rgn || !br)
        return FALSE_;
    u32 col = colorref_to_argb(br->color);
    for (u32 i = 0; i < rgn->count; i++)
        fill_rect(dc->surface, rgn->rects[i], col);
    return TRUE_;
}

BOOL MEW4GAPI FrameRgn(u32 hdc, u32 hrgn, u32 hbrush, i32 w, i32 h) {
    (void)w; (void)h;
    DcObj* dc = dc_from_handle(hdc);
    RegionObj* rgn = region_from_handle(hrgn);
    BrushObj* br = brush_from_handle(hbrush);
    if (!dc || !rgn || !br)
        return FALSE_;
    u32 col = colorref_to_argb(br->color);
    for (u32 i = 0; i < rgn->count; i++) {
        RECT rc = rgn->rects[i];
        fill_rect(dc->surface, {rc.left, rc.top, rc.right, rc.top + 1}, col);
        fill_rect(dc->surface, {rc.left, rc.bottom - 1, rc.right, rc.bottom}, col);
        fill_rect(dc->surface, {rc.left, rc.top, rc.left + 1, rc.bottom}, col);
        fill_rect(dc->surface, {rc.right - 1, rc.top, rc.right, rc.bottom}, col);
    }
    return TRUE_;
}
