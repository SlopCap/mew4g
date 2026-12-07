#include "win32/gdi/gdi_internal.h"

// ---------------------------------------------------------------------------
// Metafiles
// ---------------------------------------------------------------------------

struct ENHMETAHEADER_ {
    u32 iType;
    u32 nSize;
    RECT rclBounds;
    RECT rclFrame;
    u32 dSignature;
    u32 nVersion;
    u32 nBytes;
    u32 nRecords;
    u16 nHandles;
    u16 sReserved;
    u32 nDescription;
    u32 offDescription;
    u32 nPalEntries;
    SIZE szlDevice;
    SIZE szlMillimeters;
};

static u32 metafile_new(const void* data, u32 bytes, const RECT* bounds) {
    MetafileObj* mf = (MetafileObj*)calloc(1, sizeof(MetafileObj));
    if (!mf)
        return 0;
    if (bounds)
        mf->bounds = *bounds;
    if (data && bytes) {
        mf->data = (u8*)malloc(bytes);
        if (mf->data) {
            memcpy(mf->data, data, bytes);
            mf->bytes = bytes;
        }
    }
    u32 h = handle_alloc(HANDLE_METAFILE, mf);
    if (!h) {
        free(mf->data);
        free(mf);
        return 0;
    }
    return h;
}

u32 MEW4GAPI CreateEnhMetaFileW(u32 hdc, const u16* file, const RECT* bounds,
                               const u16* description) {
    (void)file; (void)description;
    DcObj* src = dc_from_handle(hdc);
    (void)src;
    DcObj* dc = (DcObj*)calloc(1, sizeof(DcObj));
    if (!dc)
        return 0;
    i32 w = bounds ? bounds->right - bounds->left : 800;
    i32 h = bounds ? bounds->bottom - bounds->top : 600;
    if (w <= 0) w = 800;
    if (h <= 0) h = 600;
    Surface* s = surface_create(w, h);
    if (!s) {
        free(dc);
        return 0;
    }
    dc->surface = s;
    dc->own_surface = s;
    dc->owns_surface = true;
    dc->text_color = 0;
    dc->bk_color = 0xffffff;
    dc->bk_mode = OPAQUE;
    dc->text_align = TA_LEFT | TA_TOP;
    dc_init_defaults(dc);
    dc->is_metafile = true;
    if (bounds)
        dc->mf_bounds = *bounds;
    u32 hh = handle_alloc(HANDLE_DC, dc);
    if (!hh) {
        dc_release_selections(dc);
        surface_destroy(s);
        free(dc);
        return 0;
    }
    return hh;
}

u32 MEW4GAPI CloseEnhMetaFile(u32 hdc) {
    DcObj* dc = dc_from_handle(hdc);
    if (!dc)
        return 0;
    RECT bounds = dc->mf_bounds;
    if (dc->surface) {
        bounds.right = bounds.left + dc->surface->width;
        bounds.bottom = bounds.top + dc->surface->height;
    }
    // The recorded content is empty; the metafile object still carries the
    // frame so callers can query and play it back without failing.
    u32 hmf = metafile_new(nullptr, 0, &bounds);
    DeleteDC(hdc);
    return hmf;
}

BOOL MEW4GAPI DeleteEnhMetaFile(u32 hmf) {
    if (!metafile_from_handle(hmf))
        return FALSE_;
    return DeleteObject(hmf);
}

u32 MEW4GAPI CopyEnhMetaFileW(u32 hmf, const u16* file) {
    (void)file;
    MetafileObj* mf = metafile_from_handle(hmf);
    if (!mf)
        return 0;
    return metafile_new(mf->data, mf->bytes, &mf->bounds);
}

u32 MEW4GAPI GetEnhMetaFileW(const u16* name) {
    char path[512];
    utf16_to_utf8(name, -1, path, sizeof(path));
    char host[1024];
    if (!vfs_resolve(path, host, sizeof(host), false))
        return 0;
    FILE* f = fopen(host, "rb");
    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > 16 * 1024 * 1024) {
        fclose(f);
        return 0;
    }
    u8* buf = (u8*)malloc((usize)n);
    if (!buf) {
        fclose(f);
        return 0;
    }
    bool ok = fread(buf, 1, (usize)n, f) == (usize)n;
    fclose(f);
    if (!ok) {
        free(buf);
        return 0;
    }
    u32 hmf = metafile_new(buf, (u32)n, nullptr);
    free(buf);
    return hmf;
}

u32 MEW4GAPI GetEnhMetaFileHeader(u32 hmf, u32 size, void* out) {
    MetafileObj* mf = metafile_from_handle(hmf);
    if (!mf)
        return 0;
    if (!out)
        return sizeof(ENHMETAHEADER_);
    if (size < sizeof(ENHMETAHEADER_))
        return 0;
    ENHMETAHEADER_* eh = (ENHMETAHEADER_*)out;
    memset(eh, 0, sizeof(*eh));
    eh->iType = 1;
    eh->nSize = sizeof(ENHMETAHEADER_);
    eh->rclBounds = mf->bounds;
    eh->rclFrame.left = mf->bounds.left * 100;
    eh->rclFrame.top = mf->bounds.top * 100;
    eh->rclFrame.right = mf->bounds.right * 100;
    eh->rclFrame.bottom = mf->bounds.bottom * 100;
    eh->dSignature = 0x464d4520u; // EMF signature " EMF"
    eh->nVersion = 0x10000;
    eh->nBytes = mf->bytes;
    eh->nHandles = 1;
    eh->szlDevice.cx = 1024;
    eh->szlDevice.cy = 768;
    eh->szlMillimeters.cx = 320;
    eh->szlMillimeters.cy = 240;
    return sizeof(ENHMETAHEADER_);
}

BOOL MEW4GAPI PlayEnhMetaFile(u32 hdc, u32 hmf, const RECT* bounds) {
    (void)hdc; (void)bounds;
    return metafile_from_handle(hmf) ? TRUE_ : FALSE_;
}

u32 MEW4GAPI SetMetaFileBitsEx(u32 size, const u8* data) {
    if (!data || !size)
        return 0;
    RECT bounds = {0, 0, 0, 0};
    return metafile_new(data, size, &bounds);
}

u32 MEW4GAPI GetMetaFileBitsEx(u32 hmf, u32 size, void* data) {
    MetafileObj* mf = metafile_from_handle(hmf);
    if (!mf)
        return 0;
    if (data && size >= mf->bytes && mf->bytes)
        memcpy(data, mf->data, mf->bytes);
    return mf->bytes;
}

u32 MEW4GAPI SetWinMetaFileBits(u32 size, const u8* data, u32 hdc,
                              const void* meta) {
    (void)hdc; (void)meta;
    if (!data || !size)
        return 0;
    RECT bounds = {0, 0, 0, 0};
    return metafile_new(data, size, &bounds);
}

u32 MEW4GAPI GetWinMetaFileBits(u32 hmf, u32 size, u8* data, i32 map_mode, u32 hdc) {
    (void)map_mode; (void)hdc;
    return GetMetaFileBitsEx(hmf, size, data);
}

u32 MEW4GAPI CopyEnhMetaFileA(u32 hmf, const char* file) {
    u16 wide[512] = {};
    if (file)
        utf8_to_utf16(file, -1, wide, ARRAY_SIZE(wide));
    return CopyEnhMetaFileW(hmf, file ? wide : nullptr);
}

u32 MEW4GAPI CreateEnhMetaFileA(u32 hdc, const char* file, const RECT* bounds,
                                const char* description) {
    u16 wide[512] = {}, desc[512] = {};
    if (file)
        utf8_to_utf16(file, -1, wide, ARRAY_SIZE(wide));
    if (description)
        utf8_to_utf16(description, -1, desc, ARRAY_SIZE(desc));
    return CreateEnhMetaFileW(hdc, file ? wide : nullptr, bounds,
                              description ? desc : nullptr);
}

u32 MEW4GAPI GetEnhMetaFileBits(u32 hmf, u32 size, u8* data) {
    return GetMetaFileBitsEx(hmf, size, data);
}

u32 MEW4GAPI SetEnhMetaFileBits(u32 size, const u8* data) {
    return SetMetaFileBitsEx(size, data);
}

u32 MEW4GAPI GetEnhMetaFilePaletteEntries(u32 hmf, u32 count, void* out) {
    (void)hmf; (void)count; (void)out;
    return 0;
}

u32 MEW4GAPI GetEnhMetaFileDescriptionA(u32 hmf, u32 count, char* out) {
    (void)hmf;
    if (out && count)
        out[0] = 0;
    return 0;
}

u32 MEW4GAPI GetEnhMetaFileDescriptionW(u32 hmf, u32 count, u16* out) {
    (void)hmf;
    if (out && count)
        out[0] = 0;
    return 0;
}

u32 MEW4GAPI CreateMetaFileA(const char* file) {
    (void)file;
    return 0;
}

u32 MEW4GAPI CreateMetaFileW(const u16* file) {
    (void)file;
    return 0;
}

u32 MEW4GAPI CopyMetaFileA(u32 hmf, const char* file) {
    (void)hmf; (void)file;
    return 0;
}

u32 MEW4GAPI CopyMetaFileW(u32 hmf, const u16* file) {
    (void)hmf; (void)file;
    return 0;
}

BOOL MEW4GAPI PlayMetaFile(u32 hdc, u32 hmf) {
    (void)hdc;
    return metafile_from_handle(hmf) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI EnumMetaFile(u32 hdc, u32 hmf, u32 callback, i32 lparam) {
    (void)hdc; (void)callback; (void)lparam;
    return metafile_from_handle(hmf) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI PlayMetaFileRecord(u32 hdc, u32 handle_table, const void* record, u32 count) {
    (void)hdc; (void)handle_table; (void)record; (void)count;
    return TRUE_;
}

u32 MEW4GAPI CloseMetaFile(u32 hdc) {
    (void)hdc;
    return 0;
}

BOOL MEW4GAPI DeleteMetaFile(u32 hmf) {
    return DeleteEnhMetaFile(hmf);
}
