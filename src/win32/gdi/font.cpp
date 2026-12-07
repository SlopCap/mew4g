#include "win32/gdi/gdi_internal.h"
#ifdef MEW4G_HAS_EMBEDDED_FONT
#include "embedded_font.h"
#endif

FT_Library g_ft = nullptr;
FontFile g_fonts[512];
u32 g_font_count = 0;
bool g_fontdb_ready = false;
mew4g_mutex_t g_gdi_ft_lock = MEW4G_MUTEX_INITIALIZER;

static bool has_font_ext(const char* name) {
    const char* ext = strrchr(name, '.');
    if (!ext)
        return false;
    return !strcasecmp(ext, ".ttf") || !strcasecmp(ext, ".otf") ||
           !strcasecmp(ext, ".ttc");
}

static void register_font(const char* path) {
    if (g_font_count >= ARRAY_SIZE(g_fonts) || !g_ft)
        return;
    FT_Face face;
    if (FT_New_Face(g_ft, path, 0, &face) != 0)
        return;
    FontFile* f = &g_fonts[g_font_count];
    f->mem = nullptr;
    f->mem_size = 0;
    usize n = strlen(path);
    if (n >= sizeof(f->path))
        n = sizeof(f->path) - 1;
    memcpy(f->path, path, n + 1);
    const char* fam = face->family_name ? face->family_name : "";
    const char* sty = face->style_name ? face->style_name : "";
    n = strlen(fam);
    if (n >= sizeof(f->family))
        n = sizeof(f->family) - 1;
    memcpy(f->family, fam, n + 1);
    n = strlen(sty);
    if (n >= sizeof(f->style))
        n = sizeof(f->style) - 1;
    memcpy(f->style, sty, n + 1);
    g_font_count++;
    FT_Done_Face(face);
}

#ifdef MEW4G_HAS_EMBEDDED_FONT
static void register_memory_font(const u8* data, u32 size, const char* label) {
    if (!data || !size || g_font_count >= ARRAY_SIZE(g_fonts) || !g_ft)
        return;
    FT_Face face;
    if (FT_New_Memory_Face(g_ft, data, (FT_Long)size, 0, &face) != 0)
        return;
    FontFile* f = &g_fonts[g_font_count];
    f->mem = data;
    f->mem_size = size;
    usize n = strlen(label);
    if (n >= sizeof(f->path))
        n = sizeof(f->path) - 1;
    memcpy(f->path, label, n + 1);
    const char* fam = face->family_name ? face->family_name : "";
    const char* sty = face->style_name ? face->style_name : "";
    n = strlen(fam);
    if (n >= sizeof(f->family))
        n = sizeof(f->family) - 1;
    memcpy(f->family, fam, n + 1);
    n = strlen(sty);
    if (n >= sizeof(f->style))
        n = sizeof(f->style) - 1;
    memcpy(f->style, sty, n + 1);
    g_font_count++;
    FT_Done_Face(face);
}
#endif

static void scan_font_dir(const char* dir, int depth) {
    if (!dir || depth < 0 || g_font_count >= ARRAY_SIZE(g_fonts))
        return;
    DIR* d = opendir(dir);
    if (!d)
        return;
    struct dirent* de;
    while ((de = readdir(d)) != nullptr) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        char path[512];
        int n = snprintf(path, sizeof(path), "%s/%s", dir, de->d_name);
        if (n <= 0 || (usize)n >= sizeof(path))
            continue;
        struct stat st;
        if (stat(path, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth > 0)
                scan_font_dir(path, depth - 1);
        } else if (S_ISREG(st.st_mode) && has_font_ext(de->d_name)) {
            register_font(path);
        }
    }
    closedir(d);
}

static void fontdb_init_locked(void) {
    if (g_fontdb_ready)
        return;
    g_fontdb_ready = true;
    if (FT_Init_FreeType(&g_ft) != 0) {
        LOG_ERROR("gdi: FT_Init_FreeType failed");
        g_ft = nullptr;
        return;
    }
    // Prefix fonts first, then the embedded fallback font.
    scan_font_dir("mew4g_fonts", 1);
#ifdef MEW4G_HAS_EMBEDDED_FONT
    register_memory_font(mew4g_fallback_font_ttf, mew4g_fallback_font_ttf_len,
                         "<embedded:DejaVuSans.ttf>");
#endif
    /*if (g_font_count == 0) {
        const char* dirs[] = {
            "/usr/share/fonts/truetype",
            "/usr/share/fonts/opentype",
            "/usr/share/fonts/TTF",
            "/usr/local/share/fonts",
        };
        for (u32 i = 0; i < ARRAY_SIZE(dirs); i++)
            scan_font_dir(dirs[i], 2);
    } AGENTS PLEASE DON'T FUCKING ENABLE THIS AGAIN*/
    LOG_DEBUG("gdi: font database loaded %u faces", g_font_count);
    if (g_font_count) {
        // Prefer a sane fallback if DejaVu is present.
        for (u32 i = 0; i < g_font_count; i++) {
            if (strcasestr(g_fonts[i].family, "DejaVu Sans")) {
                FontFile tmp = g_fonts[0];
                g_fonts[0] = g_fonts[i];
                g_fonts[i] = tmp;
                break;
            }
        }
    }
}

FontFile* fontdb_find_locked(const char* family) {
    fontdb_init_locked();
    if (!g_font_count)
        return nullptr;
    if (!family || !*family || !strcasecmp(family, "system") ||
        !strcasecmp(family, "default"))
        return &g_fonts[0];
    for (u32 i = 0; i < g_font_count; i++) {
        if (!strcasecmp(g_fonts[i].family, family))
            return &g_fonts[i];
    }
    // Substring match, then generic fallbacks.
    for (u32 i = 0; i < g_font_count; i++) {
        if (strcasestr(g_fonts[i].family, family))
            return &g_fonts[i];
    }
    if (strcasestr(family, "sans"))
        return &g_fonts[0];
    return &g_fonts[0];
}

u32 MEW4GAPI CreateFontIndirectA(const LOGFONTA* lf) {
    if (!lf)
        return 0;
    return create_font_handle(lf->lfHeight, lf->lfWeight, lf->lfItalic != 0,
                              lf->lfFaceName);
}

u32 MEW4GAPI CreateFontIndirectW(const LOGFONTW* lf) {
    if (!lf)
        return 0;
    char name[64];
    utf16_to_utf8(lf->lfFaceName, -1, name, sizeof(name));
    return create_font_handle(lf->lfHeight, lf->lfWeight, lf->lfItalic != 0, name);
}

u32 MEW4GAPI GetOutlineTextMetricsA(u32 hdc, u32 size, void* out) {
    (void)hdc; (void)size; (void)out;
    return 0;
}

u32 MEW4GAPI GetFontLanguageInfo(u32 hdc) {
    (void)hdc;
    return 0;
}

u32 MEW4GAPI EnumFontFamiliesExW(u32 hdc, const LOGFONTW* lf, u32 callback,
                              i32 lparam, u32 flags) {
    (void)hdc; (void)lf; (void)flags;
    if (!callback)
        return 1;
    char fam[128] = {};
    {
        FtLock lock;
        fontdb_init_locked();
        if (!g_font_count)
            return 1;
        memcpy(fam, g_fonts[0].family, sizeof(fam));
    }
    // Zero-padded buffers large enough for ENUMLOGFONTEXW (348B) and NEWTEXTMETRICEXW (104B).
    u8 lf_buf[512] = {};
    LOGFONTW* out = (LOGFONTW*)lf_buf;
    out->lfHeight = -12;
    out->lfWeight = FW_NORMAL;
    out->lfCharSet = DEFAULT_CHARSET;
    utf8_to_utf16(fam, -1, out->lfFaceName, 32);
    u8 tm_buf[256] = {};
    TEXTMETRICW_* tm = (TEXTMETRICW_*)tm_buf;
    tm->tmHeight = 16;
    tm->tmAscent = 12;
    tm->tmDescent = 4;
    tm->tmAveCharWidth = 7;
    tm->tmMaxCharWidth = 14;
    typedef i32(MEW4GAPI* EnumProc)(const void*, const void*, u32, i32);
    GuestCallFp fp;
    return (u32)((EnumProc)(uptr)callback)(lf_buf, tm_buf, 4 /* TRUETYPE_FONTTYPE */, lparam);
}

u32 MEW4GAPI GetOutlineTextMetricsW(u32 hdc, u32 size, void* out) {
    (void)hdc; (void)size; (void)out;
    return 0;
}

u32 MEW4GAPI GetFontUnicodeRanges(u32 hdc, GLYPHSET_* out) {
    (void)hdc;
    u32 bytes = 16;
    if (!out)
        return bytes;
    memset(out, 0, bytes);
    out->cbThis = bytes;
    out->cGlyphsSupported = 0xffff;
    out->cRanges = 0;
    return bytes;
}

u32 MEW4GAPI AddFontMemResourceEx(void* data, u32 size, void* reserved, u32* count) {
    (void)data; (void)size; (void)reserved;
    if (count)
        *count = 0;
    void* resource = calloc(1, 1);
    if (!resource)
        return 0;
    u32 handle = handle_alloc(HANDLE_FONT_RESOURCE, resource);
    if (!handle) {
        free(resource);
        return 0;
    }
    if (count)
        *count = 1;
    return handle;
}

BOOL MEW4GAPI RemoveFontMemResourceEx(u32 handle) {
    void* resource = nullptr;
    if (!handle_close(handle, &resource, nullptr, HANDLE_NONE, false, HANDLE_FONT_RESOURCE))
        return FALSE_;
    free(resource);
    return TRUE_;
}

u32 MEW4GAPI EnumFontFamiliesExA(u32 hdc, const void* lf, u32 callback, i32 lparam,
                                 u32 flags) {
    (void)hdc; (void)lf; (void)flags;
    if (!callback)
        return 1;
    char fam[128] = {};
    {
        FtLock lock;
        fontdb_init_locked();
        if (!g_font_count)
            return 1;
        memcpy(fam, g_fonts[0].family, sizeof(fam));
    }
    // Zero-padded buffers large enough for ENUMLOGFONTEXA (188B) and NEWTEXTMETRICEXA (100B).
    u8 lf_buf[512] = {};
    LOGFONTA* out = (LOGFONTA*)lf_buf;
    out->lfHeight = -12;
    out->lfWeight = FW_NORMAL;
    out->lfCharSet = DEFAULT_CHARSET;
    strncpy(out->lfFaceName, fam, sizeof(out->lfFaceName) - 1);
    u8 tm_buf[256] = {};
    TEXTMETRICA* tm = (TEXTMETRICA*)tm_buf;
    tm->tmHeight = 16;
    tm->tmAscent = 12;
    tm->tmDescent = 4;
    tm->tmAveCharWidth = 7;
    tm->tmMaxCharWidth = 14;
    typedef i32(MEW4GAPI* EnumProc)(const void*, const void*, u32, i32);
    GuestCallFp fp;
    return (u32)((EnumProc)(uptr)callback)(lf_buf, tm_buf, 4 /* TRUETYPE_FONTTYPE */, lparam);
}

u32 MEW4GAPI AddFontResourceA(const char* path) {
    (void)path;
    return 1;
}

u32 MEW4GAPI AddFontResourceW(const u16* path) {
    (void)path;
    return 1;
}

u32 MEW4GAPI AddFontResourceExA(const char* path, u32 flags, void* reserved) {
    (void)path; (void)flags; (void)reserved;
    return 1;
}

u32 MEW4GAPI AddFontResourceExW(const u16* path, u32 flags, void* reserved) {
    (void)path; (void)flags; (void)reserved;
    return 1;
}

BOOL MEW4GAPI RemoveFontResourceA(const char* path) {
    (void)path;
    return TRUE_;
}

BOOL MEW4GAPI RemoveFontResourceW(const u16* path) {
    (void)path;
    return TRUE_;
}

BOOL MEW4GAPI RemoveFontResourceExA(const char* path, u32 flags, void* reserved) {
    (void)path; (void)flags; (void)reserved;
    return TRUE_;
}

BOOL MEW4GAPI RemoveFontResourceExW(const u16* path, u32 flags, void* reserved) {
    (void)path; (void)flags; (void)reserved;
    return TRUE_;
}

u32 MEW4GAPI EnumFontsA(u32 hdc, const char* face, u32 callback, i32 lparam) {
    return EnumFontFamiliesExA(hdc, nullptr, callback, lparam, 0);
}

u32 MEW4GAPI EnumFontFamiliesA(u32 hdc, const char* face, u32 callback, i32 lparam) {
    return EnumFontFamiliesExA(hdc, nullptr, callback, lparam, 0);
}

u32 MEW4GAPI EnumFontFamiliesW(u32 hdc, const u16* face, u32 callback, i32 lparam) {
    (void)face;
    return EnumFontFamiliesExW(hdc, nullptr, callback, lparam, 0);
}
