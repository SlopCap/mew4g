#include "win32/gdi/gdi_internal.h"

static void draw_text_line(DcObj* dc, i32 x, i32 y, const char* text, i32 count,
                           const RECT* clip) {
    draw_text(dc, x, y, text, count, clip);
}

static BOOL draw_text_utf8(u32 hdc, const char* text, i32 count, RECT* rect, u32 format) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->font || !text || !rect)
        return 0;
    if (count < 0)
        count = string_len_a(text);
    i32 width = text_width(dc->font, text, count);
    i32 height = (i32)(dc->font->face->size->metrics.height >> 6);
    if (height <= 0)
        height = dc->font->height;
    if (format & DT_CALCRECT) {
        rect->right = rect->left + width;
        rect->bottom = rect->top + height;
        return height;
    }
    RECT clip = *rect;
    const RECT* clip_ptr = (format & DT_NOCLIP) ? nullptr : &clip;
    bool saved_clip = dc->has_clip;
    RECT saved = dc->clip;
    if (clip_ptr) {
        dc->has_clip = true;
        dc->clip = *clip_ptr;
    }
    i32 total_height = height;
    if (!(format & DT_SINGLELINE) && (format & DT_WORDBREAK)) {
        // Greedy word wrap within the rectangle.
        const char* p = text;
        const char* end = text + count;
        i32 line_y = rect->top;
        while (p < end && line_y + height <= rect->bottom) {
            const char* line_start = p;
            const char* last_space = nullptr;
            const char* q = p;
            while (q < end && *q != '\n') {
                if (*q == ' ')
                    last_space = q;
                if (text_width(dc->font, line_start, (i32)(q - line_start + 1)) > rect->right - rect->left &&
                    last_space && last_space > line_start) {
                    q = last_space;
                    break;
                }
                q++;
            }
            const char* line_end = q;
            if (q < end && *q == '\n')
                q++;
            i32 lw = text_width(dc->font, line_start, (i32)(line_end - line_start));
            i32 lx = rect->left;
            if (format & DT_CENTER)
                lx += (rect->right - rect->left - lw) / 2;
            else if (format & DT_RIGHT)
                lx += rect->right - rect->left - lw;
            draw_text_line(dc, lx, line_y, line_start, (i32)(line_end - line_start), clip_ptr);
            line_y += height;
            total_height = line_y - rect->top;
            p = q;
            while (p < end && *p == ' ')
                p++;
        }
        if (saved_clip) {
            dc->has_clip = true;
            dc->clip = saved;
        } else {
            dc->has_clip = false;
        }
        return total_height;
    }
    i32 x = rect->left;
    if (format & DT_CENTER)
        x += (rect->right - rect->left - width) / 2;
    else if (format & DT_RIGHT)
        x += rect->right - rect->left - width;
    i32 y = rect->top;
    if (format & DT_VCENTER)
        y += (rect->bottom - rect->top - height) / 2;
    else if (format & DT_BOTTOM)
        y = rect->bottom - height;
    draw_text_line(dc, x, y, text, count, clip_ptr);
    if (saved_clip) {
        dc->has_clip = true;
        dc->clip = saved;
    } else {
        dc->has_clip = false;
    }
    return total_height;
}

BOOL MEW4GAPI DrawTextA(u32 hdc, const char* text, i32 count, RECT* rect, u32 format) {
    if (!text)
        return 0;
    if (count < 0)
        count = string_len_a(text);
    if (count > 0x1fffffff)
        return 0;
    i32 cap = count * 3 + 1;
    char* tmp = (char*)malloc((usize)cap);
    if (!tmp)
        return 0;
    i32 ulen = acp_to_utf8(text, count, tmp, cap);
    BOOL r = draw_text_utf8(hdc, tmp, ulen, rect, format);
    free(tmp);
    return r;
}

BOOL MEW4GAPI DrawTextW(u32 hdc, const u16* text, i32 count, RECT* rect, u32 format) {
    if (!text)
        return 0;
    if (count < 0)
        count = string_len_w(text);
    if (count > 0x1fffffff)
        return 0;
    i32 cap = count * 4 + 1;
    char* tmp = (char*)malloc((usize)cap);
    if (!tmp)
        return 0;
    i32 ulen = utf16_to_utf8(text, count, tmp, cap);
    BOOL r = draw_text_utf8(hdc, tmp, ulen, rect, format);
    free(tmp);
    return r;
}

BOOL MEW4GAPI DrawTextExA(u32 hdc, const char* text, i32 count, RECT* rect, u32 format,
                        void* params) {
    (void)params;
    return DrawTextA(hdc, text, count, rect, format);
}

BOOL MEW4GAPI DrawTextExW(u32 hdc, const u16* text, i32 count, RECT* rect, u32 format,
                        void* params) {
    (void)params;
    return DrawTextW(hdc, text, count, rect, format);
}

BOOL MEW4GAPI GetTextExtentExPointA(u32 hdc, const char* text, i32 count, i32 max_extent,
                                  i32* fit, i32* dx, SIZE* size) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->font || !dc->font->face || !text || !size)
        return FALSE_;
    if (count < 0)
        count = string_len_a(text);
    FtLock lock;
    i32 total = 0;
    const char* p = text;
    const char* end = text + count;
    i32 index = 0;
    i32 fit_count = 0;
    while (p < end) {
        const char* start = p;
        i32 cp = utf8_cp(&p, end);
        if (cp < 0)
            break;
        FT_UInt gi = FT_Get_Char_Index(dc->font->face, (FT_ULong)cp);
        i32 adv = 0;
        if (FT_Load_Glyph(dc->font->face, gi, FT_LOAD_DEFAULT) == 0)
            adv = (i32)(dc->font->face->glyph->advance.x >> 6);
        total += adv;
        if (dx)
            dx[index] = total;
        if (max_extent >= 0 && total <= max_extent)
            fit_count = index + 1;
        index++;
        (void)start;
    }
    size->cx = total;
    size->cy = (i32)(dc->font->face->size->metrics.height >> 6);
    if (fit)
        *fit = fit_count;
    return TRUE_;
}

BOOL MEW4GAPI GetTextExtentExPointW(u32 hdc, const u16* text, i32 count, i32 max_extent,
                                  i32* fit, i32* dx, SIZE* size) {
    if (!text)
        return FALSE_;
    if (count < 0)
        count = string_len_w(text);
    if (count > 0x1fffffff)
        return FALSE_;
    i32 cap = count * 4 + 1;
    char* tmp = (char*)malloc((usize)cap);
    if (!tmp)
        return FALSE_;
    utf16_to_utf8(text, count, tmp, cap);
    BOOL r = GetTextExtentExPointA(hdc, tmp, -1, max_extent, fit, dx, size);
    free(tmp);
    return r;
}

u32 MEW4GAPI GetGlyphIndicesA(u32 hdc, const char* text, i32 count, u16* indices, u32 flags) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->font || !dc->font->face || !text || !indices)
        return 0xffffffffu;
    if (count < 0)
        count = string_len_a(text);
    FtLock lock;
    const char* p = text;
    const char* end = text + count;
    i32 i = 0;
    while (p < end && i < count) {
        i32 cp = utf8_cp(&p, end);
        if (cp < 0)
            break;
        FT_UInt gi = FT_Get_Char_Index(dc->font->face, (FT_ULong)cp);
        if (!gi && (flags & GGI_MARK_NONEXISTING_GLYPHS))
            indices[i] = 0xffff;
        else
            indices[i] = (u16)gi;
        i++;
    }
    return (u32)i;
}

u32 MEW4GAPI GetGlyphIndicesW(u32 hdc, const u16* text, i32 count, u16* indices, u32 flags) {
    if (!text)
        return 0xffffffffu;
    if (count < 0)
        count = string_len_w(text);
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->font || !dc->font->face || !indices)
        return 0xffffffffu;
    FtLock lock;
    for (i32 i = 0; i < count; i++) {
        FT_UInt gi = FT_Get_Char_Index(dc->font->face, text[i]);
        if (!gi && (flags & GGI_MARK_NONEXISTING_GLYPHS))
            indices[i] = 0xffff;
        else
            indices[i] = (u16)gi;
    }
    return (u32)count;
}

u32 MEW4GAPI GetGlyphOutlineA(u32 hdc, u32 ch, u32 format, GLYPHMETRICS* gm, u32 buffer_size,
                            void* buffer, const MAT2* mat) {
    (void)buffer_size;
    (void)buffer;
    (void)mat;
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->font || !dc->font->face || !gm)
        return 0xffffffffu;
    FtLock lock;
    FT_UInt gi = (format & GGO_GLYPH_INDEX) ? ch : FT_Get_Char_Index(dc->font->face, ch);
    if (FT_Load_Glyph(dc->font->face, gi, FT_LOAD_DEFAULT) != 0)
        return 0xffffffffu;
    FT_GlyphSlot slot = dc->font->face->glyph;
    if ((format & 0x0f) == GGO_METRICS) {
        gm->gmBlackBoxX = (u32)(slot->metrics.width >> 6);
        gm->gmBlackBoxY = (u32)(slot->metrics.height >> 6);
        gm->gmptGlyphOrigin.x = (i32)(slot->metrics.horiBearingX >> 6);
        gm->gmptGlyphOrigin.y = (i32)(slot->metrics.horiBearingY >> 6);
        gm->gmCellIncX = (i16)(slot->advance.x >> 6);
        gm->gmCellIncY = (i16)(slot->advance.y >> 6);
        return 0;
    }
    u32 fmt_mode = format & 0x0f;
    if (fmt_mode == 4u || fmt_mode == 5u || fmt_mode == 6u) {
        // GGO_GRAY2_BITMAP (0..4), GGO_GRAY4_BITMAP (0..16), GGO_GRAY8_BITMAP (0..64)
        if (FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL) != 0)
            return 0xffffffffu;
        u32 width = slot->bitmap.width;
        u32 rows = slot->bitmap.rows;
        u32 pitch = (width + 3u) & ~3u; // GDI rows are DWORD aligned
        u32 need = pitch * rows;
        gm->gmBlackBoxX = width;
        gm->gmBlackBoxY = rows;
        gm->gmptGlyphOrigin.x = slot->bitmap_left;
        gm->gmptGlyphOrigin.y = slot->bitmap_top;
        gm->gmCellIncX = (i16)(slot->advance.x >> 6);
        gm->gmCellIncY = (i16)(slot->advance.y >> 6);
        if (!buffer || buffer_size < need)
            return need;
        u32 max_level = (fmt_mode == 4u) ? 4u : (fmt_mode == 5u ? 16u : 64u);
        u8* dst = (u8*)buffer;
        memset(dst, 0, need);
        if (slot->bitmap.buffer && slot->bitmap.pitch > 0) {
            for (u32 row = 0; row < rows; row++) {
                const u8* src_row = slot->bitmap.buffer + (usize)row * (usize)slot->bitmap.pitch;
                u8* dst_row = dst + (usize)row * pitch;
                for (u32 col = 0; col < width; col++)
                    dst_row[col] = (u8)(((u32)src_row[col] * max_level + 127u) / 255u);
            }
        }
        return need;
    }
    if ((format & 0x0f) == GGO_BITMAP) {
        if (FT_Render_Glyph(slot, FT_RENDER_MODE_MONO) != 0)
            return 0xffffffffu;
        u32 width = slot->bitmap.width;
        u32 rows = slot->bitmap.rows;
        u32 pitch = ((width + 31) / 32) * 4; // GDI rows are DWORD aligned
        u32 need = pitch * rows;
        gm->gmBlackBoxX = width;
        gm->gmBlackBoxY = rows;
        gm->gmptGlyphOrigin.x = slot->bitmap_left;
        gm->gmptGlyphOrigin.y = slot->bitmap_top;
        gm->gmCellIncX = (i16)(slot->advance.x >> 6);
        gm->gmCellIncY = (i16)(slot->advance.y >> 6);
        if (!buffer || buffer_size < need)
            return need;
        u8* dst = (u8*)buffer;
        memset(dst, 0, need);
        if (slot->bitmap.buffer && slot->bitmap.pitch > 0) {
            u32 row_bytes = (width + 7) / 8;
            for (u32 row = 0; row < rows; row++)
                memcpy(dst + (usize)row * pitch,
                       slot->bitmap.buffer + (usize)row * (usize)slot->bitmap.pitch,
                       row_bytes);
        }
        return need;
    }
    return 0xffffffffu;
}

u32 MEW4GAPI GetGlyphOutlineW(u32 hdc, u32 ch, u32 format, GLYPHMETRICS* gm, u32 buffer_size,
                            void* buffer, const MAT2* mat) {
    return GetGlyphOutlineA(hdc, ch, format, gm, buffer_size, buffer, mat);
}

u32 MEW4GAPI CreateFontA(i32 height, i32 width, i32 esc, i32 orient, i32 weight, u32 italic,
                       u32 underline, u32 strikeout, u32 charset, u32 outprec, u32 clipprec,
                       u32 quality, u32 pitch, const char* face) {
    (void)width; (void)esc; (void)orient; (void)underline; (void)strikeout;
    (void)charset; (void)outprec; (void)clipprec; (void)quality; (void)pitch;
    return create_font_handle(height, weight, italic != 0, face);
}

u32 MEW4GAPI CreateFontW(i32 height, i32 width, i32 esc, i32 orient, i32 weight, u32 italic,
                       u32 underline, u32 strikeout, u32 charset, u32 outprec, u32 clipprec,
                       u32 quality, u32 pitch, const u16* face) {
    char name[128];
    utf16_to_utf8(face, -1, name, sizeof(name));
    return CreateFontA(height, width, esc, orient, weight, italic, underline, strikeout,
                       charset, outprec, clipprec, quality, pitch, name);
}

static BOOL text_out_utf8(u32 hdc, i32 x, i32 y, const char* text, i32 count) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !text)
        return FALSE_;
    if (count < 0)
        count = string_len_a(text);
    draw_text(dc, x, y, text, count, dc->has_clip ? &dc->clip : nullptr);
    return TRUE_;
}

BOOL MEW4GAPI TextOutA(u32 hdc, i32 x, i32 y, const char* text, i32 count) {
    if (!text)
        return FALSE_;
    if (count < 0)
        count = string_len_a(text);
    if (count > 0x1fffffff)
        return FALSE_;
    i32 cap = count * 3 + 1;
    char* tmp = (char*)malloc((usize)cap);
    if (!tmp)
        return FALSE_;
    i32 ulen = acp_to_utf8(text, count, tmp, cap);
    BOOL r = text_out_utf8(hdc, x, y, tmp, ulen);
    free(tmp);
    return r;
}

BOOL MEW4GAPI TextOutW(u32 hdc, i32 x, i32 y, const u16* text, i32 count) {
    if (!text)
        return FALSE_;
    if (count < 0)
        count = string_len_w(text);
    if (count > 0x1fffffff)
        return FALSE_;
    i32 cap = count * 4 + 1;
    char* tmp = (char*)malloc((usize)cap);
    if (!tmp)
        return FALSE_;
    i32 ulen = utf16_to_utf8(text, count, tmp, cap);
    BOOL r = text_out_utf8(hdc, x, y, tmp, ulen);
    free(tmp);
    return r;
}

static BOOL ext_text_out_utf8(u32 hdc, i32 x, i32 y, u32 options, const RECT* rect,
                              const char* text, u32 count, const i32* dx) {
    (void)dx;
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return FALSE_;
    if (!text && count > 0)
        return FALSE_;
    if ((options & ETO_OPAQUE) && rect && dc->surface)
        fill_rect(dc->surface, *rect, colorref_to_argb(dc->bk_color));
    if (text && count > 0) {
        RECT clip;
        const RECT* clip_ptr = nullptr;
        if ((options & ETO_CLIPPED) && rect) {
            clip = *rect;
            clip_ptr = &clip;
        } else if (dc->has_clip) {
            clip_ptr = &dc->clip;
        }
        draw_text(dc, x, y, text, (i32)count, clip_ptr);
    }
    return TRUE_;
}

BOOL MEW4GAPI ExtTextOutA(u32 hdc, i32 x, i32 y, u32 options, const RECT* rect,
                        const char* text, u32 count, const i32* dx) {
    if (!text || count == 0)
        return ext_text_out_utf8(hdc, x, y, options, rect, text, count, dx);
    if (count > 0x1fffffffu)
        return FALSE_;
    i32 cap = (i32)count * 3 + 1;
    char* tmp = (char*)malloc((usize)cap);
    if (!tmp)
        return FALSE_;
    i32 ulen = acp_to_utf8(text, (i32)count, tmp, cap);
    BOOL r = ext_text_out_utf8(hdc, x, y, options, rect, tmp, (u32)ulen, dx);
    free(tmp);
    return r;
}

BOOL MEW4GAPI ExtTextOutW(u32 hdc, i32 x, i32 y, u32 options, const RECT* rect,
                        const u16* text, u32 count, const i32* dx) {
    if (!text) {
        if (count == 0)
            return ext_text_out_utf8(hdc, x, y, options, rect, nullptr, 0, dx);
        return FALSE_;
    }
    if (count == 0)
        return ext_text_out_utf8(hdc, x, y, options, rect, "", 0, dx);
    if (count > 0x1fffffffu)
        return FALSE_;
    i32 cap = (i32)count * 4 + 1;
    char* tmp = (char*)malloc((usize)cap);
    if (!tmp)
        return FALSE_;
    i32 ulen = utf16_to_utf8(text, (i32)count, tmp, cap);
    BOOL r = ext_text_out_utf8(hdc, x, y, options, rect, tmp, (u32)ulen, dx);
    free(tmp);
    return r;
}

static BOOL get_text_extent_utf8(u32 hdc, const char* text, i32 count, SIZE* size) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->font || !dc->font->face || !text || !size)
        return FALSE_;
    if (count < 0)
        count = string_len_a(text);
    FtLock lock;
    size->cx = text_width_locked(dc->font, text, count);
    size->cy = (i32)(dc->font->face->size->metrics.height >> 6);
    return TRUE_;
}

BOOL MEW4GAPI GetTextExtentPoint32A(u32 hdc, const char* text, i32 count, SIZE* size) {
    if (!text)
        return FALSE_;
    if (count < 0)
        count = string_len_a(text);
    if (count > 0x1fffffff)
        return FALSE_;
    i32 cap = count * 3 + 1;
    char* tmp = (char*)malloc((usize)cap);
    if (!tmp)
        return FALSE_;
    i32 ulen = acp_to_utf8(text, count, tmp, cap);
    BOOL r = get_text_extent_utf8(hdc, tmp, ulen, size);
    free(tmp);
    return r;
}

BOOL MEW4GAPI GetTextExtentPoint32W(u32 hdc, const u16* text, i32 count, SIZE* size) {
    if (!text)
        return FALSE_;
    if (count < 0)
        count = string_len_w(text);
    if (count > 0x1fffffff)
        return FALSE_;
    i32 cap = count * 4 + 1;
    char* tmp = (char*)malloc((usize)cap);
    if (!tmp)
        return FALSE_;
    i32 ulen = utf16_to_utf8(text, count, tmp, cap);
    BOOL r = get_text_extent_utf8(hdc, tmp, ulen, size);
    free(tmp);
    return r;
}

BOOL MEW4GAPI GetTextMetricsA(u32 hdc, TEXTMETRICA* tm) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->font || !dc->font->face || !tm)
        return FALSE_;
    FtLock lock;
    FT_Size_Metrics* m = &dc->font->face->size->metrics;
    memset(tm, 0, sizeof(*tm));
    tm->tmAscent = (i32)(m->ascender >> 6);
    tm->tmDescent = (i32)(-m->descender >> 6);
    tm->tmHeight = tm->tmAscent + tm->tmDescent;
    tm->tmInternalLeading = (i32)(m->height >> 6) - tm->tmHeight;
    if (tm->tmInternalLeading < 0)
        tm->tmInternalLeading = 0;
    tm->tmAveCharWidth = (i32)(m->max_advance >> 6) / 2;
    tm->tmMaxCharWidth = (i32)(m->max_advance >> 6);
    tm->tmWeight = dc->font->weight;
    tm->tmItalic = dc->font->italic ? 1 : 0;
    tm->tmFirstChar = 32;
    tm->tmLastChar = 255;
    tm->tmDefaultChar = '?';
    tm->tmBreakChar = ' ';
    tm->tmPitchAndFamily = (u8)(TMPF_TRUETYPE_ | FF_SWISS_);
    tm->tmCharSet = (u8)ANSI_CHARSET;
    return TRUE_;
}

BOOL MEW4GAPI GetTextMetricsW(u32 hdc, void* tm) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->font || !dc->font->face || !tm)
        return FALSE_;
    FtLock lock;
    FT_Size_Metrics* m = &dc->font->face->size->metrics;
    TEXTMETRICW_* out = (TEXTMETRICW_*)tm;
    memset(out, 0, sizeof(*out));
    out->tmAscent = (i32)(m->ascender >> 6);
    out->tmDescent = (i32)(-m->descender >> 6);
    out->tmHeight = out->tmAscent + out->tmDescent;
    out->tmInternalLeading = (i32)(m->height >> 6) - out->tmHeight;
    if (out->tmInternalLeading < 0)
        out->tmInternalLeading = 0;
    out->tmAveCharWidth = (i32)(m->max_advance >> 6) / 2;
    out->tmMaxCharWidth = (i32)(m->max_advance >> 6);
    out->tmWeight = dc->font->weight;
    out->tmItalic = dc->font->italic ? 1 : 0;
    out->tmFirstChar = 32;
    out->tmLastChar = 0xffff;
    out->tmDefaultChar = '?';
    out->tmBreakChar = ' ';
    out->tmPitchAndFamily = (u8)(TMPF_TRUETYPE_ | FF_SWISS_);
    out->tmCharSet = (u8)ANSI_CHARSET;
    return TRUE_;
}

i32 MEW4GAPI GetTextFaceA(u32 hdc, i32 count, char* name) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->font)
        return 0;
    usize full = strlen(dc->font->face_name);
    if (!name)
        return (i32)(full + 1);
    if (count <= 0)
        return 0;
    usize n = full;
    if (n >= (usize)count)
        n = (usize)count - 1;
    memcpy(name, dc->font->face_name, n);
    name[n] = 0;
    return (i32)(n + 1);
}

u32 MEW4GAPI SetTextColor(u32 hdc, u32 color) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return 0xffffffffu; // CLR_INVALID
    u32 old = dc->text_color;
    dc->text_color = color & 0xffffff;
    return old;
}

u32 MEW4GAPI SetBkColor(u32 hdc, u32 color) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return 0xffffffffu; // CLR_INVALID
    u32 old = dc->bk_color;
    dc->bk_color = color & 0xffffff;
    return old;
}

i32 MEW4GAPI SetBkMode(u32 hdc, i32 mode) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return 0;
    i32 old = (i32)dc->bk_mode;
    dc->bk_mode = (u32)mode;
    return old;
}

u32 MEW4GAPI SetTextAlign(u32 hdc, u32 align) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return 0xffffffffu; // GDI_ERROR
    u32 old = dc->text_align;
    dc->text_align = align;
    return old;
}

u32 MEW4GAPI GetTextAlign(u32 hdc) {
    DcObj* dc = dc_from_handle(hdc);
    return dc ? dc->text_align : 0xffffffffu; // GDI_ERROR
}

i32 MEW4GAPI GetDeviceCaps(u32 hdc, i32 index) {
    (void)hdc;
    i32 w = ui_bridge_display_width();
    i32 h = ui_bridge_display_height();
    switch (index) {
    case 2:  // TECHNOLOGY: DT_RASDISPLAY
        return 1;
    case 4:  // HORZSIZE: physical width in millimetres at 96 DPI
        return w * 254 / 960;
    case 6:  // VERTSIZE
        return h * 254 / 960;
    case 8:  // HORZRES
        return w;
    case 10: // VERTRES
        return h;
    case 12: // BITSPIXEL
        return 32;
    case 14: // PLANES
        return 1;
    case 24: // NUMCOLORS
        return -1;
    case 38: // RASTERCAPS
        // RC_BITBLT | RC_DI_BITMAP | RC_STRETCHBLT | RC_STRETCHDIB
        return 0x00000001 | 0x00000080 | 0x00000800 | 0x00002000;
    case 34: // TEXTCAPS
        // TC_OP_CHARACTER | TC_CR_ANY | TC_SF_X_YINDEP | TC_VA_ABLE
        return 0x4001 | 0x10 | 0x20;
    case 36: // CLIPCAPS: rectangular clipping
        return 1;
    case 40: // ASPECTX
    case 42: // ASPECTY
        return 36;
    case 44: // ASPECTXY
        return 51;
    case 88: // LOGPIXELSX
    case 90: // LOGPIXELSY
        return 96;
    case 108: // COLORRES: bits of colour resolution per pixel
        return 32;
    case 116: // VREFRESH
        return 60;
    default:
        return 0;
    }
}

// WineD3D saves/restores the desktop gamma ramp around fullscreen mode
// changes. Windows returns the default (linear) ramp unless the app changed
// it; presenting a valid ramp keeps that path from treating the call as an
// error.
BOOL MEW4GAPI GetDeviceGammaRamp(u32 hdc, void* ramp) {
    (void)hdc;
    if (!ramp)
        return FALSE_;
    u16* values = (u16*)ramp;
    for (u32 channel = 0; channel < 3; channel++) {
        for (u32 i = 0; i < 256; i++)
            values[channel * 256 + i] = (u16)(i * 257);
    }
    return TRUE_;
}

BOOL MEW4GAPI SetDeviceGammaRamp(u32 hdc, void* ramp) {
    (void)hdc;
    (void)ramp;
    return TRUE_;
}

BOOL MEW4GAPI GetCharABCWidthsW(u32 hdc, u32 first, u32 last, ABC_* out) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->font || !dc->font->face || !out || last < first)
        return FALSE_;
    FtLock lock;
    for (u32 ch = first; ch <= last; ch++) {
        FT_UInt gi = FT_Get_Char_Index(dc->font->face, ch);
        i32 adv = 0;
        if (FT_Load_Glyph(dc->font->face, gi, FT_LOAD_DEFAULT) == 0)
            adv = (i32)(dc->font->face->glyph->advance.x >> 6);
        ABC_* a = &out[ch - first];
        a->abcA = 0;
        a->abcB = adv > 0 ? (u32)adv : 0;
        a->abcC = 0;
    }
    return TRUE_;
}

u32 MEW4GAPI GetKerningPairsW(u32 hdc, u32 count, void* pairs) {
    (void)hdc; (void)count; (void)pairs;
    return 0;
}

struct GcpResults_ {
    u32 lStructSize;
    void* lpOutString;
    u32* lpOrder;
    i32* lpDx;
    i32* lpCaretPos;
    char* lpClass;
    u16* lpGlyphs;
    u32 nGlyphs;
    i32 nMaxFit;
};

static u32 gcp_impl(u32 hdc, const char* text_a, const u16* text_w, i32 count,
                    i32 max_extent, void* results, u32 flags) {
    GcpResults_* res = (GcpResults_*)results;
    if (!res || res->lStructSize < sizeof(GcpResults_) || (!text_a && !text_w))
        return 0;
    DcObj* dc = dc_from_handle(hdc);
    FT_Face face = (dc && dc->font) ? dc->font->face : nullptr;
    if (count < 0) {
        count = 0;
        if (text_w) {
            while (text_w[count]) count++;
        } else {
            while (text_a[count]) count++;
        }
    }
    u32 limit = (u32)count;
    if (res->nGlyphs > 0 && limit > res->nGlyphs)
        limit = res->nGlyphs;
    constexpr u32 kGcpMaxExtent = 0x00100000u;
    i32 total_w = 0;
    u32 fit = 0;
    i32 line_h = 16;
    {
        FtLock lock;
        if (face && face->size) {
            i32 h = (i32)(face->size->metrics.height >> 6);
            if (h > 0) line_h = h;
        }
        for (u32 i = 0; i < limit; i++) {
            u32 ch = text_w ? (u32)text_w[i] : (u32)(u8)text_a[i];
            u32 gi = face ? (u32)FT_Get_Char_Index(face, ch) : ch;
            i32 adv = 8;
            if (face && FT_Load_Glyph(face, gi, FT_LOAD_DEFAULT) == 0)
                adv = (i32)(face->glyph->advance.x >> 6);
            if ((flags & kGcpMaxExtent) && max_extent > 0 && total_w + adv > max_extent)
                break;
            if (res->lpOutString) {
                if (text_w)
                    ((u16*)res->lpOutString)[i] = (u16)ch;
                else
                    ((char*)res->lpOutString)[i] = (char)ch;
            }
            if (res->lpOrder)
                res->lpOrder[i] = i;
            if (res->lpDx)
                res->lpDx[i] = adv;
            if (res->lpCaretPos)
                res->lpCaretPos[i] = total_w;
            if (res->lpClass)
                res->lpClass[i] = 1; // GCPCLASS_LATIN
            if (res->lpGlyphs)
                res->lpGlyphs[i] = (u16)gi;
            total_w += adv;
            fit++;
        }
    }
    res->nGlyphs = fit;
    res->nMaxFit = (i32)fit;
    u32 w16 = (u32)(total_w > 0xffff ? 0xffff : (total_w < 0 ? 0 : total_w));
    u32 h16 = (u32)(line_h > 0xffff ? 0xffff : (line_h < 0 ? 0 : line_h));
    return (h16 << 16) | w16;
}

u32 MEW4GAPI GetCharacterPlacementA(u32 hdc, const char* text, i32 count, i32 max_extent,
                                  void* results, u32 flags) {
    return gcp_impl(hdc, text, nullptr, count, max_extent, results, flags);
}

u32 MEW4GAPI GetCharacterPlacementW(u32 hdc, const u16* text, i32 count, i32 max_extent,
                                  void* results, u32 flags) {
    return gcp_impl(hdc, nullptr, text, count, max_extent, results, flags);
}

BOOL MEW4GAPI TranslateCharsetInfo(u32* src, CHARSETINFO_* dst, u32 flags) {
    if (!src || !dst)
        return FALSE_;
    memset(dst, 0, sizeof(*dst));
    u32 charset = 1; // DEFAULT_CHARSET
    if (flags == TCI_SRCCHARSET)
        charset = *src;
    else if (flags == TCI_SRCCODEPAGE) {
        if (*src == 1251) charset = 204;
        else if (*src == 1252) charset = 0;
        else if (*src == 1250) charset = 238;
        else if (*src == 1253) charset = 161;
        else if (*src == 1254) charset = 162;
        else if (*src == 1255) charset = 177;
        else if (*src == 1256) charset = 178;
        else if (*src == 1257) charset = 186;
        else if (*src == 1258) charset = 163;
        else if (*src == 932) charset = 128;
        else if (*src == 936) charset = 134;
        else if (*src == 949) charset = 129;
        else if (*src == 950) charset = 136;
        else charset = 0;
    }
    dst->ciCharset = charset;
    dst->ciACP = 1252;
    dst->fsUsb[0] = 1;
    dst->fsCsb[0] = 1;
    return TRUE_;
}

bool gdi_draw_text(u32 hdc, i32 x, i32 y, const char* text, i32 count) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->surface || !text)
        return false;
    if (count < 0)
        count = (i32)strlen(text);
    draw_text(dc, x, y, text, count, dc->has_clip ? &dc->clip : nullptr);
    return true;
}

bool gdi_text_extent(u32 hdc, const char* text, i32 count, i32* w, i32* h) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->font || !dc->font->face || !text)
        return false;
    if (count < 0)
        count = (i32)strlen(text);
    FtLock lock;
    if (w) *w = text_width_locked(dc->font, text, count);
    if (h) *h = (i32)(dc->font->face->size->metrics.height >> 6);
    return true;
}

BOOL MEW4GAPI GetTextExtentPointA(u32 hdc, const char* text, i32 count, SIZE* size) {
    return GetTextExtentPoint32A(hdc, text, count, size);
}

BOOL MEW4GAPI GetTextExtentPointW(u32 hdc, const u16* text, i32 count, SIZE* size) {
    return GetTextExtentPoint32W(hdc, text, count, size);
}

i32 MEW4GAPI GetTextFaceW(u32 hdc, i32 count, u16* name) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc || !dc->font)
        return 0;
    i32 full = utf8_to_utf16(dc->font->face_name, -1, nullptr, 0);
    if (full < 0)
        return 0;
    if (!name)
        return full + 1;
    if (count <= 0)
        return 0;
    i32 w = utf8_to_utf16(dc->font->face_name, -1, name, count);
    if (w < 0)
        return 0;
    i32 copied = w < count ? w : count - 1;
    name[copied] = 0;
    return copied + 1;
}

BOOL MEW4GAPI GetCharABCWidthsA(u32 hdc, u32 first, u32 last, ABC_* out) {
    if (!out)
        return FALSE_;
    for (u32 ch = first; ch <= last; ch++) {
        if (!GetCharABCWidthsW(hdc, ch, ch, &out[ch - first]))
            return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI GetCharABCWidthsFloatA(u32 hdc, u32 first, u32 last, ABCFLOAT_* out) {
    if (!out)
        return FALSE_;
    for (u32 ch = first; ch <= last; ch++) {
        ABC_ a = {};
        if (!GetCharABCWidthsW(hdc, ch, ch, &a))
            return FALSE_;
        out[ch - first].abcA = (float)a.abcA;
        out[ch - first].abcB = (float)a.abcB;
        out[ch - first].abcC = (float)a.abcC;
    }
    return TRUE_;
}

BOOL MEW4GAPI GetCharABCWidthsFloatW(u32 hdc, u32 first, u32 last, ABCFLOAT_* out) {
    return GetCharABCWidthsFloatA(hdc, first, last, out);
}

u32 MEW4GAPI GetKerningPairsA(u32 hdc, u32 count, void* pairs) {
    (void)hdc; (void)count; (void)pairs;
    return 0;
}

BOOL MEW4GAPI GetCharWidth32A(u32 hdc, u32 first, u32 last, i32* out) {
    if (!out)
        return FALSE_;
    for (u32 ch = first; ch <= last; ch++) {
        ABC_ a = {};
        if (!GetCharABCWidthsW(hdc, ch, ch, &a))
            return FALSE_;
        out[ch - first] = (i32)a.abcB;
    }
    return TRUE_;
}

BOOL MEW4GAPI GetCharWidth32W(u32 hdc, u32 first, u32 last, i32* out) {
    return GetCharWidth32A(hdc, first, last, out);
}

BOOL MEW4GAPI GetCharWidthA(u32 hdc, u32 first, u32 last, i32* out) {
    return GetCharWidth32A(hdc, first, last, out);
}

BOOL MEW4GAPI GetCharWidthW(u32 hdc, u32 first, u32 last, i32* out) {
    return GetCharWidth32A(hdc, first, last, out);
}

BOOL MEW4GAPI GetCharWidthI(u32 hdc, u32 first, u32 count, const u16* glyphs, i32* out) {
    if (!out)
        return FALSE_;
    for (u32 i = 0; i < count; i++)
        out[i] = 7;
    (void)hdc; (void)first; (void)glyphs;
    return TRUE_;
}

BOOL MEW4GAPI GetCharABCWidthsI(u32 hdc, u32 first, u32 count, const u16* glyphs, ABC_* out) {
    (void)hdc; (void)first; (void)glyphs;
    if (!out)
        return FALSE_;
    for (u32 i = 0; i < count; i++) {
        out[i].abcA = 0;
        out[i].abcB = 7;
        out[i].abcC = 0;
    }
    return TRUE_;
}

BOOL MEW4GAPI GetTextExtentPointI(u32 hdc, const u16* glyphs, i32 count, SIZE* size) {
    if (!size)
        return FALSE_;
    i32 w = 0, h = 0;
    if (!gdi_text_extent(hdc, "M", 1, &w, &h)) {
        w = 7;
        h = 16;
    }
    size->cx = w * (count > 0 ? count : 0);
    size->cy = h;
    (void)glyphs;
    return TRUE_;
}

BOOL MEW4GAPI GetTextExtentExPointI(u32 hdc, const u16* glyphs, i32 count, i32 max_extent,
                                    i32* fitted, i32* dxs, SIZE* size) {
    if (!size)
        return FALSE_;
    i32 char_w = 7;
    i32 total = char_w * (count > 0 ? count : 0);
    size->cx = total;
    size->cy = 16;
    if (fitted)
        *fitted = max_extent > 0 && max_extent < total ? max_extent / char_w : count;
    if (dxs)
        for (i32 i = 0; i < count; i++)
            dxs[i] = char_w * (i + 1);
    (void)hdc; (void)glyphs;
    return TRUE_;
}

i32 MEW4GAPI SetTextCharacterExtra(u32 hdc, i32 extra) {
    (void)hdc;
    (void)extra;
    return 0;
}

BOOL MEW4GAPI SetTextJustification(u32 hdc, i32 extra, i32 count) {
    (void)hdc; (void)extra; (void)count;
    return TRUE_;
}

i32 MEW4GAPI GetBkMode(u32 hdc) {
    DcObj* dc = dc_from_handle(hdc);
    return dc ? (i32)dc->bk_mode : 0;
}

i32 MEW4GAPI GetTextCharsetInfo(u32 hdc, void* signature, u32 flags) {
    (void)hdc;
    (void)flags;
    if (signature)
        memset(signature, 0, 24); // FONTSIGNATURE: fsUsb[4] + fsCsb[2]
    return 0; // ANSI_CHARSET
}
