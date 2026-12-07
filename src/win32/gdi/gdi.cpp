#include "win32/gdi/gdi_internal.h"

DcObj* dc_from_handle(u32 hdc) {
    DcObj* dc = (DcObj*)handle_get(hdc, HANDLE_DC);
    if (dc && dc->hwnd && dc->own_surface && dc->surface == dc->own_surface) {
        void* pixels = nullptr;
        i32 w = 0, h = 0;
        if (user32_get_backbuffer(dc->hwnd, &pixels, &w, &h)) {
            dc->own_surface->pixels = (u32*)pixels;
            dc->own_surface->width = w;
            dc->own_surface->height = h;
            dc->own_surface->pitch = w;
        } else {
            // Window was destroyed while the DC was held open; clear pixels so
            // subsequent GDI draws become safe no-ops instead of UAF.
            dc->own_surface->pixels = nullptr;
            dc->own_surface->width = 0;
            dc->own_surface->height = 0;
            dc->own_surface->pitch = 0;
        }
    }
    return dc;
}

u32 gdi_dc_hwnd(u32 hdc) {
    DcObj* dc = dc_from_handle(hdc);
    return dc ? dc->hwnd : 0;
}

FontObj* font_from_handle(u32 hfont) {
    return (FontObj*)handle_get(hfont, HANDLE_FONT);
}

BitmapObj* bitmap_from_handle(u32 hbm) {
    return (BitmapObj*)handle_get(hbm, HANDLE_BITMAP);
}

BrushObj* brush_from_handle(u32 hbr) {
    return (BrushObj*)handle_get(hbr, HANDLE_BRUSH);
}

PenObj* pen_from_handle(u32 hpen) {
    return (PenObj*)handle_get(hpen, HANDLE_PEN);
}

RegionObj* region_from_handle(u32 hrgn) {
    return (RegionObj*)handle_get(hrgn, HANDLE_REGION);
}

PaletteObj* palette_from_handle(u32 hpal) {
    return (PaletteObj*)handle_get(hpal, HANDLE_PALETTE);
}

MetafileObj* metafile_from_handle(u32 hmf) {
    return (MetafileObj*)handle_get(hmf, HANDLE_METAFILE);
}

mew4g_mutex_t g_gdi_obj_lock = MEW4G_MUTEX_INITIALIZER;
mew4g_mutex_t g_gdi_stock_lock = MEW4G_MUTEX_INITIALIZER;
u32 g_stock_objects[20] = {};
u32 g_stock_bitmap = 0;

static bool is_stock_object(u32 obj) {
    if (!obj)
        return false;
    mew4g_mutex_lock(&g_gdi_stock_lock);
    bool match = (obj == g_stock_bitmap);
    for (u32 i = 0; !match && i < ARRAY_SIZE(g_stock_objects); i++) {
        if (g_stock_objects[i] == obj)
            match = true;
    }
    mew4g_mutex_unlock(&g_gdi_stock_lock);
    return match;
}

static u32 get_stock_bitmap(void) {
    mew4g_mutex_lock(&g_gdi_stock_lock);
    if (!g_stock_bitmap)
        g_stock_bitmap = gdi_bitmap_new(1, 1);
    u32 h = g_stock_bitmap;
    mew4g_mutex_unlock(&g_gdi_stock_lock);
    return h;
}

void dc_init_defaults(DcObj* dc, bool is_memdc) {
    dc->map_mode = MM_TEXT_;
    dc->rop2 = R2_COPYPEN;
    dc->poly_fill = 1; // ALTERNATE
    dc->stretch_mode = 1;
    dc->wnd_ext_x = dc->vp_ext_x = 1;
    dc->wnd_ext_y = dc->vp_ext_y = 1;
    u32 def_brush = GetStockObject(0); // WHITE_BRUSH
    if (BrushObj* b = brush_from_handle(def_brush)) {
        dc->brush_handle = def_brush;
        dc->brush = b;
        __atomic_add_fetch(&b->select_count, 1, __ATOMIC_ACQ_REL);
    }
    u32 def_pen = GetStockObject(7); // BLACK_PEN
    if (PenObj* p = pen_from_handle(def_pen)) {
        dc->pen_handle = def_pen;
        dc->pen = p;
        __atomic_add_fetch(&p->select_count, 1, __ATOMIC_ACQ_REL);
    }
    u32 def_font = GetStockObject(17); // DEFAULT_GUI_FONT
    if (FontObj* f = font_from_handle(def_font)) {
        dc->font_handle = def_font;
        dc->font = f;
        __atomic_add_fetch(&f->select_count, 1, __ATOMIC_ACQ_REL);
    }
    if (is_memdc) {
        u32 def_bm = get_stock_bitmap();
        if (BitmapObj* bm = bitmap_from_handle(def_bm)) {
            dc->selected_bitmap = def_bm;
            dc->surface = bm->surface;
            __atomic_add_fetch(&bm->select_count, 1, __ATOMIC_ACQ_REL);
        }
    }
}

u32 make_brush(u32 color, u32 style) {
    BrushObj* b = (BrushObj*)calloc(1, sizeof(BrushObj));
    if (!b)
        return 0;
    b->color = color;
    b->style = style;
    u32 h = handle_alloc(HANDLE_BRUSH, b);
    if (!h) {
        free(b);
        return 0;
    }
    return h;
}

u32 make_pen(u32 color, i32 width, u32 style) {
    PenObj* p = (PenObj*)calloc(1, sizeof(PenObj));
    if (!p)
        return 0;
    p->color = color;
    p->width = width;
    p->style = style;
    u32 h = handle_alloc(HANDLE_PEN, p);
    if (!h) {
        free(p);
        return 0;
    }
    return h;
}

void put_pixel(Surface* s, i32 x, i32 y, u32 color) {
    if (!s || !s->pixels || x < 0 || y < 0 || x >= s->width || y >= s->height)
        return;
    s->pixels[(usize)y * (usize)s->pitch + (usize)x] = color;
    surface_dib_set(s, x, y, color);
}

u32 get_pixel(Surface* s, i32 x, i32 y) {
    if (!s || x < 0 || y < 0 || x >= s->width || y >= s->height)
        return 0;
    if (s->dib_bits)
        return surface_dib_get(s, x, y);
    if (!s->pixels)
        return 0;
    return s->pixels[(usize)y * (usize)s->pitch + (usize)x];
}

// GDI clips every drawing operation to the DC's selected region. The region
// model here is a single rectangle, so the primitives intersect against it;
// text already did, blits and line/fill shapes did not.
bool dc_clip_point(const DcObj* dc, i32 x, i32 y) {
    if (!dc || !dc->has_clip)
        return true;
    return x >= dc->clip.left && x < dc->clip.right &&
           y >= dc->clip.top && y < dc->clip.bottom;
}

// Intersects r with the DC clip. Returns false when nothing remains.
bool dc_clip_span(const DcObj* dc, RECT* r) {
    if (!r)
        return false;
    if (dc && dc->has_clip) {
        if (r->left < dc->clip.left) r->left = dc->clip.left;
        if (r->top < dc->clip.top) r->top = dc->clip.top;
        if (r->right > dc->clip.right) r->right = dc->clip.right;
        if (r->bottom > dc->clip.bottom) r->bottom = dc->clip.bottom;
    }
    // A clip region may name coordinates outside the surface; drawing is always
    // clipped to the device too, which also keeps get_pixel in range.
    if (dc && dc->surface) {
        if (r->left < 0) r->left = 0;
        if (r->top < 0) r->top = 0;
        if (r->right > dc->surface->width) r->right = dc->surface->width;
        if (r->bottom > dc->surface->height) r->bottom = dc->surface->height;
    }
    return r->right > r->left && r->bottom > r->top;
}

void blend_pixel(Surface* s, i32 x, i32 y, u32 argb, u32 alpha, u32 bg) {
    if (!s || !s->pixels || x < 0 || y < 0 || x >= s->width || y >= s->height)
        return;
    u32* p = &s->pixels[(usize)y * (usize)s->pitch + (usize)x];
    u32 dst = (bg != 0xffffffffu) ? bg : get_pixel(s, x, y);
    u32 dr = (dst >> 16) & 0xff;
    u32 dg = (dst >> 8) & 0xff;
    u32 db = dst & 0xff;
    u32 sr = (argb >> 16) & 0xff;
    u32 sg = (argb >> 8) & 0xff;
    u32 sb = argb & 0xff;
    u32 r = (sr * alpha + dr * (255 - alpha)) / 255;
    u32 g = (sg * alpha + dg * (255 - alpha)) / 255;
    u32 b = (sb * alpha + db * (255 - alpha)) / 255;
    *p = 0xff000000u | (r << 16) | (g << 8) | b;
    surface_dib_set(s, x, y, *p);
}

void fill_rect(Surface* s, RECT r, u32 color) {
    if (!s || !s->pixels)
        return;
    if (r.left < 0) r.left = 0;
    if (r.top < 0) r.top = 0;
    if (r.right > s->width) r.right = s->width;
    if (r.bottom > s->height) r.bottom = s->height;
    for (i32 y = r.top; y < r.bottom; y++) {
        for (i32 x = r.left; x < r.right; x++) {
            s->pixels[(usize)y * (usize)s->pitch + (usize)x] = color;
            surface_dib_set(s, x, y, color);
        }
    }
}

i32 utf8_cp(const char** pp, const char* end) {
    const u8* p = (const u8*)*pp;
    if (p >= (const u8*)end)
        return -1;
    u8 c = *p++;
    u32 cp;
    int extra;
    if (c < 0x80) { cp = c; extra = 0; }
    else if ((c & 0xe0) == 0xc0) { cp = c & 0x1f; extra = 1; }
    else if ((c & 0xf0) == 0xe0) { cp = c & 0x0f; extra = 2; }
    else if ((c & 0xf8) == 0xf0) { cp = c & 0x07; extra = 3; }
    else { cp = 0xfffd; extra = 0; }
    for (int i = 0; i < extra && p < (const u8*)end; i++)
        cp = (cp << 6) | (*p++ & 0x3f);
    *pp = (const char*)p;
    return (i32)cp;
}

i32 text_width_locked(FontObj* font, const char* text, i32 count) {
    if (!font || !font->face)
        return 0;
    const char* p = text;
    const char* end = text + count;
    i32 width = 0;
    while (p < end) {
        i32 cp = utf8_cp(&p, end);
        if (cp < 0)
            break;
        FT_UInt gi = FT_Get_Char_Index(font->face, (FT_ULong)cp);
        if (FT_Load_Glyph(font->face, gi, FT_LOAD_DEFAULT) == 0)
            width += (i32)(font->face->glyph->advance.x >> 6);
    }
    return width;
}

i32 text_width(FontObj* font, const char* text, i32 count) {
    FtLock lock;
    return text_width_locked(font, text, count);
}

void draw_text(DcObj* dc, i32 x, i32 y, const char* text, i32 count,
                      const RECT* clip_rect) {
    if (!dc || !dc->surface || !dc->font || !dc->font->face || !text)
        return;
    FtLock lock;
    FontObj* font = dc->font;
    Surface* s = dc->surface;
    i32 width = text_width_locked(font, text, count);
    u32 halign = dc->text_align & (TA_LEFT | TA_RIGHT | TA_CENTER);
    if (halign == TA_CENTER)
        x -= width / 2;
    else if (halign == TA_RIGHT)
        x -= width;

    i32 ascent = (i32)(font->face->size->metrics.ascender >> 6);
    i32 descent = (i32)(-font->face->size->metrics.descender >> 6);
    i32 pen_x = x;
    i32 baseline = y + ascent;
    u32 valign = dc->text_align & (TA_TOP | TA_BOTTOM | TA_BASELINE);
    if (valign == TA_BASELINE)
        baseline = y;
    else if (valign == TA_BOTTOM)
        baseline = y - descent;

    u32 fg_argb = colorref_to_argb(dc->text_color);
    const char* p = text;
    const char* end = text + count;
    while (p < end) {
        i32 cp = utf8_cp(&p, end);
        if (cp < 0)
            break;
        FT_UInt gi = FT_Get_Char_Index(font->face, (FT_ULong)cp);
        if (FT_Load_Glyph(font->face, gi, FT_LOAD_RENDER) != 0)
            continue;
        FT_GlyphSlot slot = font->face->glyph;
        i32 gx = pen_x + slot->bitmap_left;
        i32 gy = baseline - slot->bitmap_top;
        for (u32 row = 0; row < slot->bitmap.rows; row++) {
            for (u32 col = 0; col < slot->bitmap.width; col++) {
                u32 a = slot->bitmap.buffer[row * slot->bitmap.pitch + col];
                if (!a)
                    continue;
                i32 px = gx + (i32)col;
                i32 py = gy + (i32)row;
                if (clip_rect && (px < clip_rect->left || py < clip_rect->top ||
                                  px >= clip_rect->right || py >= clip_rect->bottom))
                    continue;
                blend_pixel(s, px, py, fg_argb, a, 0xffffffffu);
            }
        }
        pen_x += (i32)(slot->advance.x >> 6);
    }
}

u32 create_font_handle(i32 height, i32 weight, bool italic, const char* family) {
    FT_Face face = nullptr;
    char chosen_family[128] = {};
    i32 px = height < 0 ? -height : height;
    if (px < 6)
        px = 12;
    {
        FtLock lock;
        FontFile* ff = fontdb_find_locked(family);
        if (!ff || !g_ft) {
            LOG_ERROR("gdi: no usable font for '%s'", family ? family : "(null)");
            return 0;
        }
        FT_Error ft_err = ff->mem
            ? FT_New_Memory_Face(g_ft, ff->mem, (FT_Long)ff->mem_size, 0, &face)
            : FT_New_Face(g_ft, ff->path, 0, &face);
        if (ft_err != 0) {
            LOG_ERROR("gdi: FT_New_Face failed for %s", ff->path);
            return 0;
        }
        FT_Set_Pixel_Sizes(face, 0, (FT_UInt)px);
        FT_Select_Charmap(face, FT_ENCODING_UNICODE);
        const char* fn = face->family_name ? face->family_name : ff->family;
        usize n = strlen(fn);
        if (n >= sizeof(chosen_family))
            n = sizeof(chosen_family) - 1;
        memcpy(chosen_family, fn, n + 1);
    }

    FontObj* f = (FontObj*)calloc(1, sizeof(FontObj));
    if (!f) {
        FtLock lock;
        FT_Done_Face(face);
        return 0;
    }
    f->face = face;
    f->height = px;
    f->lf_height = height;
    f->weight = weight;
    f->italic = italic;
    memcpy(f->face_name, chosen_family, sizeof(f->face_name));

    u32 h = handle_alloc(HANDLE_FONT, f);
    if (!h) {
        {
            FtLock lock;
            FT_Done_Face(face);
        }
        free(f);
    }
    return h;
}

static void gdi_select_inc(u32* count) {
    __atomic_add_fetch(count, 1, __ATOMIC_ACQ_REL);
}

static void gdi_select_dec(u32* count) {
    u32 cur = __atomic_load_n(count, __ATOMIC_ACQUIRE);
    while (cur > 0) {
        if (__atomic_compare_exchange_n(count, &cur, cur - 1, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return;
    }
}

u32 MEW4GAPI SelectObject(u32 hdc, u32 obj) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return 0;
    mew4g_mutex_lock(&g_gdi_obj_lock);
    FontObj* f = font_from_handle(obj);
    if (f) {
        u32 old = dc->font_handle;
        if (old != obj) {
            if (old) {
                FontObj* prev = font_from_handle(old);
                if (prev)
                    gdi_select_dec(&prev->select_count);
            }
            gdi_select_inc(&f->select_count);
        }
        dc->font_handle = obj;
        dc->font = f;
        mew4g_mutex_unlock(&g_gdi_obj_lock);
        return old;
    }
    BrushObj* br = brush_from_handle(obj);
    if (br) {
        u32 old = dc->brush_handle;
        if (old != obj) {
            if (old) {
                BrushObj* prev = brush_from_handle(old);
                if (prev)
                    gdi_select_dec(&prev->select_count);
            }
            gdi_select_inc(&br->select_count);
        }
        dc->brush_handle = obj;
        dc->brush = br;
        mew4g_mutex_unlock(&g_gdi_obj_lock);
        return old;
    }
    PenObj* pen = pen_from_handle(obj);
    if (pen) {
        u32 old = dc->pen_handle;
        if (old != obj) {
            if (old) {
                PenObj* prev = pen_from_handle(old);
                if (prev)
                    gdi_select_dec(&prev->select_count);
            }
            gdi_select_inc(&pen->select_count);
        }
        dc->pen_handle = obj;
        dc->pen = pen;
        mew4g_mutex_unlock(&g_gdi_obj_lock);
        return old;
    }
    BitmapObj* bm = bitmap_from_handle(obj);
    if (bm) {
        if (dc->hwnd != 0) {
            mew4g_mutex_unlock(&g_gdi_obj_lock);
            return 0;
        }
        u32 old = dc->selected_bitmap;
        if (old != obj) {
            if (!is_stock_object(obj) && __atomic_load_n(&bm->select_count, __ATOMIC_ACQUIRE) > 0) {
                mew4g_mutex_unlock(&g_gdi_obj_lock);
                return 0;
            }
            if (old) {
                BitmapObj* prev = bitmap_from_handle(old);
                if (prev)
                    gdi_select_dec(&prev->select_count);
            }
            gdi_select_inc(&bm->select_count);
        }
        dc->selected_bitmap = obj;
        dc->surface = bm->surface;
        mew4g_mutex_unlock(&g_gdi_obj_lock);
        return old;
    }
    bool is_region = (region_from_handle(obj) != nullptr);
    mew4g_mutex_unlock(&g_gdi_obj_lock);
    if (is_region)
        return (u32)SelectClipRgn(hdc, obj);
    return 0;
}

static void dc_state_release(const DcState* s) {
    if (!s)
        return;
    mew4g_mutex_lock(&g_gdi_obj_lock);
    if (s->font_handle) {
        if (FontObj* f = font_from_handle(s->font_handle))
            gdi_select_dec(&f->select_count);
    }
    if (s->brush_handle) {
        if (BrushObj* b = brush_from_handle(s->brush_handle))
            gdi_select_dec(&b->select_count);
    }
    if (s->pen_handle) {
        if (PenObj* p = pen_from_handle(s->pen_handle))
            gdi_select_dec(&p->select_count);
    }
    if (s->selected_bitmap) {
        if (BitmapObj* bm = bitmap_from_handle(s->selected_bitmap))
            gdi_select_dec(&bm->select_count);
    }
    mew4g_mutex_unlock(&g_gdi_obj_lock);
}

static void dc_state_acquire(const DcState* s) {
    if (!s)
        return;
    mew4g_mutex_lock(&g_gdi_obj_lock);
    if (s->font_handle) {
        if (FontObj* f = font_from_handle(s->font_handle))
            gdi_select_inc(&f->select_count);
    }
    if (s->brush_handle) {
        if (BrushObj* b = brush_from_handle(s->brush_handle))
            gdi_select_inc(&b->select_count);
    }
    if (s->pen_handle) {
        if (PenObj* p = pen_from_handle(s->pen_handle))
            gdi_select_inc(&p->select_count);
    }
    if (s->selected_bitmap) {
        if (BitmapObj* bm = bitmap_from_handle(s->selected_bitmap))
            gdi_select_inc(&bm->select_count);
    }
    mew4g_mutex_unlock(&g_gdi_obj_lock);
}

// A DC going away releases its objects, so they can be deleted afterwards.
void dc_release_selections(DcObj* dc) {
    if (!dc)
        return;
    mew4g_mutex_lock(&g_gdi_obj_lock);
    if (dc->font_handle) {
        if (FontObj* f = font_from_handle(dc->font_handle))
            gdi_select_dec(&f->select_count);
    }
    if (dc->brush_handle) {
        if (BrushObj* b = brush_from_handle(dc->brush_handle))
            gdi_select_dec(&b->select_count);
    }
    if (dc->pen_handle) {
        if (PenObj* p = pen_from_handle(dc->pen_handle))
            gdi_select_dec(&p->select_count);
    }
    if (dc->selected_bitmap) {
        if (BitmapObj* bm = bitmap_from_handle(dc->selected_bitmap))
            gdi_select_dec(&bm->select_count);
    }
    mew4g_mutex_unlock(&g_gdi_obj_lock);
}

// Mirrors dc_release_selections for a DC whose saved state was just restored.
static void dc_acquire_selections(DcObj* dc) {
    if (!dc)
        return;
    mew4g_mutex_lock(&g_gdi_obj_lock);
    if (dc->font_handle) {
        if (FontObj* f = font_from_handle(dc->font_handle))
            gdi_select_inc(&f->select_count);
    }
    if (dc->brush_handle) {
        if (BrushObj* b = brush_from_handle(dc->brush_handle))
            gdi_select_inc(&b->select_count);
    }
    if (dc->pen_handle) {
        if (PenObj* p = pen_from_handle(dc->pen_handle))
            gdi_select_inc(&p->select_count);
    }
    if (dc->selected_bitmap) {
        if (BitmapObj* bm = bitmap_from_handle(dc->selected_bitmap))
            gdi_select_inc(&bm->select_count);
    }
    mew4g_mutex_unlock(&g_gdi_obj_lock);
}

static bool is_gdi_object_type(HandleType type) {
    return type == HANDLE_FONT || type == HANDLE_BITMAP || type == HANDLE_BRUSH ||
           type == HANDLE_PEN || type == HANDLE_REGION || type == HANDLE_PALETTE ||
           type == HANDLE_METAFILE;
}

BOOL MEW4GAPI DeleteObject(u32 obj) {
    // Stock objects belong to the process: dropping them would leave every DC
    // holding a dead handle. Windows lets DeleteObject succeed as a no-op.
    if (is_stock_object(obj))
        return TRUE_;
    void* closed_ptr = nullptr;
    HandleType closed_type = HANDLE_NONE;
    mew4g_mutex_lock(&g_gdi_obj_lock);
    HandleType type = HANDLE_NONE;
    void* p = handle_get_any(obj, &type);
    if (!p || !is_gdi_object_type(type)) {
        mew4g_mutex_unlock(&g_gdi_obj_lock);
        return FALSE_;
    }
    // Windows refuses to delete an object selected into any DC (otherwise the
    // DC would keep a dangling pointer).
    u32 selected = 0;
    if (type == HANDLE_FONT)
        selected = __atomic_load_n(&((FontObj*)p)->select_count, __ATOMIC_ACQUIRE);
    else if (type == HANDLE_BRUSH)
        selected = __atomic_load_n(&((BrushObj*)p)->select_count, __ATOMIC_ACQUIRE);
    else if (type == HANDLE_PEN)
        selected = __atomic_load_n(&((PenObj*)p)->select_count, __ATOMIC_ACQUIRE);
    else if (type == HANDLE_BITMAP)
        selected = __atomic_load_n(&((BitmapObj*)p)->select_count, __ATOMIC_ACQUIRE);
    if (selected) {
        mew4g_mutex_unlock(&g_gdi_obj_lock);
        return FALSE_;
    }
    bool closed = handle_close(obj, &closed_ptr, &closed_type, HANDLE_NONE, false, type) &&
                  closed_ptr == p;
    mew4g_mutex_unlock(&g_gdi_obj_lock);
    if (!closed)
        return FALSE_;
    if (closed_type == HANDLE_FONT) {
        FontObj* f = (FontObj*)closed_ptr;
        if (f->face) {
            FtLock lock;
            FT_Done_Face(f->face);
        }
    } else if (closed_type == HANDLE_BITMAP) {
        BitmapObj* b = (BitmapObj*)closed_ptr;
        if (b->owns)
            surface_destroy(b->surface);
        b->surface = nullptr;
    } else if (closed_type == HANDLE_METAFILE) {
        MetafileObj* mf = (MetafileObj*)closed_ptr;
        free(mf->data);
    }
    free(closed_ptr);
    return TRUE_;
}

u32 MEW4GAPI CreateCompatibleDC(u32 hdc) {
    (void)hdc;
    DcObj* dc = (DcObj*)calloc(1, sizeof(DcObj));
    if (!dc)
        return 0;
    dc->text_color = 0;
    dc->bk_color = 0xffffff;
    dc->bk_mode = OPAQUE;
    dc->text_align = TA_LEFT | TA_TOP;
    dc_init_defaults(dc, true);
    u32 h = handle_alloc(HANDLE_DC, dc);
    if (!h) {
        dc_release_selections(dc);
        free(dc);
        return 0;
    }
    return h;
}

static void dc_destroy(DcObj* dc) {
    dc_release_selections(dc);
    for (u32 i = 0; i < dc->saved_count; i++)
        dc_state_release(&dc->saved[i]);
    free(dc->saved);
    if (dc->owns_surface)
        surface_destroy(dc->own_surface);
    free(dc);
}

BOOL MEW4GAPI DeleteDC(u32 hdc) {
    void* ptr = nullptr;
    if (!handle_close(hdc, &ptr, nullptr, HANDLE_NONE, false, HANDLE_DC))
        return FALSE_;
    if (ptr)
        dc_destroy((DcObj*)ptr);
    return TRUE_;
}

u32 MEW4GAPI GetDC(u32 hwnd);

u32 MEW4GAPI CreateDCA(const char* driver, const char* device, const char* port, const void* init) {
    (void)driver; (void)device; (void)port; (void)init;
    u32 hdc = GetDC(0);
    LOG_DEBUG("gdi32: CreateDCA -> %08x", hdc);
    return hdc;
}

u32 MEW4GAPI CreateDCW(const u16* driver, const u16* device, const u16* port, const void* init) {
    (void)driver; (void)device; (void)port; (void)init;
    return GetDC(0);
}

u32 MEW4GAPI GetDC(u32 hwnd) {
    if (hwnd == 0) {
        DcObj* screen = (DcObj*)calloc(1, sizeof(DcObj));
        if (!screen)
            return 0;
        screen->text_color = 0x00ffffff;
        screen->bk_color = 0x00000000;
        screen->bk_mode = 2;
        dc_init_defaults(screen);
        u32 hdc = handle_alloc(HANDLE_DC, screen);
        if (!hdc) {
            dc_release_selections(screen);
            free(screen);
            return 0;
        }
        return hdc;
    }
    void* pixels = nullptr;
    i32 w = 0, h = 0;
    if (!user32_get_backbuffer(hwnd, &pixels, &w, &h)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    DcObj* dc = (DcObj*)calloc(1, sizeof(DcObj));
    Surface* s = (Surface*)calloc(1, sizeof(Surface));
    if (!dc || !s) {
        free(dc);
        free(s);
        return 0;
    }
    s->pixels = (u32*)pixels;
    s->width = w;
    s->height = h;
    s->pitch = w;
    s->owns_pixels = false;
    dc->surface = s;
    dc->own_surface = s;
    dc->owns_surface = true;
    dc->hwnd = hwnd;
    dc->text_color = 0;
    dc->bk_color = 0xffffff;
    dc->bk_mode = OPAQUE;
    dc->text_align = TA_LEFT | TA_TOP;
    dc_init_defaults(dc);
    u32 handle = handle_alloc(HANDLE_DC, dc);
    if (!handle) {
        dc_release_selections(dc);
        free(s);
        free(dc);
        return 0;
    }
    return handle;
}

i32 MEW4GAPI ReleaseDC(u32 hwnd, u32 hdc) {
    (void)hwnd;
    void* ptr = nullptr;
    if (!handle_close(hdc, &ptr, nullptr, HANDLE_NONE, false, HANDLE_DC) || !ptr)
        return 0;
    dc_destroy((DcObj*)ptr);
    return 1;
}

u32 MEW4GAPI BeginPaint(u32 hwnd, PAINTSTRUCT* ps) {
    u32 hdc = GetDC(hwnd);
    if (ps && hdc) {
        memset(ps, 0, sizeof(*ps));
        ps->hdc = hdc;
        ps->fErase = 1;
        void* pixels = nullptr;
        i32 w = 0, h = 0;
        if (user32_get_backbuffer(hwnd, &pixels, &w, &h)) {
            ps->rcPaint.left = 0;
            ps->rcPaint.top = 0;
            ps->rcPaint.right = w;
            ps->rcPaint.bottom = h;
        }
    }
    return hdc;
}

BOOL MEW4GAPI EndPaint(u32 hwnd, const PAINTSTRUCT* ps) {
    if (!ps)
        return FALSE_;
    ReleaseDC(hwnd, ps->hdc);
    // Plain GDI windows (the startup splash) have no D3D swap chain, so blit
    // their back buffer to the window surface here.
    user32_present_gdi_window(hwnd);
    return TRUE_;
}

static void dc_save(DcObj* dc) {
    if (dc->saved_count == dc->saved_cap) {
        u32 cap = dc->saved_cap ? dc->saved_cap * 2 : 8;
        DcState* ne = (DcState*)realloc(dc->saved, (usize)cap * sizeof(DcState));
        if (!ne)
            return;
        dc->saved = ne;
        dc->saved_cap = cap;
    }
    DcState* s = &dc->saved[dc->saved_count++];
    memset(s, 0, sizeof(*s));
    s->selected_bitmap = dc->selected_bitmap;
    s->font_handle = dc->font_handle;
    s->font = dc->font;
    s->brush_handle = dc->brush_handle;
    s->brush = dc->brush;
    s->pen_handle = dc->pen_handle;
    s->pen = dc->pen;
    s->palette = dc->palette;
    s->cur_x = dc->cur_x;
    s->cur_y = dc->cur_y;
    s->text_color = dc->text_color;
    s->bk_color = dc->bk_color;
    s->bk_mode = dc->bk_mode;
    s->text_align = dc->text_align;
    s->map_mode = dc->map_mode;
    s->wnd_org_x = dc->wnd_org_x; s->wnd_org_y = dc->wnd_org_y;
    s->vp_org_x = dc->vp_org_x; s->vp_org_y = dc->vp_org_y;
    s->wnd_ext_x = dc->wnd_ext_x; s->wnd_ext_y = dc->wnd_ext_y;
    s->vp_ext_x = dc->vp_ext_x; s->vp_ext_y = dc->vp_ext_y;
    s->rop2 = dc->rop2;
    s->poly_fill = dc->poly_fill;
    s->stretch_mode = dc->stretch_mode;
    s->brush_org_x = dc->brush_org_x; s->brush_org_y = dc->brush_org_y;
    s->has_clip = dc->has_clip;
    s->clip = dc->clip;
    dc_state_acquire(s);
}

static void dc_apply(DcObj* dc, const DcState* s) {
    // The selection is being replaced wholesale by the saved state, so move
    // the selected-object reference counts with it.
    dc_release_selections(dc);
    dc->selected_bitmap = s->selected_bitmap;
    dc->font_handle = s->font_handle;
    dc->font = s->font;
    dc->brush_handle = s->brush_handle;
    dc->brush = s->brush;
    dc->pen_handle = s->pen_handle;
    dc->pen = s->pen;
    dc->palette = s->palette;
    dc->cur_x = s->cur_x;
    dc->cur_y = s->cur_y;
    dc->text_color = s->text_color;
    dc->bk_color = s->bk_color;
    dc->bk_mode = s->bk_mode;
    dc->text_align = s->text_align;
    dc->map_mode = s->map_mode;
    dc->wnd_org_x = s->wnd_org_x; dc->wnd_org_y = s->wnd_org_y;
    dc->vp_org_x = s->vp_org_x; dc->vp_org_y = s->vp_org_y;
    dc->wnd_ext_x = s->wnd_ext_x; dc->wnd_ext_y = s->wnd_ext_y;
    dc->vp_ext_x = s->vp_ext_x; dc->vp_ext_y = s->vp_ext_y;
    dc->rop2 = s->rop2;
    dc->poly_fill = s->poly_fill;
    dc->stretch_mode = s->stretch_mode;
    dc->brush_org_x = s->brush_org_x; dc->brush_org_y = s->brush_org_y;
    dc->has_clip = s->has_clip;
    dc->clip = s->clip;
    BitmapObj* bm = bitmap_from_handle(s->selected_bitmap);
    if (bm)
        dc->surface = bm->surface;
    else
        dc->surface = dc->own_surface;
    dc_acquire_selections(dc);
}

i32 MEW4GAPI SaveDC(u32 hdc) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return 0;
    dc_save(dc);
    return (i32)dc->saved_count;
}

BOOL MEW4GAPI RestoreDC(u32 hdc, i32 level) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->saved_count)
        return FALSE_;
    i32 idx = level < 0 ? (i32)dc->saved_count + level : level - 1;
    if (idx < 0 || idx >= (i32)dc->saved_count)
        return FALSE_;
    DcState s = dc->saved[idx];
    dc_apply(dc, &s);
    for (u32 i = (u32)idx; i < dc->saved_count; i++)
        dc_state_release(&dc->saved[i]);
    dc->saved_count = (u32)idx;
    return TRUE_;
}

// ---------------------------------------------------------------------------
// Mapping, colors and DC attributes
// ---------------------------------------------------------------------------

i32 MEW4GAPI SetMapMode(u32 hdc, i32 mode) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return 0;
    i32 old = dc->map_mode;
    dc->map_mode = mode;
    return old;
}

BOOL MEW4GAPI SetWindowExtEx(u32 hdc, i32 cx, i32 cy, SIZE* old) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return FALSE_;
    if (old) { old->cx = dc->wnd_ext_x; old->cy = dc->wnd_ext_y; }
    dc->wnd_ext_x = cx;
    dc->wnd_ext_y = cy;
    return TRUE_;
}

BOOL MEW4GAPI SetViewportExtEx(u32 hdc, i32 cx, i32 cy, SIZE* old) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return FALSE_;
    if (old) { old->cx = dc->vp_ext_x; old->cy = dc->vp_ext_y; }
    dc->vp_ext_x = cx;
    dc->vp_ext_y = cy;
    return TRUE_;
}

BOOL MEW4GAPI SetWindowOrgEx(u32 hdc, i32 x, i32 y, POINT* old) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return FALSE_;
    if (old) { old->x = dc->wnd_org_x; old->y = dc->wnd_org_y; }
    dc->wnd_org_x = x;
    dc->wnd_org_y = y;
    return TRUE_;
}

BOOL MEW4GAPI SetViewportOrgEx(u32 hdc, i32 x, i32 y, POINT* old) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return FALSE_;
    if (old) { old->x = dc->vp_org_x; old->y = dc->vp_org_y; }
    dc->vp_org_x = x;
    dc->vp_org_y = y;
    return TRUE_;
}

BOOL MEW4GAPI OffsetViewportOrgEx(u32 hdc, i32 dx, i32 dy, POINT* old) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return FALSE_;
    if (old) { old->x = dc->vp_org_x; old->y = dc->vp_org_y; }
    dc->vp_org_x += dx;
    dc->vp_org_y += dy;
    return TRUE_;
}

BOOL MEW4GAPI ScaleWindowExtEx(u32 hdc, i32 xn, i32 xd, i32 yn, i32 yd, SIZE* old) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return FALSE_;
    if (old) { old->cx = dc->wnd_ext_x; old->cy = dc->wnd_ext_y; }
    if (xd) dc->wnd_ext_x = (i32)(((i64)dc->wnd_ext_x * xn) / xd);
    if (yd) dc->wnd_ext_y = (i32)(((i64)dc->wnd_ext_y * yn) / yd);
    return TRUE_;
}

BOOL MEW4GAPI ScaleViewportExtEx(u32 hdc, i32 xn, i32 xd, i32 yn, i32 yd, SIZE* old) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return FALSE_;
    if (old) { old->cx = dc->vp_ext_x; old->cy = dc->vp_ext_y; }
    if (xd) dc->vp_ext_x = (i32)(((i64)dc->vp_ext_x * xn) / xd);
    if (yd) dc->vp_ext_y = (i32)(((i64)dc->vp_ext_y * yn) / yd);
    return TRUE_;
}

u32 MEW4GAPI GetBkColor(u32 hdc) {
    DcObj* dc = dc_from_handle(hdc);
    return dc ? dc->bk_color : 0xffffffffu;
}

u32 MEW4GAPI GetTextColor(u32 hdc) {
    DcObj* dc = dc_from_handle(hdc);
    return dc ? dc->text_color : 0xffffffffu;
}

i32 MEW4GAPI SetROP2(u32 hdc, i32 rop) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return 0;
    i32 old = (i32)dc->rop2;
    dc->rop2 = (u32)rop;
    return old;
}

i32 MEW4GAPI SetPolyFillMode(u32 hdc, i32 mode) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return 0;
    i32 old = (i32)dc->poly_fill;
    dc->poly_fill = (u32)mode;
    return old;
}

i32 MEW4GAPI SetStretchBltMode(u32 hdc, i32 mode) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return 0;
    i32 old = (i32)dc->stretch_mode;
    dc->stretch_mode = (u32)mode;
    return old;
}

BOOL MEW4GAPI SetBrushOrgEx(u32 hdc, i32 x, i32 y, POINT* old) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return FALSE_;
    if (old) { old->x = dc->brush_org_x; old->y = dc->brush_org_y; }
    dc->brush_org_x = x;
    dc->brush_org_y = y;
    return TRUE_;
}

u32 MEW4GAPI GetCurrentObject(u32 hdc, u32 type) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return 0;
    switch (type) {
    case 1: return dc->pen_handle;
    case 2: return dc->brush_handle;
    case 5: return dc->palette;
    case 6: return dc->font_handle;
    case 7: return dc->selected_bitmap;
    default: return 0;
    }
}

BOOL MEW4GAPI GdiFlush(void) {
    return TRUE_;
}

BOOL MEW4GAPI MaskBlt(u32 hdcDest, i32 x, i32 y, i32 w, i32 h, u32 hdcSrc,
                      i32 sx, i32 sy, u32 hbmMask, i32 mx, i32 my, u32 rop) {
    (void)hbmMask; (void)mx; (void)my; (void)rop;
    return StretchBlt(hdcDest, x, y, w, h, hdcSrc, sx, sy, w, h, SRCCOPY);
}

u32 MEW4GAPI CreateICW(const u16* driver, const u16* device, const u16* port,
                       const void* init) {
    (void)driver; (void)device; (void)port; (void)init;
    return GetDC(0);
}

i32 MEW4GAPI Escape(u32 hdc, i32 escape, i32 in_size, const char* in,
                    void* out) {
    (void)hdc; (void)escape; (void)in_size; (void)in; (void)out;
    return 0;
}

i32 MEW4GAPI ExtEscape(u32 hdc, i32 escape, i32 in_size, const char* in,
                       i32 out_size, char* out) {
    (void)hdc; (void)escape; (void)in_size; (void)in;
    if (out && out_size > 0)
        memset(out, 0, (usize)out_size);
    return 0;
}

i32 MEW4GAPI StartDocW(u32 hdc, const void* doc_info) {
    (void)hdc;
    (void)doc_info;
    return 1;
}

i32 MEW4GAPI StartPage(u32 hdc) {
    (void)hdc;
    return 1;
}

i32 MEW4GAPI EndPage(u32 hdc) {
    (void)hdc;
    return 1;
}

i32 MEW4GAPI EndDoc(u32 hdc) {
    (void)hdc;
    return 1;
}

i32 MEW4GAPI SetAbortProc(u32 hdc, u32 proc) {
    (void)hdc; (void)proc;
    return 1;
}

// Minimal D3DKMT shims used by D3D9Ex adapter discovery.
i32 MEW4GAPI D3DKMTOpenAdapterFromHdc(void* info) {
    LOG_DEBUG("gdi32: D3DKMTOpenAdapterFromHdc info=%p", info);
    if (info) {
        u8* p = (u8*)info;
        *(u32*)(p + 4) = 1;
        *(u32*)(p + 8) = 1;
        *(u32*)(p + 12) = 0;
    }
    return 0;
}

i32 MEW4GAPI D3DKMTCloseAdapter(void* info) {
    (void)info;
    return 0;
}

i32 MEW4GAPI D3DKMTEscape(void* info) {
    (void)info;
    return 0;
}

// ── Remaining gdi32 entry points ────────────────────────────────────────

static void dc_dp_to_lp(DcObj* dc, POINT* p) {
    if (!dc || !p)
        return;
    i32 vx = dc->vp_ext_x ? dc->vp_ext_x : 1;
    i32 vy = dc->vp_ext_y ? dc->vp_ext_y : 1;
    i32 wx = dc->wnd_ext_x ? dc->wnd_ext_x : 1;
    i32 wy = dc->wnd_ext_y ? dc->wnd_ext_y : 1;
    p->x = (p->x - dc->vp_org_x) * wx / vx + dc->wnd_org_x;
    p->y = (p->y - dc->vp_org_y) * wy / vy + dc->wnd_org_y;
}

static void dc_lp_to_dp(DcObj* dc, POINT* p) {
    if (!dc || !p)
        return;
    i32 vx = dc->vp_ext_x ? dc->vp_ext_x : 1;
    i32 vy = dc->vp_ext_y ? dc->vp_ext_y : 1;
    i32 wx = dc->wnd_ext_x ? dc->wnd_ext_x : 1;
    i32 wy = dc->wnd_ext_y ? dc->wnd_ext_y : 1;
    p->x = (p->x - dc->wnd_org_x) * vx / wx + dc->vp_org_x;
    p->y = (p->y - dc->wnd_org_y) * vy / wy + dc->vp_org_y;
}

BOOL MEW4GAPI DPtoLP(u32 hdc, POINT* pts, i32 count) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !pts || count < 0)
        return FALSE_;
    for (i32 i = 0; i < count; i++)
        dc_dp_to_lp(dc, &pts[i]);
    return TRUE_;
}

BOOL MEW4GAPI LPtoDP(u32 hdc, POINT* pts, i32 count) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !pts || count < 0)
        return FALSE_;
    for (i32 i = 0; i < count; i++)
        dc_lp_to_dp(dc, &pts[i]);
    return TRUE_;
}

i32 MEW4GAPI GetMapMode(u32 hdc) {
    DcObj* dc = dc_from_handle(hdc);
    return dc ? dc->map_mode : 0;
}

u32 MEW4GAPI CreateICA(const char* driver, const char* device, const char* port,
                       const void* init) {
    return CreateDCA(driver, device, port, init);
}

BOOL MEW4GAPI GetWindowOrgEx(u32 hdc, POINT* out) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !out)
        return FALSE_;
    out->x = dc->wnd_org_x;
    out->y = dc->wnd_org_y;
    return TRUE_;
}

BOOL MEW4GAPI GetDCOrgEx(u32 hdc, POINT* out) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !out)
        return FALSE_;
    out->x = dc->vp_org_x;
    out->y = dc->vp_org_y;
    return TRUE_;
}

BOOL MEW4GAPI GetCurrentPositionEx(u32 hdc, POINT* out) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !out)
        return FALSE_;
    out->x = dc->cur_x;
    out->y = dc->cur_y;
    return TRUE_;
}

BOOL MEW4GAPI GetBrushOrgEx(u32 hdc, POINT* out) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !out)
        return FALSE_;
    out->x = dc->brush_org_x;
    out->y = dc->brush_org_y;
    return TRUE_;
}

i32 MEW4GAPI GetPolyFillMode(u32 hdc) {
    DcObj* dc = dc_from_handle(hdc);
    return dc ? (i32)dc->poly_fill : 0;
}

i32 MEW4GAPI AbortDoc(u32 hdc) {
    (void)hdc;
    return 1;
}

u32 MEW4GAPI GetObjectType(u32 obj) {
    if (pen_from_handle(obj)) return 1;    // OBJ_PEN
    if (brush_from_handle(obj)) return 2;  // OBJ_BRUSH
    if (palette_from_handle(obj)) return 5; // OBJ_PAL
    if (font_from_handle(obj)) return 6;   // OBJ_FONT
    if (bitmap_from_handle(obj)) return 7; // OBJ_BITMAP
    if (region_from_handle(obj)) return 8; // OBJ_REGION
    if (dc_from_handle(obj)) return 3;     // OBJ_DC
    if (metafile_from_handle(obj)) return 13; // OBJ_ENHMETAFILE
    return 0;
}

BOOL MEW4GAPI SetColorAdjustment(u32 hdc, const void* adj) {
    (void)hdc; (void)adj;
    return TRUE_;
}

u32 MEW4GAPI SetMapperFlags(u32 hdc, u32 flags) {
    (void)hdc;
    return flags;
}

BOOL MEW4GAPI OffsetWindowOrgEx(u32 hdc, i32 dx, i32 dy, POINT* old) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return FALSE_;
    if (old) { old->x = dc->wnd_org_x; old->y = dc->wnd_org_y; }
    dc->wnd_org_x += dx;
    dc->wnd_org_y += dy;
    return TRUE_;
}

i32 MEW4GAPI StartDocA(u32 hdc, const void* info) {
    if (!info)
        return 0;
    const u8* p = (const u8*)info;
    const char* name = *(const char* const*)(p + 4);
    if (!name)
        return 1;
    u16 wide[256] = {};
    utf8_to_utf16(name, -1, wide, ARRAY_SIZE(wide));
    struct { u32 cbSize; const u16* doc_name; const u16* output; const u16* datatype; } wi = {};
    wi.doc_name = wide;
    return StartDocW(hdc, &wi);
}

BOOL MEW4GAPI GetViewportOrgEx(u32 hdc, POINT* out) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !out)
        return FALSE_;
    out->x = dc->vp_org_x;
    out->y = dc->vp_org_y;
    return TRUE_;
}

BOOL MEW4GAPI GetWindowExtEx(u32 hdc, SIZE* out) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !out)
        return FALSE_;
    out->cx = dc->wnd_ext_x;
    out->cy = dc->wnd_ext_y;
    return TRUE_;
}

BOOL MEW4GAPI GetViewportExtEx(u32 hdc, SIZE* out) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !out)
        return FALSE_;
    out->cx = dc->vp_ext_x;
    out->cy = dc->vp_ext_y;
    return TRUE_;
}

i32 MEW4GAPI GetROP2(u32 hdc) {
    DcObj* dc = dc_from_handle(hdc);
    return dc ? (i32)dc->rop2 : 0;
}

i32 MEW4GAPI GetStretchBltMode(u32 hdc) {
    DcObj* dc = dc_from_handle(hdc);
    return dc ? (i32)dc->stretch_mode : 0;
}

u32 MEW4GAPI GetBoundsRect(u32 hdc, RECT* out, u32 flags) {
    (void)flags;
    DcObj* dc = dc_from_handle(hdc);
    if (!out)
        return 0;
    if (dc && dc->surface) {
        out->left = 0;
        out->top = 0;
        out->right = dc->surface->width;
        out->bottom = dc->surface->height;
    } else {
        *out = {0, 0, 0, 0};
    }
    return 1;
}

BOOL MEW4GAPI ModifyWorldTransform(u32 hdc, const void* xform, u32 mode) {
    (void)hdc; (void)xform; (void)mode;
    return TRUE_;
}

BOOL MEW4GAPI SetWorldTransform(u32 hdc, const void* xform) {
    (void)hdc; (void)xform;
    return TRUE_;
}

i32 MEW4GAPI SetGraphicsMode(u32 hdc, i32 mode) {
    (void)hdc;
    (void)mode;
    return 1; // GM_COMPATIBLE
}

static const ModuleExport g_gdi32_exports[] = {
    {"GetTextExtentPointA", 0, (void*)(uptr)&GetTextExtentPointA, nullptr},
    {"GetTextExtentPointW", 0, (void*)(uptr)&GetTextExtentPointW, nullptr},
    {"DPtoLP", 0, (void*)(uptr)&DPtoLP, nullptr},
    {"LPtoDP", 0, (void*)(uptr)&LPtoDP, nullptr},
    {"SetBitmapBits", 0, (void*)(uptr)&SetBitmapBits, nullptr},
    {"GetBitmapBits", 0, (void*)(uptr)&GetBitmapBits, nullptr},
    {"GetOutlineTextMetricsW", 0, (void*)(uptr)&GetOutlineTextMetricsW, nullptr},
    {"GetMapMode", 0, (void*)(uptr)&GetMapMode, nullptr},
    {"SetPaletteEntries", 0, (void*)(uptr)&SetPaletteEntries, nullptr},
    {"GetTextFaceW", 0, (void*)(uptr)&GetTextFaceW, nullptr},
    {"GetSystemPaletteUse", 0, (void*)(uptr)&GetSystemPaletteUse, nullptr},
    {"SetSystemPaletteUse", 0, (void*)(uptr)&SetSystemPaletteUse, nullptr},
    {"UnrealizeObject", 0, (void*)(uptr)&UnrealizeObject, nullptr},
    {"EnumFontsA", 0, (void*)(uptr)&EnumFontsA, nullptr},
    {"GetCharABCWidthsA", 0, (void*)(uptr)&GetCharABCWidthsA, nullptr},
    {"GetCharABCWidthsFloatA", 0, (void*)(uptr)&GetCharABCWidthsFloatA, nullptr},
    {"GetCharABCWidthsFloatW", 0, (void*)(uptr)&GetCharABCWidthsFloatW, nullptr},
    {"GetKerningPairsA", 0, (void*)(uptr)&GetKerningPairsA, nullptr},
    {"GetCharWidthI", 0, (void*)(uptr)&GetCharWidthI, nullptr},
    {"GetCharABCWidthsI", 0, (void*)(uptr)&GetCharABCWidthsI, nullptr},
    {"GetFontUnicodeRanges", 0, (void*)(uptr)&GetFontUnicodeRanges, nullptr},
    {"GetCharWidth32A", 0, (void*)(uptr)&GetCharWidth32A, nullptr},
    {"GetCharWidth32W", 0, (void*)(uptr)&GetCharWidth32W, nullptr},
    {"GetTextExtentPointI", 0, (void*)(uptr)&GetTextExtentPointI, nullptr},
    {"GetTextExtentExPointI", 0, (void*)(uptr)&GetTextExtentExPointI, nullptr},
    {"CreateICA", 0, (void*)(uptr)&CreateICA, nullptr},
    {"CopyEnhMetaFileA", 0, (void*)(uptr)&CopyEnhMetaFileA, nullptr},
    {"CreateEnhMetaFileA", 0, (void*)(uptr)&CreateEnhMetaFileA, nullptr},
    {"AddFontMemResourceEx", 0, (void*)(uptr)&AddFontMemResourceEx, nullptr},
    {"GetEnhMetaFileBits", 0, (void*)(uptr)&GetEnhMetaFileBits, nullptr},
    {"SetEnhMetaFileBits", 0, (void*)(uptr)&SetEnhMetaFileBits, nullptr},
    {"IntersectClipRect", 0, (void*)(uptr)&IntersectClipRect, nullptr},
    {"GetWindowOrgEx", 0, (void*)(uptr)&GetWindowOrgEx, nullptr},
    {"GetEnhMetaFilePaletteEntries", 0, (void*)(uptr)&GetEnhMetaFilePaletteEntries, nullptr},
    {"GetEnhMetaFileDescriptionA", 0, (void*)(uptr)&GetEnhMetaFileDescriptionA, nullptr},
    {"GetEnhMetaFileDescriptionW", 0, (void*)(uptr)&GetEnhMetaFileDescriptionW, nullptr},
    {"GetDCOrgEx", 0, (void*)(uptr)&GetDCOrgEx, nullptr},
    {"GetCurrentPositionEx", 0, (void*)(uptr)&GetCurrentPositionEx, nullptr},
    {"GetBrushOrgEx", 0, (void*)(uptr)&GetBrushOrgEx, nullptr},
    {"GetPolyFillMode", 0, (void*)(uptr)&GetPolyFillMode, nullptr},
    {"EnumFontFamiliesExA", 0, (void*)(uptr)&EnumFontFamiliesExA, nullptr},
    {"CreatePenIndirect", 0, (void*)(uptr)&CreatePenIndirect, nullptr},
    {"CreateHalftonePalette", 0, (void*)(uptr)&CreateHalftonePalette, nullptr},
    {"AddFontResourceA", 0, (void*)(uptr)&AddFontResourceA, nullptr},
    {"AddFontResourceW", 0, (void*)(uptr)&AddFontResourceW, nullptr},
    {"EnumFontFamiliesA", 0, (void*)(uptr)&EnumFontFamiliesA, nullptr},
    {"EnumFontFamiliesW", 0, (void*)(uptr)&EnumFontFamiliesW, nullptr},
    {"CreateMetaFileA", 0, (void*)(uptr)&CreateMetaFileA, nullptr},
    {"CreateMetaFileW", 0, (void*)(uptr)&CreateMetaFileW, nullptr},
    {"CopyMetaFileA", 0, (void*)(uptr)&CopyMetaFileA, nullptr},
    {"CopyMetaFileW", 0, (void*)(uptr)&CopyMetaFileW, nullptr},
    {"AbortDoc", 0, (void*)(uptr)&AbortDoc, nullptr},
    {"SetRectRgn", 0, (void*)(uptr)&SetRectRgn, nullptr},
    {"CreateDIBPatternBrushPt", 0, (void*)(uptr)&CreateDIBPatternBrushPt, nullptr},
    {"PlayMetaFile", 0, (void*)(uptr)&PlayMetaFile, nullptr},
    {"EnumMetaFile", 0, (void*)(uptr)&EnumMetaFile, nullptr},
    {"GetObjectType", 0, (void*)(uptr)&GetObjectType, nullptr},
    {"PlayMetaFileRecord", 0, (void*)(uptr)&PlayMetaFileRecord, nullptr},
    {"SelectClipPath", 0, (void*)(uptr)&SelectClipPath, nullptr},
    {"GetClipRgn", 0, (void*)(uptr)&GetClipRgn, nullptr},
    {"PolyBezierTo", 0, (void*)(uptr)&PolyBezierTo, nullptr},
    {"SetColorAdjustment", 0, (void*)(uptr)&SetColorAdjustment, nullptr},
    {"PolylineTo", 0, (void*)(uptr)&PolylineTo, nullptr},
    {"PolyDraw", 0, (void*)(uptr)&PolyDraw, nullptr},
    {"SetArcDirection", 0, (void*)(uptr)&SetArcDirection, nullptr},
    {"ArcTo", 0, (void*)(uptr)&ArcTo, nullptr},
    {"SetMapperFlags", 0, (void*)(uptr)&SetMapperFlags, nullptr},
    {"SetTextCharacterExtra", 0, (void*)(uptr)&SetTextCharacterExtra, nullptr},
    {"SetTextJustification", 0, (void*)(uptr)&SetTextJustification, nullptr},
    {"OffsetClipRgn", 0, (void*)(uptr)&OffsetClipRgn, nullptr},
    {"OffsetWindowOrgEx", 0, (void*)(uptr)&OffsetWindowOrgEx, nullptr},
    {"StartDocA", 0, (void*)(uptr)&StartDocA, nullptr},
    {"CloseMetaFile", 0, (void*)(uptr)&CloseMetaFile, nullptr},
    {"DeleteMetaFile", 0, (void*)(uptr)&DeleteMetaFile, nullptr},
    {"GetViewportOrgEx", 0, (void*)(uptr)&GetViewportOrgEx, nullptr},
    {"GetWindowExtEx", 0, (void*)(uptr)&GetWindowExtEx, nullptr},
    {"GetViewportExtEx", 0, (void*)(uptr)&GetViewportExtEx, nullptr},
    {"GetROP2", 0, (void*)(uptr)&GetROP2, nullptr},
    {"GetBkMode", 0, (void*)(uptr)&GetBkMode, nullptr},
    {"GetNearestColor", 0, (void*)(uptr)&GetNearestColor, nullptr},
    {"GetStretchBltMode", 0, (void*)(uptr)&GetStretchBltMode, nullptr},
    {"GetCharWidthA", 0, (void*)(uptr)&GetCharWidthA, nullptr},
    {"GetCharWidthW", 0, (void*)(uptr)&GetCharWidthW, nullptr},
    {"AddFontResourceExA", 0, (void*)(uptr)&AddFontResourceExA, nullptr},
    {"AddFontResourceExW", 0, (void*)(uptr)&AddFontResourceExW, nullptr},
    {"CreateRoundRectRgn", 0, (void*)(uptr)&CreateRoundRectRgn, nullptr},
    {"FillRgn", 0, (void*)(uptr)&FillRgn, nullptr},
    {"GetBoundsRect", 0, (void*)(uptr)&GetBoundsRect, nullptr},
    {"SetPixelV", 0, (void*)(uptr)&SetPixelV, nullptr},
    {"FrameRgn", 0, (void*)(uptr)&FrameRgn, nullptr},
    {"GetTextCharsetInfo", 0, (void*)(uptr)&GetTextCharsetInfo, nullptr},
    {"CreateEllipticRgn", 0, (void*)(uptr)&CreateEllipticRgn, nullptr},
    {"ModifyWorldTransform", 0, (void*)(uptr)&ModifyWorldTransform, nullptr},
    {"SetWorldTransform", 0, (void*)(uptr)&SetWorldTransform, nullptr},
    {"SetGraphicsMode", 0, (void*)(uptr)&SetGraphicsMode, nullptr},
    {"RemoveFontResourceA", 0, (void*)(uptr)&RemoveFontResourceA, nullptr},
    {"RemoveFontResourceW", 0, (void*)(uptr)&RemoveFontResourceW, nullptr},
    {"PlgBlt", 0, (void*)(uptr)&PlgBlt, nullptr},
    {"RemoveFontMemResourceEx", 0, (void*)(uptr)&RemoveFontMemResourceEx, nullptr},
    {"RemoveFontResourceExA", 0, (void*)(uptr)&RemoveFontResourceExA, nullptr},
    {"RemoveFontResourceExW", 0, (void*)(uptr)&RemoveFontResourceExW, nullptr},
    {"GetBitmapDimensionEx", 0, (void*)(uptr)&GetBitmapDimensionEx, nullptr},
    {"Arc", 0, (void*)(uptr)&Arc, nullptr},
    {"CloseEnhMetaFile", 0, (void*)(uptr)&CloseEnhMetaFile, nullptr},
    {"CombineRgn", 0, (void*)(uptr)&CombineRgn, nullptr},
    {"CopyEnhMetaFileW", 0, (void*)(uptr)&CopyEnhMetaFileW, nullptr},
    {"CreateBitmapIndirect", 0, (void*)(uptr)&CreateBitmapIndirect, nullptr},
    {"CreateDIBitmap", 0, (void*)(uptr)&CreateDIBitmap, nullptr},
    {"CreateEnhMetaFileW", 0, (void*)(uptr)&CreateEnhMetaFileW, nullptr},
    {"CreateHatchBrush", 0, (void*)(uptr)&CreateHatchBrush, nullptr},
    {"CreateICW", 0, (void*)(uptr)&CreateICW, nullptr},
    {"CreatePalette", 0, (void*)(uptr)&CreatePalette, nullptr},
    {"CreatePatternBrush", 0, (void*)(uptr)&CreatePatternBrush, nullptr},
    {"CreatePolygonRgn", 0, (void*)(uptr)&CreatePolygonRgn, nullptr},
    {"CreateRectRgn", 0, (void*)(uptr)&CreateRectRgn, nullptr},
    {"CreateRectRgnIndirect", 0, (void*)(uptr)&CreateRectRgnIndirect, nullptr},
    {"DeleteEnhMetaFile", 0, (void*)(uptr)&DeleteEnhMetaFile, nullptr},
    {"EndDoc", 0, (void*)(uptr)&EndDoc, nullptr},
    {"EndPage", 0, (void*)(uptr)&EndPage, nullptr},
    {"EnumFontFamiliesExW", 0, (void*)(uptr)&EnumFontFamiliesExW, nullptr},
    {"EqualRgn", 0, (void*)(uptr)&EqualRgn, nullptr},
    {"Escape", 0, (void*)(uptr)&Escape, nullptr},
    {"ExcludeClipRect", 0, (void*)(uptr)&ExcludeClipRect, nullptr},
    {"ExtCreatePen", 0, (void*)(uptr)&ExtCreatePen, nullptr},
    {"ExtCreateRegion", 0, (void*)(uptr)&ExtCreateRegion, nullptr},
    {"ExtEscape", 0, (void*)(uptr)&ExtEscape, nullptr},
    {"ExtFloodFill", 0, (void*)(uptr)&ExtFloodFill, nullptr},
    {"ExtSelectClipRgn", 0, (void*)(uptr)&ExtSelectClipRgn, nullptr},
    {"GdiFlush", 0, (void*)(uptr)&GdiFlush, nullptr},
    {"GetBkColor", 0, (void*)(uptr)&GetBkColor, nullptr},
    {"GetCharABCWidthsW", 0, (void*)(uptr)&GetCharABCWidthsW, nullptr},
    {"GetCharacterPlacementA", 0, (void*)(uptr)&GetCharacterPlacementA, nullptr},
    {"GetCharacterPlacementW", 0, (void*)(uptr)&GetCharacterPlacementW, nullptr},
    {"GetClipBox", 0, (void*)(uptr)&GetClipBox, nullptr},
    {"GetCurrentObject", 0, (void*)(uptr)&GetCurrentObject, nullptr},
    {"GetDIBColorTable", 0, (void*)(uptr)&GetDIBColorTable, nullptr},
    {"GetEnhMetaFileHeader", 0, (void*)(uptr)&GetEnhMetaFileHeader, nullptr},
    {"GetEnhMetaFileW", 0, (void*)(uptr)&GetEnhMetaFileW, nullptr},
    {"GetFontLanguageInfo", 0, (void*)(uptr)&GetFontLanguageInfo, nullptr},
    {"GetKerningPairsW", 0, (void*)(uptr)&GetKerningPairsW, nullptr},
    {"GetMetaFileBitsEx", 0, (void*)(uptr)&GetMetaFileBitsEx, nullptr},
    {"GetNearestPaletteIndex", 0, (void*)(uptr)&GetNearestPaletteIndex, nullptr},
    {"GetOutlineTextMetricsA", 0, (void*)(uptr)&GetOutlineTextMetricsA, nullptr},
    {"GetPaletteEntries", 0, (void*)(uptr)&GetPaletteEntries, nullptr},
    {"GetRegionData", 0, (void*)(uptr)&GetRegionData, nullptr},
    {"GetRgnBox", 0, (void*)(uptr)&GetRgnBox, nullptr},
    {"GetSystemPaletteEntries", 0, (void*)(uptr)&GetSystemPaletteEntries, nullptr},
    {"GetTextColor", 0, (void*)(uptr)&GetTextColor, nullptr},
    {"GetWinMetaFileBits", 0, (void*)(uptr)&GetWinMetaFileBits, nullptr},
    {"MaskBlt", 0, (void*)(uptr)&MaskBlt, nullptr},
    {"OffsetRgn", 0, (void*)(uptr)&OffsetRgn, nullptr},
    {"OffsetViewportOrgEx", 0, (void*)(uptr)&OffsetViewportOrgEx, nullptr},
    {"Pie", 0, (void*)(uptr)&Pie, nullptr},
    {"PlayEnhMetaFile", 0, (void*)(uptr)&PlayEnhMetaFile, nullptr},
    {"PolyBezier", 0, (void*)(uptr)&PolyBezier, nullptr},
    {"PolyPolygon", 0, (void*)(uptr)&PolyPolygon, nullptr},
    {"Polygon", 0, (void*)(uptr)&Polygon, nullptr},
    {"Polyline", 0, (void*)(uptr)&Polyline, nullptr},
    {"PtInRegion", 0, (void*)(uptr)&PtInRegion, nullptr},
    {"PtVisible", 0, (void*)(uptr)&PtVisible, nullptr},
    {"RealizePalette", 0, (void*)(uptr)&RealizePalette, nullptr},
    {"RectInRegion", 0, (void*)(uptr)&RectInRegion, nullptr},
    {"RectVisible", 0, (void*)(uptr)&RectVisible, nullptr},
    {"RestoreDC", 0, (void*)(uptr)&RestoreDC, nullptr},
    {"RoundRect", 0, (void*)(uptr)&RoundRect, nullptr},
    {"SaveDC", 0, (void*)(uptr)&SaveDC, nullptr},
    {"ScaleViewportExtEx", 0, (void*)(uptr)&ScaleViewportExtEx, nullptr},
    {"ScaleWindowExtEx", 0, (void*)(uptr)&ScaleWindowExtEx, nullptr},
    {"SelectClipRgn", 0, (void*)(uptr)&SelectClipRgn, nullptr},
    {"SelectPalette", 0, (void*)(uptr)&SelectPalette, nullptr},
    {"SetAbortProc", 0, (void*)(uptr)&SetAbortProc, nullptr},
    {"SetBrushOrgEx", 0, (void*)(uptr)&SetBrushOrgEx, nullptr},
    {"SetDIBColorTable", 0, (void*)(uptr)&SetDIBColorTable, nullptr},
    {"SetMapMode", 0, (void*)(uptr)&SetMapMode, nullptr},
    {"SetMetaFileBitsEx", 0, (void*)(uptr)&SetMetaFileBitsEx, nullptr},
    {"SetPolyFillMode", 0, (void*)(uptr)&SetPolyFillMode, nullptr},
    {"SetROP2", 0, (void*)(uptr)&SetROP2, nullptr},
    {"SetStretchBltMode", 0, (void*)(uptr)&SetStretchBltMode, nullptr},
    {"SetViewportExtEx", 0, (void*)(uptr)&SetViewportExtEx, nullptr},
    {"SetViewportOrgEx", 0, (void*)(uptr)&SetViewportOrgEx, nullptr},
    {"SetWinMetaFileBits", 0, (void*)(uptr)&SetWinMetaFileBits, nullptr},
    {"SetWindowExtEx", 0, (void*)(uptr)&SetWindowExtEx, nullptr},
    {"SetWindowOrgEx", 0, (void*)(uptr)&SetWindowOrgEx, nullptr},
    {"StartDocW", 0, (void*)(uptr)&StartDocW, nullptr},
    {"StartPage", 0, (void*)(uptr)&StartPage, nullptr},
    {"TranslateCharsetInfo", 0, (void*)(uptr)&TranslateCharsetInfo, nullptr},
    {"CreateFontA", 0, (void*)(uptr)&CreateFontA, nullptr},
    {"CreateFontW", 0, (void*)(uptr)&CreateFontW, nullptr},
    {"CreateFontIndirectA", 0, (void*)(uptr)&CreateFontIndirectA, nullptr},
    {"CreateFontIndirectW", 0, (void*)(uptr)&CreateFontIndirectW, nullptr},
    {"GetStockObject", 0, (void*)(uptr)&GetStockObject, nullptr},
    {"CreateSolidBrush", 0, (void*)(uptr)&CreateSolidBrush, nullptr},
    {"CreateBrushIndirect", 0, (void*)(uptr)&CreateBrushIndirect, nullptr},
    {"CreatePen", 0, (void*)(uptr)&CreatePen, nullptr},
    {"MoveToEx", 0, (void*)(uptr)&MoveToEx, nullptr},
    {"LineTo", 0, (void*)(uptr)&LineTo, nullptr},
    {"Rectangle", 0, (void*)(uptr)&Rectangle, nullptr},
    {"Ellipse", 0, (void*)(uptr)&Ellipse, nullptr},
    {"SelectObject", 0, (void*)(uptr)&SelectObject, nullptr},
    {"DeleteObject", 0, (void*)(uptr)&DeleteObject, nullptr},
    {"CreateCompatibleBitmap", 0, (void*)(uptr)&CreateCompatibleBitmap, nullptr},
    {"CreateBitmap", 0, (void*)(uptr)&CreateBitmap, nullptr},
    {"CreateDIBSection", 0, (void*)(uptr)&CreateDIBSection, nullptr},
    {"GetObjectA", 0, (void*)(uptr)&GetObjectA, nullptr},
    {"GetObjectW", 0, (void*)(uptr)&GetObjectW, nullptr},
    {"GetDIBits", 0, (void*)(uptr)&GetDIBits, nullptr},
    {"SetDIBits", 0, (void*)(uptr)&SetDIBits, nullptr},
    {"SetDIBitsToDevice", 0, (void*)(uptr)&SetDIBitsToDevice, nullptr},
    {"StretchDIBits", 0, (void*)(uptr)&StretchDIBits, nullptr},
    {"GetPixel", 0, (void*)(uptr)&GetPixel, nullptr},
    {"SetPixel", 0, (void*)(uptr)&SetPixel, nullptr},
    {"CreateCompatibleDC", 0, (void*)(uptr)&CreateCompatibleDC, nullptr},
    {"DeleteDC", 0, (void*)(uptr)&DeleteDC, nullptr},
    {"TextOutA", 0, (void*)(uptr)&TextOutA, nullptr},
    {"TextOutW", 0, (void*)(uptr)&TextOutW, nullptr},
    {"ExtTextOutA", 0, (void*)(uptr)&ExtTextOutA, nullptr},
    {"ExtTextOutW", 0, (void*)(uptr)&ExtTextOutW, nullptr},
    {"GetTextExtentPoint32A", 0, (void*)(uptr)&GetTextExtentPoint32A, nullptr},
    {"GetTextExtentPoint32W", 0, (void*)(uptr)&GetTextExtentPoint32W, nullptr},
    {"GetTextMetricsA", 0, (void*)(uptr)&GetTextMetricsA, nullptr},
    {"GetTextExtentExPointA", 0, (void*)(uptr)&GetTextExtentExPointA, nullptr},
    {"GetTextExtentExPointW", 0, (void*)(uptr)&GetTextExtentExPointW, nullptr},
    {"GetGlyphIndicesA", 0, (void*)(uptr)&GetGlyphIndicesA, nullptr},
    {"GetGlyphIndicesW", 0, (void*)(uptr)&GetGlyphIndicesW, nullptr},
    {"GetGlyphOutlineA", 0, (void*)(uptr)&GetGlyphOutlineA, nullptr},
    {"GetGlyphOutlineW", 0, (void*)(uptr)&GetGlyphOutlineW, nullptr},
    {"GetTextMetricsW", 0, (void*)(uptr)&GetTextMetricsW, nullptr},
    {"GetTextFaceA", 0, (void*)(uptr)&GetTextFaceA, nullptr},
    {"SetTextColor", 0, (void*)(uptr)&SetTextColor, nullptr},
    {"SetBkColor", 0, (void*)(uptr)&SetBkColor, nullptr},
    {"SetBkMode", 0, (void*)(uptr)&SetBkMode, nullptr},
    {"SetTextAlign", 0, (void*)(uptr)&SetTextAlign, nullptr},
    {"GetTextAlign", 0, (void*)(uptr)&GetTextAlign, nullptr},
    {"GetDeviceCaps", 0, (void*)(uptr)&GetDeviceCaps, nullptr},
    {"GetDeviceGammaRamp", 0, (void*)(uptr)&GetDeviceGammaRamp, nullptr},
    {"SetDeviceGammaRamp", 0, (void*)(uptr)&SetDeviceGammaRamp, nullptr},
    {"BitBlt", 0, (void*)(uptr)&BitBlt, nullptr},
    {"StretchBlt", 0, (void*)(uptr)&StretchBlt, nullptr},
    {"PatBlt", 0, (void*)(uptr)&PatBlt, nullptr},
    {"D3DKMTOpenAdapterFromHdc", 0, (void*)(uptr)&D3DKMTOpenAdapterFromHdc, nullptr},
    {"D3DKMTCloseAdapter", 0, (void*)(uptr)&D3DKMTCloseAdapter, nullptr},
    {"D3DKMTEscape", 0, (void*)(uptr)&D3DKMTEscape, nullptr},
};

void gdi32_init(void) {
    Module* m = module_find("gdi32.dll");
    if (!m) {
        module_register_builtin("gdi32.dll", g_gdi32_exports,
                                (u32)ARRAY_SIZE(g_gdi32_exports), 0, nullptr);
        return;
    }
    u32 installed = 0;
    u32 missing = 0;
    for (u32 i = 0; i < (u32)ARRAY_SIZE(g_gdi32_exports); i++) {
        const ModuleExport* e = &g_gdi32_exports[i];
        if (module_set_export_fn(m, e->name, e->fn))
            installed++;
        else if (module_add_export(m, e->name, e->fn))
            installed++;
        else {
            missing++;
            LOG_WARN("gdi32: mew4g manifest has no export '%s'", e->name);
        }
    }
    module_add_export(m, "CreateDCA", (void*)(uptr)&CreateDCA);
    module_add_export(m, "CreateDCW", (void*)(uptr)&CreateDCW);
    // FillRect is also exported from user32 (below), but gdi32.dll exports it
    // too and the manifest has a separate slot for that DLL.
    module_set_export_fn(m, "FillRect", (void*)(uptr)&FillRect);
    LOG_DEBUG("gdi32: installed %u implemented exports (%u not in manifest)", installed,
             missing);

    // These live in user32.dll in Windows, and in mew4g's user32 manifest.
    Module* u = module_find("user32.dll");
    if (u) {
        module_set_export_fn(u, "GetDC", (void*)(uptr)&GetDC);
        module_set_export_fn(u, "ReleaseDC", (void*)(uptr)&ReleaseDC);
        module_set_export_fn(u, "BeginPaint", (void*)(uptr)&BeginPaint);
        module_set_export_fn(u, "EndPaint", (void*)(uptr)&EndPaint);
        module_set_export_fn(u, "DrawTextA", (void*)(uptr)&DrawTextA);
        module_set_export_fn(u, "DrawTextW", (void*)(uptr)&DrawTextW);
        module_set_export_fn(u, "DrawTextExA", (void*)(uptr)&DrawTextExA);
        module_set_export_fn(u, "DrawTextExW", (void*)(uptr)&DrawTextExW);
        module_set_export_fn(u, "FillRect", (void*)(uptr)&FillRect);
        module_set_export_fn(u, "FrameRect", (void*)(uptr)&FrameRect);
        module_set_export_fn(u, "DrawEdge", (void*)(uptr)&gdi_draw_edge_proc);
        module_set_export_fn(u, "DrawFocusRect", (void*)(uptr)&gdi_draw_focus_rect_proc);
        module_set_export_fn(u, "DrawFrameControl",
                             (void*)(uptr)&gdi_draw_frame_control_proc);
    }
}
