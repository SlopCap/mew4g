// Native DirectDraw 7 core.
//
// DXVK-Sarek's DDRAW layer (D7VK) does not implement DirectDraw itself: it
// forwards surface and GDI work to a "proxied" ddraw.dll and reimplements
// Direct3D 3/5/6/7 on top of DXVK's D3D9 backend. On Windows and in Wine that
// proxied DLL is the system DirectDraw. mew4g has none, so the D7VK layer can
// only return DDERR_GENERIC.
//
// This file provides that missing DirectDraw. It keeps surfaces in host memory,
// implements the DirectDraw 1/2/4/7 and surface 1/2/3/4/7 interfaces, and
// presents the primary surface through user32's software window back buffer.
// D7VK uses the same objects for its render targets, textures, locks and
// blits, so this also enables Direct3D 3/5/6/7.
//
// The file deliberately compiles against DXVK's native DirectX headers: they
// define the exact COM vtables D7VK calls through, while the rest of the
// runtime uses its own Win32 headers.

#include "config.h"
#include "core/common.h"
#include "core/log.h"
#include "module/module.h"

#include <windows.h>
#include <ddraw.h>
#include <d3d.h>

// Presentation lives in user32.cpp (software window back buffer).
bool user32_get_backbuffer(u32 hwnd, void** pixels, i32* w, i32* h);
void user32_present_gdi_window(u32 hwnd);

// The GDI declarations live in src/win32/win32.h, whose Win32 types conflict
// with DXVK's native windows.h. Declare only the handful used by the DIB
// round-trip, with the same layouts and linkage as the runtime definitions.
struct BITMAPINFOHEADER {
    u32 biSize;
    i32 biWidth;
    i32 biHeight;
    u16 biPlanes;
    u16 biBitCount;
    u32 biCompression;
    u32 biSizeImage;
    i32 biXPelsPerMeter;
    i32 biYPelsPerMeter;
    u32 biClrUsed;
    u32 biClrImportant;
};

struct BITMAPINFO {
    BITMAPINFOHEADER bmiHeader;
    u32 bmiColors[1];
};

constexpr u32 DdBI_RGB = 0;
constexpr u32 DdBI_BITFIELDS = 3;
constexpr u32 DdDIB_RGB_COLORS = 0;

extern "C" {
u32 MEW4GAPI CreateCompatibleDC(u32 hdc);
u32 MEW4GAPI SelectObject(u32 hdc, u32 obj);
i32 MEW4GAPI DeleteObject(u32 obj);
i32 MEW4GAPI DeleteDC(u32 hdc);
}
u32 MEW4GAPI CreateDIBSection(u32 hdc, const BITMAPINFO* bmi, u32 usage,
                              void** bits, u32 section, u32 offset);
u32 MEW4GAPI SetDIBColorTable(u32 hdc, u32 start, u32 count, const u32* in);

namespace {

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

bool same_iid(REFIID a, const IID& b) {
    return memcmp(&a, &b, sizeof(IID)) == 0;
}

u32 bytes_per_pixel(const DDPIXELFORMAT& pf) {
    if (pf.dwFlags & DDPF_FOURCC)
        return 0;
    return pf.dwRGBBitCount / 8;
}

u32 fmt_mask_shift(u32 mask) {
    u32 shift = 0;
    while (shift < 32 && !(mask & (1u << shift)))
        shift++;
    return shift;
}

u32 expand_mask(u32 v, u32 mask) {
    if (!mask)
        return 0;
    const u32 shift = fmt_mask_shift(mask);
    const u32 max = mask >> shift;
    const u32 c = (v & mask) >> shift;
    return max == 255 ? c : (c * 255 + max / 2) / max;
}

u32 pack_mask(u32 c, u32 mask) {
    if (!mask)
        return 0;
    const u32 shift = fmt_mask_shift(mask);
    const u32 max = mask >> shift;
    return ((c * max + 127) / 255) << shift;
}

u32 fourcc_block_size(u32 fourcc) {
    switch (fourcc) {
    case MAKEFOURCC('D', 'X', 'T', '1'):
    case MAKEFOURCC('D', 'X', 'T', '2'):
    case MAKEFOURCC('D', 'X', 'T', '3'):
    case MAKEFOURCC('D', 'X', 'T', '4'):
    case MAKEFOURCC('D', 'X', 'T', '5'):
        return (fourcc == MAKEFOURCC('D', 'X', 'T', '1')) ? 8 : 16;
    default:
        return 0;
    }
}

bool bpp_valid(u32 bpp) {
    return bpp == 1 || bpp == 4 || bpp == 8 || bpp == 16 || bpp == 24 || bpp == 32;
}

u32 surface_pitch(i32 width, const DDPIXELFORMAT& pf) {
    if (width <= 0 || (pf.dwFlags & DDPF_FOURCC) || !bpp_valid(pf.dwRGBBitCount))
        return 0;
    u64 pitch = ((((u64)(u32)width * (u64)pf.dwRGBBitCount) + 31ull) / 32ull) * 4ull;
    if (pitch > 0x7fffffffu)
        return 0;
    return (u32)pitch;
}

u32 raw_surface_size(i32 width, i32 height, const DDPIXELFORMAT& pf) {
    if (width <= 0 || height <= 0)
        return 0;
    const u32 block = fourcc_block_size(pf.dwFourCC);
    if (pf.dwFlags & DDPF_FOURCC) {
        if (!block)
            return 0;
        const u64 blocks_w = ((u64)(u32)width + 3ull) / 4ull;
        const u64 blocks_h = ((u64)(u32)height + 3ull) / 4ull;
        const u64 sz = blocks_w * blocks_h * (u64)block;
        if (sz == 0 || sz > 0x7fffffffu)
            return 0;
        return (u32)sz;
    }
    const u32 p = surface_pitch(width, pf);
    if (!p)
        return 0;
    const u64 sz = (u64)p * (u64)(u32)height;
    if (sz == 0 || sz > 0x7fffffffu)
        return 0;
    return (u32)sz;
}

DDPIXELFORMAT make_rgb_format(u32 bpp, u32 fourcc = 0) {
    DDPIXELFORMAT pf = {};
    pf.dwSize = sizeof(pf);
    if (fourcc) {
        pf.dwFlags = DDPF_FOURCC;
        pf.dwFourCC = fourcc;
        return pf;
    }
    pf.dwFlags = DDPF_RGB;
    pf.dwRGBBitCount = bpp;
    switch (bpp) {
    case 8:
        pf.dwFlags |= DDPF_PALETTEINDEXED8;
        break;
    case 16:
        pf.dwRBitMask = 0xf800;
        pf.dwGBitMask = 0x07e0;
        pf.dwBBitMask = 0x001f;
        break;
    case 24:
        pf.dwRBitMask = 0xff0000;
        pf.dwGBitMask = 0x00ff00;
        pf.dwBBitMask = 0x0000ff;
        break;
    case 32:
    default:
        pf.dwRGBBitCount = 32;
        pf.dwRBitMask = 0x00ff0000;
        pf.dwGBitMask = 0x0000ff00;
        pf.dwBBitMask = 0x000000ff;
        pf.dwRGBAlphaBitMask = 0xff000000;
        break;
    }
    return pf;
}

u32 ref_inc(u32* r) {
    return __atomic_add_fetch(r, 1, __ATOMIC_ACQ_REL);
}

u32 ref_dec(u32* r) {
    return __atomic_sub_fetch(r, 1, __ATOMIC_ACQ_REL);
}

struct DdDrawState;
class DdSurface;
class DdTexture;
void state_addref(DdDrawState* st);
void state_release(DdDrawState* st);
void state_untrack(DdDrawState* st, DdSurface* s);
void destroy_surface_dc(DdSurface* s);
class DdPalette;
class DdClipper;

struct DdFmt {
    u32 bpp;
    bool fourcc;
    u32 fourcc_value;
    u32 rmask;
    u32 gmask;
    u32 bmask;
    u32 amask;
    const u32* palette;
    u32 palette_count;
};

DdFmt fmt_of(const DDPIXELFORMAT& pf, const DdPalette* palette);

u32 pixel_read(const DdSurface& s, const u8* row, i32 x);
void pixel_write(const DdSurface& s, u8* row, i32 x, u32 argb);
u32 palette_entry(const DdPalette* p, u32 i);

// ---------------------------------------------------------------------------
// Palette and clipper objects
// ---------------------------------------------------------------------------

class DdPalette final : public IDirectDrawPalette {
public:
    PALETTEENTRY entries[256];
    DWORD flags = 0;
    u32 refs = 1;
    u32 count = 0;
    DdDrawState* state = nullptr;

    DdPalette(DdDrawState* st, DWORD flags_, const PALETTEENTRY* table)
        : flags(flags_), state(st) {
        state_addref(state);
        memset(entries, 0, sizeof(entries));
        const u32 entries_count = (flags_ & DDPCAPS_4BIT) ? 16 : 256;
        if (table) {
            for (u32 i = 0; i < entries_count; i++)
                entries[i] = table[i];
            count = entries_count;
        }
    }

    ~DdPalette() {
        state_release(state);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (same_iid(riid, IID_IUnknown) || same_iid(riid, IID_IDirectDrawPalette)) {
            AddRef();
            *out = this;
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ref_inc(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        u32 r = ref_dec(&refs);
        if (r == 0)
            delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE GetCaps(LPDWORD out) override {
        if (!out)
            return DDERR_INVALIDPARAMS;
        *out = (flags & (DDPCAPS_4BIT | DDPCAPS_8BIT | DDPCAPS_ALLOW256 |
                         DDPCAPS_PRIMARYSURFACE));
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetEntries(DWORD flags_, DWORD start, DWORD count_, LPPALETTEENTRY out) override {
        (void)flags_;
        if (!out)
            return DDERR_INVALIDPARAMS;
        if (start >= 256)
            return DDERR_INVALIDPARAMS;
        if (count_ == 0 || count_ > 256 - start)
            count_ = 256 - start;
        for (DWORD i = 0; i < count_; i++)
            out[i] = entries[start + i];
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE Initialize(LPDIRECTDRAW, DWORD flags_, LPPALETTEENTRY table) override {
        (void)flags_;
        if (table) {
            for (u32 i = 0; i < 256; i++)
                entries[i] = table[i];
            count = 256;
        }
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE SetEntries(DWORD flags_, DWORD start, DWORD count_,
                                          LPPALETTEENTRY table) override;
};

class DdClipper final : public IDirectDrawClipper {
public:
    u32 hwnd = 0;
    DWORD flags = 0;
    u32 refs = 1;
    bool has_rect = false;
    RECT rect = {};
    // A clip list is kept as a list of rectangles. The vast majority of games
    // only set a single window rect.
    u32 list_count = 0;
    RGNDATA* list = nullptr;

    DdClipper(DWORD flags_, u32 hwnd_) : hwnd(hwnd_), flags(flags_) {}
    ~DdClipper() { free(list); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (same_iid(riid, IID_IUnknown) || same_iid(riid, IID_IDirectDrawClipper)) {
            AddRef();
            *out = this;
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ref_inc(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        u32 r = ref_dec(&refs);
        if (r == 0)
            delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE GetClipList(LPRECT out_rect, LPRGNDATA data, LPDWORD size) override {
        if (!size)
            return DDERR_INVALIDPARAMS;
        const u32 bytes = has_rect ? (u32)(sizeof(RGNDATAHEADER) + sizeof(RECT)) : 0;
        if (!data || *size < bytes) {
            *size = bytes;
            return data ? DDERR_REGIONTOOSMALL : DDERR_NOCLIPLIST;
        }
        if (!has_rect)
            return DDERR_NOCLIPLIST;
        data->rdh.dwSize = sizeof(RGNDATAHEADER);
        data->rdh.iType = 1; // RDH_RECTANGLES
        data->rdh.nCount = 1;
        data->rdh.nRgnSize = sizeof(RECT);
        data->rdh.rcBound = rect;
        memcpy(data->Buffer, &rect, sizeof(RECT));
        *size = bytes;
        if (out_rect)
            *out_rect = rect;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetHWnd(HWND* out) override {
        if (!out)
            return DDERR_INVALIDPARAMS;
        *out = (HWND)(uptr)hwnd;
        return hwnd ? DD_OK : DDERR_NOHWND;
    }

    HRESULT STDMETHODCALLTYPE Initialize(LPDIRECTDRAW, DWORD) override {
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE IsClipListChanged(BOOL* changed) override {
        if (!changed)
            return DDERR_INVALIDPARAMS;
        *changed = FALSE;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE SetClipList(LPRGNDATA data, DWORD flags_) override {
        (void)flags_;
        has_rect = false;
        if (!data)
            return DD_OK;
        if (data->rdh.nCount && data->rdh.nRgnSize >= sizeof(RECT)) {
            memcpy(&rect, data->Buffer, sizeof(RECT));
            has_rect = true;
        }
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE SetHWnd(DWORD flags_, HWND hwnd_) override {
        (void)flags_;
        hwnd = (u32)(uptr)hwnd_;
        return DD_OK;
    }

    void set_rect(const RECT& r) {
        rect = r;
        has_rect = true;
    }
    bool clip_rect(RECT& r) const {
        if (!has_rect)
            return true;
        if (r.left < rect.left) r.left = rect.left;
        if (r.top < rect.top) r.top = rect.top;
        if (r.right > rect.right) r.right = rect.right;
        if (r.bottom > rect.bottom) r.bottom = rect.bottom;
        return r.left < r.right && r.top < r.bottom;
    }
};

u32 palette_entry(const DdPalette* p, u32 i) {
    if (!p || i >= p->count)
        return 0;
    const PALETTEENTRY& e = p->entries[i & 0xff];
    return ((u32)e.peRed << 16) | ((u32)e.peGreen << 8) | (u32)e.peBlue;
}

// ---------------------------------------------------------------------------
// Surface
// ---------------------------------------------------------------------------

class DdSurface final : public IDirectDrawSurface7 {
public:
    DdDrawState* state = nullptr;
    DDPIXELFORMAT pf = {};
    u32 flags = 0;
    u32 caps = 0;
    u32 caps2 = 0;
    i32 width = 0;
    i32 height = 0;
    u32 pitch = 0;
    u32 linear_size = 0;
    u8* bits = nullptr;
    u32 refs = 1;
    bool lost = false;
    bool is_primary = false;
    bool is_legacy_caps = false;

    DdSurface* primary = nullptr;
    DdSurface* owner = nullptr;
    DdSurface* attached[8] = {};
    u32 attached_count = 0;
    u32 back_index = 0;

    DdPalette* palette = nullptr;
    DdClipper* clipper = nullptr;

    DDCOLORKEY src_ckey = {};
    DDCOLORKEY dst_ckey = {};
    u32 ckey_flags = 0;

    // GetDC()/ReleaseDC() keep a GDI DIB round-trip buffer.
    u32 dc = 0;
    u32 dc_bitmap = 0;
    u32 dc_old_bitmap = 0;
    u8* dc_bits = nullptr;
    u32 dc_pitch = 0;

    DdSurface() = default;
    ~DdSurface() {
        destroy_surface_dc(this);
        for (u32 i = 0; i < attached_count; i++) {
            if (attached[i]) {
                attached[i]->owner = nullptr;
                attached[i]->primary = nullptr;
                attached[i]->Release();
            }
        }
        attached_count = 0;
        if (palette)
            palette->Release();
        if (clipper)
            clipper->Release();
        state_untrack(state, this);
        free(bits);
        state_release(state);
    }

    // ---- IUnknown -------------------------------------------------------
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override;

    ULONG STDMETHODCALLTYPE AddRef() override { return ref_inc(&refs); }
    ULONG STDMETHODCALLTYPE Release() override;

    // ---- Attached surfaces ---------------------------------------------
    HRESULT STDMETHODCALLTYPE AddAttachedSurface(LPDIRECTDRAWSURFACE7 s) override {
        if (!s)
            return DDERR_INVALIDPARAMS;
        DdSurface* other = reinterpret_cast<DdSurface*>(s);
        if (other == this)
            return DDERR_INVALIDPARAMS;
        for (u32 i = 0; i < attached_count; i++) {
            if (attached[i] == other)
                return DDERR_SURFACEALREADYATTACHED;
        }
        if (attached_count >= ARRAY_SIZE(attached))
            return DDERR_OUTOFMEMORY;
        other->AddRef();
        other->owner = this;
        if (caps & DDSCAPS_PRIMARYSURFACE) {
            other->primary = this;
            other->caps |= DDSCAPS_BACKBUFFER;
            if (!(other->caps & DDSCAPS_FLIP))
                other->caps |= DDSCAPS_FLIP;
        }
        attached[attached_count++] = other;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE DeleteAttachedSurface(DWORD flags, LPDIRECTDRAWSURFACE7 s) override {
        (void)flags;
        if (!s)
            return DDERR_INVALIDPARAMS;
        DdSurface* other = reinterpret_cast<DdSurface*>(s);
        for (u32 i = 0; i < attached_count; i++) {
            if (attached[i] == other) {
                for (u32 j = i + 1; j < attached_count; j++)
                    attached[j - 1] = attached[j];
                attached_count--;
                other->primary = nullptr;
                other->owner = nullptr;
                other->Release();
                return DD_OK;
            }
        }
        return DDERR_NOTFOUND;
    }

    template <typename CB>
    HRESULT enum_attached(CB cb, void* ctx) const {
        for (u32 i = 0; i < attached_count; i++) {
            if (cb(attached[i], ctx) != DD_OK)
                return DD_OK;
        }
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE EnumAttachedSurfaces(LPVOID ctx, LPDDENUMSURFACESCALLBACK7 cb) override {
        if (!cb)
            return DDERR_INVALIDPARAMS;
        for (u32 i = 0; i < attached_count; i++) {
            DDSURFACEDESC2 desc = {};
            desc.dwSize = sizeof(desc);
            attached[i]->describe(desc);
            attached[i]->AddRef();
            if (cb(attached[i], &desc, ctx) != DDENUMRET_OK)
                break;
        }
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetAttachedSurface(LPDDSCAPS2 caps_in, LPDIRECTDRAWSURFACE7* out) override {
        if (!out)
            return DDERR_INVALIDPARAMS;
        *out = nullptr;
        if (!caps_in)
            return DDERR_INVALIDPARAMS;
        for (u32 i = 0; i < attached_count; i++) {
            if ((attached[i]->caps & caps_in->dwCaps) == caps_in->dwCaps) {
                attached[i]->AddRef();
                *out = attached[i];
                return DD_OK;
            }
        }
        return DDERR_NOTFOUND;
    }

    // ---- Surface properties --------------------------------------------
    void fill_pixel_format(DDPIXELFORMAT& out) const {
        out = pf;
    }

    void describe(DDSURFACEDESC2& desc) const {
        const bool is_desc2 = (desc.dwSize >= sizeof(DDSURFACEDESC2));
        if (is_desc2)
            desc.dwSize = sizeof(DDSURFACEDESC2);
        desc.dwFlags = DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PIXELFORMAT |
                       DDSD_PITCH;
        if (pf.dwFlags & DDPF_FOURCC)
            desc.dwFlags |= DDSD_LINEARSIZE;
        desc.dwHeight = (DWORD)height;
        desc.dwWidth = (DWORD)width;
        if (pf.dwFlags & DDPF_FOURCC) {
            desc.dwLinearSize = linear_size;
        } else {
            desc.lPitch = (LONG)pitch;
        }
        desc.lpSurface = bits;
        desc.ddpfPixelFormat = pf;
        desc.ddsCaps.dwCaps = caps;
        if (is_desc2) {
            desc.ddsCaps.dwCaps2 = caps2;
            desc.dwTextureStage = 0;
        }
        desc.ddckCKSrcBlt = src_ckey;
        desc.ddckCKDestBlt = dst_ckey;
        if (ckey_flags & DDCKEY_SRCBLT)
            desc.dwFlags |= DDSD_CKSRCBLT;
        if (ckey_flags & DDCKEY_DESTBLT)
            desc.dwFlags |= DDSD_CKDESTBLT;
        desc.dwBackBufferCount = attached_count;
        if (caps & (DDSCAPS_MIPMAP | DDSCAPS_TEXTURE))
            desc.dwMipMapCount = attached_count ? attached_count + 1 : 1;
    }

    HRESULT STDMETHODCALLTYPE GetSurfaceDesc(LPDDSURFACEDESC2 desc) override {
        if (!desc || desc->dwSize < sizeof(DDSURFACEDESC))
            return DDERR_INVALIDPARAMS;
        DWORD size = desc->dwSize;
        describe(*desc);
        desc->dwSize = size;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPixelFormat(LPDDPIXELFORMAT out) override {
        if (!out)
            return DDERR_INVALIDPARAMS;
        *out = pf;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetCaps(LPDDSCAPS2 out) override {
        if (!out)
            return DDERR_INVALIDPARAMS;
        out->dwCaps = caps;
        if (!is_legacy_caps) {
            out->dwCaps2 = caps2;
            out->dwCaps3 = 0;
            out->dwCaps4 = 0;
        }
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE IsLost() override {
        return lost ? DDERR_SURFACELOST : DD_OK;
    }

    HRESULT STDMETHODCALLTYPE Restore() override {
        lost = false;
        return DD_OK;
    }

    // ---- Color keys ----------------------------------------------------
    HRESULT STDMETHODCALLTYPE SetColorKey(DWORD flags, LPDDCOLORKEY key) override {
        if (flags & DDCKEY_SRCBLT) {
            if (key) src_ckey = *key;
            ckey_flags |= DDCKEY_SRCBLT;
        }
        if (flags & DDCKEY_DESTBLT) {
            if (key) dst_ckey = *key;
            ckey_flags |= DDCKEY_DESTBLT;
        }
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetColorKey(DWORD flags, LPDDCOLORKEY key) override {
        if (!key)
            return DDERR_INVALIDPARAMS;
        if ((flags & DDCKEY_SRCBLT) && (ckey_flags & DDCKEY_SRCBLT)) {
            *key = src_ckey;
            return DD_OK;
        }
        if ((flags & DDCKEY_DESTBLT) && (ckey_flags & DDCKEY_DESTBLT)) {
            *key = dst_ckey;
            return DD_OK;
        }
        return DDERR_NOCOLORKEY;
    }

    // ---- Palette and clipper -------------------------------------------
    HRESULT STDMETHODCALLTYPE SetPalette(LPDIRECTDRAWPALETTE p) override {
        DdPalette* next = (DdPalette*)p;
        if (next)
            next->AddRef();
        if (palette)
            palette->Release();
        palette = next;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPalette(LPDIRECTDRAWPALETTE* out) override {
        if (!out)
            return DDERR_INVALIDPARAMS;
        if (palette)
            palette->AddRef();
        *out = (LPDIRECTDRAWPALETTE)palette;
        return palette ? DD_OK : DDERR_NOPALETTEATTACHED;
    }

    HRESULT STDMETHODCALLTYPE SetClipper(LPDIRECTDRAWCLIPPER c) override {
        DdClipper* next = (DdClipper*)c;
        if (next)
            next->AddRef();
        if (clipper)
            clipper->Release();
        clipper = next;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetClipper(LPDIRECTDRAWCLIPPER* out) override {
        if (!out)
            return DDERR_INVALIDPARAMS;
        if (clipper)
            clipper->AddRef();
        *out = (LPDIRECTDRAWCLIPPER)clipper;
        return clipper ? DD_OK : DDERR_NOCLIPPERATTACHED;
    }

    // ---- Lock / Unlock -------------------------------------------------
    HRESULT STDMETHODCALLTYPE Lock(LPRECT rect, LPDDSURFACEDESC2 desc, DWORD flags, HANDLE event) override {
        (void)flags;
        (void)event;
        if (!desc || desc->dwSize < sizeof(DDSURFACEDESC))
            return DDERR_INVALIDPARAMS;
        if (lost)
            return DDERR_SURFACELOST;
        if (!bits)
            return DDERR_INVALIDOBJECT;

        DWORD size = desc->dwSize;
        RECT r = {0, 0, width, height};
        if (rect) {
            r.left = rect->left < 0 ? 0 : rect->left;
            r.top = rect->top < 0 ? 0 : rect->top;
            r.right = rect->right > width ? width : rect->right;
            r.bottom = rect->bottom > height ? height : rect->bottom;
            if (r.left >= r.right || r.top >= r.bottom)
                return DDERR_INVALIDPARAMS;
        }

        memset(desc, 0, size >= sizeof(DDSURFACEDESC2) ? sizeof(DDSURFACEDESC2) : sizeof(DDSURFACEDESC));
        desc->dwSize = size;
        desc->dwFlags = DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PIXELFORMAT |
                        DDSD_PITCH | DDSD_LPSURFACE;
        desc->dwWidth = (DWORD)(r.right - r.left);
        desc->dwHeight = (DWORD)(r.bottom - r.top);
        desc->lPitch = (LONG)pitch;
        if (pf.dwFlags & DDPF_FOURCC) {
            desc->dwFlags |= DDSD_LINEARSIZE;
            desc->dwLinearSize = linear_size;
            desc->lpSurface = bits;
        } else {
            desc->lpSurface = bits + (usize)r.top * pitch +
                              (usize)r.left * bytes_per_pixel(pf);
        }
        desc->ddpfPixelFormat = pf;
        desc->ddsCaps.dwCaps = caps;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE Unlock(LPRECT rect) override {
        (void)rect;
        return DD_OK;
    }

    // ---- GDI DC round trip --------------------------------------------
    HRESULT STDMETHODCALLTYPE Initialize(LPDIRECTDRAW, LPDDSURFACEDESC2) override {
        return DDERR_ALREADYINITIALIZED;
    }

    HRESULT STDMETHODCALLTYPE GetDC(HDC* out) override;
    HRESULT STDMETHODCALLTYPE ReleaseDC(HDC dc) override;

    // ---- Blitting ------------------------------------------------------
    HRESULT STDMETHODCALLTYPE Blt(LPRECT dst_rect, LPDIRECTDRAWSURFACE7 src,
                                  LPRECT src_rect, DWORD flags,
                                  LPDDBLTFX fx) override;
    HRESULT STDMETHODCALLTYPE BltFast(DWORD x, DWORD y, LPDIRECTDRAWSURFACE7 src,
                                      LPRECT src_rect, DWORD flags) override;

    // ---- Presentation --------------------------------------------------
    HRESULT STDMETHODCALLTYPE Flip(LPDIRECTDRAWSURFACE7 target, DWORD flags) override;

    // ---- Unsupported overlay/state calls -------------------------------
    HRESULT STDMETHODCALLTYPE AddOverlayDirtyRect(LPRECT) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE BltBatch(LPDDBLTBATCH, DWORD, DWORD) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumOverlayZOrders(DWORD, LPVOID, LPDDENUMSURFACESCALLBACK7) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE GetBltStatus(DWORD flags) override { (void)flags; return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetFlipStatus(DWORD flags) override { (void)flags; return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetOverlayPosition(LPLONG x, LPLONG y) override {
        if (x) *x = 0;
        if (y) *y = 0;
        return DD_OK;
    }
    HRESULT STDMETHODCALLTYPE SetOverlayPosition(LONG, LONG) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE UpdateOverlay(LPRECT, LPDIRECTDRAWSURFACE7, LPRECT, DWORD, LPDDOVERLAYFX) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE UpdateOverlayDisplay(DWORD) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE UpdateOverlayZOrder(DWORD, LPDIRECTDRAWSURFACE7) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE GetDDInterface(LPVOID* out) override;
    HRESULT STDMETHODCALLTYPE PageLock(DWORD) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE PageUnlock(DWORD) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE SetSurfaceDesc(LPDDSURFACEDESC2, DWORD) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, LPVOID, DWORD, DWORD) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, LPVOID, LPDWORD) override { return DDERR_NOTFOUND; }
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetUniquenessValue(LPDWORD v) override { if (v) *v = 0; return DD_OK; }
    HRESULT STDMETHODCALLTYPE ChangeUniquenessValue() override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE SetPriority(DWORD) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetPriority(LPDWORD p) override { if (p) *p = 0; return DD_OK; }
    HRESULT STDMETHODCALLTYPE SetLOD(DWORD) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetLOD(LPDWORD l) override { if (l) *l = 0; return DD_OK; }

};

ULONG STDMETHODCALLTYPE DdSurface::Release() {
    u32 r = ref_dec(&refs);
    if (r == 0)
        delete this;
    return r;
}

// ---------------------------------------------------------------------------
// Direct3D 7 device proxy
//
// D7VK implements the actual D3D7 device itself on top of DXVK's D3D9 backend.
// The proxied device exists for two reasons: its reference count tracks the
// DirectDraw surface that owns the render target, and IDirect3DDevice7::Load is
// forwarded here to copy a texture image into a surface. Everything else is
// implemented by D7VK, so the proxy only needs safe stubs.
// ---------------------------------------------------------------------------

class DdDevice7 final : public IDirect3DDevice7 {
public:
    DdDrawState* state;
    IDirectDrawSurface7* render_target;
    u32 refs = 1;

    DdDevice7(DdDrawState* st, IDirectDrawSurface7* rt)
        : state(st), render_target(rt) {
        state_addref(state);
        if (render_target)
            render_target->AddRef();
    }

    ~DdDevice7() {
        if (render_target)
            render_target->Release();
        state_release(state);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (same_iid(riid, IID_IUnknown) || same_iid(riid, IID_IDirect3DDevice7)) {
            AddRef();
            *out = static_cast<IDirect3DDevice7*>(this);
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ref_inc(&refs); }

    ULONG STDMETHODCALLTYPE Release() override {
        u32 r = ref_dec(&refs);
        if (r == 0)
            delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE GetCaps(D3DDEVICEDESC7* desc) override {
        if (!desc)
            return DDERR_INVALIDPARAMS;
        memset(desc, 0, sizeof(*desc));
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE EnumTextureFormats(LPD3DENUMPIXELFORMATSCALLBACK, void*) override {
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE BeginScene() override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE EndScene() override { return DD_OK; }

    HRESULT STDMETHODCALLTYPE GetDirect3D(IDirect3D7** d3d) override {
        if (d3d)
            *d3d = nullptr;
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE SetRenderTarget(IDirectDrawSurface7* surface, DWORD) override {
        if (!surface)
            return DDERR_INVALIDPARAMS;
        surface->AddRef();
        if (render_target)
            render_target->Release();
        render_target = surface;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetRenderTarget(IDirectDrawSurface7** surface) override {
        if (!surface)
            return DDERR_INVALIDPARAMS;
        *surface = render_target;
        if (render_target)
            render_target->AddRef();
        return render_target ? DD_OK : DDERR_NOTFOUND;
    }

    HRESULT STDMETHODCALLTYPE Clear(DWORD, D3DRECT*, DWORD, D3DCOLOR, D3DVALUE,
                                    DWORD) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE SetTransform(D3DTRANSFORMSTATETYPE, D3DMATRIX*) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetTransform(D3DTRANSFORMSTATETYPE, D3DMATRIX*) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE SetViewport(D3DVIEWPORT7*) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE MultiplyTransform(D3DTRANSFORMSTATETYPE, D3DMATRIX*) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetViewport(D3DVIEWPORT7*) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE SetMaterial(D3DMATERIAL7*) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetMaterial(D3DMATERIAL7*) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE SetLight(DWORD, D3DLIGHT7*) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetLight(DWORD, D3DLIGHT7*) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE SetRenderState(D3DRENDERSTATETYPE, DWORD) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetRenderState(D3DRENDERSTATETYPE, LPDWORD) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE BeginStateBlock() override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE EndStateBlock(LPDWORD) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE PreLoad(IDirectDrawSurface7*) override { return DD_OK; }

    HRESULT STDMETHODCALLTYPE DrawPrimitive(D3DPRIMITIVETYPE, DWORD, void*, DWORD, DWORD) override {
        return DD_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(D3DPRIMITIVETYPE, DWORD, void*, DWORD,
                                                   WORD*, DWORD, DWORD) override {
        return DD_OK;
    }
    HRESULT STDMETHODCALLTYPE SetClipStatus(D3DCLIPSTATUS*) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetClipStatus(D3DCLIPSTATUS*) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE DrawPrimitiveStrided(D3DPRIMITIVETYPE, DWORD,
                                                   D3DDRAWPRIMITIVESTRIDEDDATA*, DWORD,
                                                   DWORD) override {
        return DD_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveStrided(D3DPRIMITIVETYPE, DWORD,
                                                          D3DDRAWPRIMITIVESTRIDEDDATA*,
                                                          DWORD, WORD*, DWORD, DWORD) override {
        return DD_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawPrimitiveVB(D3DPRIMITIVETYPE, IDirect3DVertexBuffer7*, DWORD,
                                              DWORD, DWORD) override {
        return DD_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveVB(D3DPRIMITIVETYPE, IDirect3DVertexBuffer7*,
                                                     DWORD, DWORD, WORD*, DWORD, DWORD) override {
        return DD_OK;
    }
    HRESULT STDMETHODCALLTYPE ComputeSphereVisibility(D3DVECTOR*, D3DVALUE*, DWORD, DWORD,
                                                       DWORD*) override {
        return DD_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTexture(DWORD, IDirectDrawSurface7**) override {
        return DDERR_NOTFOUND;
    }
    HRESULT STDMETHODCALLTYPE SetTexture(DWORD, IDirectDrawSurface7*) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetTextureStageState(DWORD, D3DTEXTURESTAGESTATETYPE,
                                                    LPDWORD) override {
        return DD_OK;
    }
    HRESULT STDMETHODCALLTYPE SetTextureStageState(DWORD, D3DTEXTURESTAGESTATETYPE,
                                                    DWORD) override {
        return DD_OK;
    }
    HRESULT STDMETHODCALLTYPE ValidateDevice(LPDWORD) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE ApplyStateBlock(DWORD) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE CaptureStateBlock(DWORD) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE DeleteStateBlock(DWORD) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE CreateStateBlock(D3DSTATEBLOCKTYPE, LPDWORD) override {
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE Load(IDirectDrawSurface7* dst, POINT* dst_point,
                                    IDirectDrawSurface7* src, RECT* src_rect,
                                    DWORD flags) override {
        if (!dst || !src)
            return DDERR_INVALIDPARAMS;
        i32 w = 0;
        i32 h = 0;
        if (src_rect) {
            w = src_rect->right - src_rect->left;
            h = src_rect->bottom - src_rect->top;
        } else {
            DDSURFACEDESC2 sd = {};
            sd.dwSize = sizeof(sd);
            if (FAILED(src->GetSurfaceDesc(&sd)))
                return DDERR_INVALIDPARAMS;
            w = (i32)sd.dwWidth;
            h = (i32)sd.dwHeight;
        }
        RECT dest = {dst_point ? dst_point->x : 0, dst_point ? dst_point->y : 0, 0, 0};
        dest.right = dest.left + w;
        dest.bottom = dest.top + h;
        return dst->Blt(&dest, src, src_rect, flags, nullptr);
    }

    HRESULT STDMETHODCALLTYPE LightEnable(DWORD, WINBOOL) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetLightEnable(DWORD, WINBOOL*) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE SetClipPlane(DWORD, D3DVALUE*) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetClipPlane(DWORD, D3DVALUE*) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetInfo(DWORD, void*, DWORD) override { return E_NOTIMPL; }
};

// ---------------------------------------------------------------------------
// Format helpers that need the full surface definition
// ---------------------------------------------------------------------------

DdFmt fmt_of(const DDPIXELFORMAT& pf, const DdPalette* palette) {
    DdFmt f = {};
    (void)palette;
    f.bpp = pf.dwRGBBitCount;
    f.fourcc = (pf.dwFlags & DDPF_FOURCC) != 0;
    f.fourcc_value = pf.dwFourCC;
    f.rmask = pf.dwRBitMask;
    f.gmask = pf.dwGBitMask;
    f.bmask = pf.dwBBitMask;
    f.amask = pf.dwRGBAlphaBitMask;
    if (palette) {
        f.palette = nullptr;
        f.palette_count = palette->count;
    }
    return f;
}

u32 pixel_read(const DdSurface& s, const u8* row, i32 x) {
    const DdFmt f = fmt_of(s.pf, s.palette);
    if (f.fourcc)
        return 0;
    switch (f.bpp) {
    case 32: {
        u32 v;
        memcpy(&v, row + (usize)x * 4, 4);
        if (f.rmask || f.gmask || f.bmask)
            return 0xff000000u | (expand_mask(v, f.rmask) << 16) |
                   (expand_mask(v, f.gmask) << 8) | expand_mask(v, f.bmask);
        return v;
    }
    case 24: {
        const u8* p = row + (usize)x * 3;
        return 0xff000000u | ((u32)p[2] << 16) | ((u32)p[1] << 8) | p[0];
    }
    case 16: {
        u16 v;
        memcpy(&v, row + (usize)x * 2, 2);
        if (f.rmask || f.gmask || f.bmask)
            return 0xff000000u | (expand_mask(v, f.rmask) << 16) |
                   (expand_mask(v, f.gmask) << 8) | expand_mask(v, f.bmask);
        return 0xff000000u | (((u32)((v >> 10) & 0x1f) * 255 / 31) << 16) |
               (((u32)((v >> 5) & 0x1f) * 255 / 31) << 8) |
               ((u32)(v & 0x1f) * 255 / 31);
    }
    case 8:
        return 0xff000000u | palette_entry(s.palette, row[x]);
    case 4: {
        const u8 v = row[x / 2];
        const u32 idx = (x & 1) ? (v & 0x0f) : (v >> 4);
        return 0xff000000u | palette_entry(s.palette, idx);
    }
    case 1: {
        const u8 v = row[x / 8];
        const u32 idx = (v >> (7 - (x & 7))) & 1;
        return 0xff000000u | (idx ? 0xffffffu : 0);
    }
    default:
        return 0xff000000u;
    }
}

void pixel_write(const DdSurface& s, u8* row, i32 x, u32 argb) {
    const DdFmt f = fmt_of(s.pf, s.palette);
    if (f.fourcc)
        return;
    const u32 r = (argb >> 16) & 0xff;
    const u32 g = (argb >> 8) & 0xff;
    const u32 b = argb & 0xff;
    switch (f.bpp) {
    case 32: {
        u32 v = 0;
        if (f.rmask || f.gmask || f.bmask) {
            v = pack_mask(r, f.rmask) | pack_mask(g, f.gmask) |
                pack_mask(b, f.bmask) | pack_mask((argb >> 24) & 0xff, f.amask);
        } else {
            v = (argb & 0x00ffffffu) | ((argb >> 24) & 0xff) << 24;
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
        u16 v;
        if (f.rmask || f.gmask || f.bmask) {
            v = (u16)(pack_mask(r, f.rmask) | pack_mask(g, f.gmask) |
                      pack_mask(b, f.bmask));
        } else {
            v = (u16)(((r * 31 + 127) / 255) << 11 | ((g * 63 + 127) / 255) << 5 |
                       ((b * 31 + 127) / 255));
        }
        memcpy(row + (usize)x * 2, &v, 2);
        return;
    }
    case 8:
        row[x] = (u8)(argb & 0xff);
        return;
    case 4: {
        u8* p = &row[x / 2];
        u8 idx = (u8)(argb & 0x0f);
        if (x & 1)
            *p = (u8)((*p & 0xf0) | (idx & 0x0f));
        else
            *p = (u8)((*p & 0x0f) | ((idx & 0x0f) << 4));
        return;
    }
    case 1: {
        const u32 black = r * r + g * g + b * b;
        const u32 white = (255 - r) * (255 - r) + (255 - g) * (255 - g) +
                          (255 - b) * (255 - b);
        u8* p = &row[x / 8];
        const u8 bit = (u8)(1u << (7 - (x & 7)));
        if (white < black)
            *p = (u8)(*p | bit);
        else
            *p = (u8)(*p & ~bit);
        return;
    }
    default:
        return;
    }
}

} // namespace

namespace {

// ---------------------------------------------------------------------------
// Texture object: surfaces with DDSCAPS_TEXTURE answer texture queries.
// ---------------------------------------------------------------------------

class DdTexture final : public IDirect3DTexture2 {
public:
    DdSurface* surface;
    u32 refs = 1;

    explicit DdTexture(DdSurface* s) : surface(s) {
        if (surface)
            surface->AddRef();
    }
    ~DdTexture() {
        if (surface)
            surface->Release();
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (same_iid(riid, IID_IUnknown) ||
            same_iid(riid, IID_IDirect3DTexture) ||
            same_iid(riid, IID_IDirect3DTexture2)) {
            AddRef();
            *out = this;
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ref_inc(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        u32 r = ref_dec(&refs);
        if (r == 0)
            delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetHandle(LPDIRECT3DDEVICE2, LPD3DTEXTUREHANDLE out) override {
        if (!out)
            return DDERR_INVALIDPARAMS;
        *out = (D3DTEXTUREHANDLE)(uptr)surface;
        return DD_OK;
    }
    HRESULT STDMETHODCALLTYPE PaletteChanged(DWORD, DWORD) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE Load(LPDIRECT3DTEXTURE2 src) override {
        if (!src)
            return DDERR_INVALIDPARAMS;
        DdTexture* other = static_cast<DdTexture*>(src);
        if (!surface || !other || !other->surface)
            return DDERR_INVALIDPARAMS;
        RECT dst = {0, 0, surface->width, surface->height};
        RECT s = {0, 0, other->surface->width, other->surface->height};
        return surface->Blt(&dst, other->surface, &s, DDBLT_WAIT, nullptr);
    }
};

HRESULT STDMETHODCALLTYPE DdSurface::QueryInterface(REFIID riid, void** out) {
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (same_iid(riid, IID_IUnknown) ||
        same_iid(riid, IID_IDirectDrawSurface) ||
        same_iid(riid, IID_IDirectDrawSurface2) ||
        same_iid(riid, IID_IDirectDrawSurface3) ||
        same_iid(riid, IID_IDirectDrawSurface4) ||
        same_iid(riid, IID_IDirectDrawSurface7)) {
        AddRef();
        *out = static_cast<IDirectDrawSurface7*>(this);
        return S_OK;
    }
    if (same_iid(riid, IID_IDirect3DTexture) ||
        same_iid(riid, IID_IDirect3DTexture2)) {
        if (!(caps & DDSCAPS_TEXTURE)) {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        DdTexture* tex = new DdTexture(this);
        if (!tex)
            return E_OUTOFMEMORY;
        *out = static_cast<IDirect3DTexture2*>(tex);
        return S_OK;
    }
    return E_NOINTERFACE;
}

// ---------------------------------------------------------------------------
// Global DirectDraw state shared by every interface version.
// ---------------------------------------------------------------------------

struct DdDrawState {
    i32 mode_w = 640;
    i32 mode_h = 480;
    i32 mode_bpp = 32;
    u32 hwnd = 0;
    DWORD coop = 0;
    DdSurface* primary = nullptr;
    DdSurface* gdi = nullptr;
    DdSurface** surfaces = nullptr;
    u32 surface_count = 0;
    u32 surface_cap = 0;
    u32 refs = 0;

    ~DdDrawState() {
        free(surfaces);
    }
};

void state_addref(DdDrawState* st) {
    if (st)
        ref_inc(&st->refs);
}

void state_release(DdDrawState* st) {
    if (st && ref_dec(&st->refs) == 0)
        delete st;
}

void state_track(DdDrawState* st, DdSurface* s) {
    if (!st || !s)
        return;
    if (st->surface_count >= st->surface_cap) {
        u32 next_cap = st->surface_cap ? st->surface_cap * 2 : 64;
        DdSurface** next = (DdSurface**)realloc(st->surfaces, (usize)next_cap * sizeof(DdSurface*));
        if (!next)
            return;
        st->surfaces = next;
        st->surface_cap = next_cap;
    }
    st->surfaces[st->surface_count++] = s;
}

HRESULT STDMETHODCALLTYPE DdPalette::SetEntries(
    DWORD flags_, DWORD start, DWORD count_, LPPALETTEENTRY table) {
    (void)flags_;
    if (!table || start >= 256)
        return DDERR_INVALIDPARAMS;
    if (count_ == 0 || count_ > 256 - start)
        count_ = 256 - start;
    for (DWORD i = 0; i < count_; i++)
        entries[start + i] = table[i];
    if (start + count_ > count)
        count = start + count_;

    // An open GetDC() owns a GDI DIB whose colour table is a snapshot. Update
    // every live DC using this palette so GetPixel() sees the new colours.
    u32 colors[256];
    for (DWORD i = 0; i < count_; i++) {
        const PALETTEENTRY& e = entries[start + i];
        colors[i] = ((u32)e.peRed << 16) | ((u32)e.peGreen << 8) | e.peBlue;
    }
    if (state) {
        for (u32 i = 0; i < state->surface_count; i++) {
            DdSurface* s = state->surfaces[i];
            if (s && s->palette == this && s->dc)
                SetDIBColorTable(s->dc, start, count_, colors);
        }
    }
    return DD_OK;
}

void state_untrack(DdDrawState* st, DdSurface* s) {
    if (!st)
        return;
    for (u32 i = 0; i < st->surface_count; i++) {
        if (st->surfaces[i] != s)
            continue;
        for (u32 j = i + 1; j < st->surface_count; j++)
            st->surfaces[j - 1] = st->surfaces[j];
        st->surface_count--;
        break;
    }
    if (st->primary == s)
        st->primary = nullptr;
    if (st->gdi == s)
        st->gdi = nullptr;
}

DdSurface* state_surface_new(DdDrawState* st) {
    DdSurface* s = new DdSurface();
    if (!s)
        return nullptr;
    s->state = st;
    state_addref(st);
    return s;
}

DDPIXELFORMAT mode_format(DdDrawState* st) {
    return make_rgb_format((u32)st->mode_bpp);
}

HRESULT surface_alloc(DdSurface* s, i32 w, i32 h, DDPIXELFORMAT pf) {
    if (w <= 0 || h <= 0)
        return DDERR_INVALIDPARAMS;
    s->width = w;
    s->height = h;
    s->pf = pf;
    if (pf.dwFlags & DDPF_FOURCC) {
        s->linear_size = raw_surface_size(w, h, pf);
        if (!s->linear_size)
            return DDERR_INVALIDPARAMS;
        s->pitch = s->linear_size;
        s->bits = (u8*)calloc(s->linear_size, 1);
    } else {
        if (!pf.dwRGBBitCount)
            pf = make_rgb_format(32);
        if (!bpp_valid(pf.dwRGBBitCount))
            return DDERR_INVALIDPARAMS;
        s->pf = pf;
        s->pitch = surface_pitch(w, pf);
        const u32 total = raw_surface_size(w, h, pf);
        if (!s->pitch || !total)
            return DDERR_INVALIDPARAMS;
        s->bits = (u8*)calloc(total, 1);
    }
    if (!s->bits)
        return DDERR_OUTOFMEMORY;
    return DD_OK;
}

HRESULT create_surface_common(DdDrawState* st, DDSURFACEDESC2* desc, DdSurface** out) {
    if (!desc || !out)
        return DDERR_INVALIDPARAMS;
    *out = nullptr;

    const DWORD desc_size = desc->dwSize;
    if (desc_size < sizeof(DDSURFACEDESC))
        return DDERR_INVALIDPARAMS;

    const DWORD caps = (desc->dwFlags & DDSD_CAPS) ? desc->ddsCaps.dwCaps : 0;

    i32 w = 0;
    i32 h = 0;
    if (desc->dwFlags & DDSD_WIDTH)
        w = (i32)desc->dwWidth;
    if (desc->dwFlags & DDSD_HEIGHT)
        h = (i32)desc->dwHeight;
    if (caps & DDSCAPS_PRIMARYSURFACE) {
        if (!(desc->dwFlags & DDSD_WIDTH))
            w = st->mode_w;
        if (!(desc->dwFlags & DDSD_HEIGHT))
            h = st->mode_h;
    }

    DDPIXELFORMAT pf = {};
    if ((desc->dwFlags & DDSD_PIXELFORMAT) &&
        (desc->ddpfPixelFormat.dwFlags != 0)) {
        pf = desc->ddpfPixelFormat;
        pf.dwSize = sizeof(pf);
    } else {
        pf = mode_format(st);
    }

    DdSurface* s = state_surface_new(st);
    if (!s)
        return DDERR_OUTOFMEMORY;

    HRESULT hr = surface_alloc(s, w, h, pf);
    if (FAILED(hr)) {
        delete s;
        return hr;
    }

    s->caps = caps;
    s->is_legacy_caps = desc_size < sizeof(DDSURFACEDESC2);
    s->caps2 = desc_size >= sizeof(DDSURFACEDESC2) ? desc->ddsCaps.dwCaps2 : 0;
    if (caps & DDSCAPS_PRIMARYSURFACE) {
        s->is_primary = true;
        s->caps |= DDSCAPS_FLIP | DDSCAPS_COMPLEX;
        s->caps &= ~DDSCAPS_BACKBUFFER;
        st->primary = s;
        st->gdi = s;
    }

    // Create back buffers and mip-map chains requested in the description.
    if (caps & DDSCAPS_PRIMARYSURFACE) {
        u32 back_count = 0;
        if (desc->dwFlags & DDSD_BACKBUFFERCOUNT)
            back_count = desc->dwBackBufferCount;
        if (back_count > ARRAY_SIZE(s->attached))
            back_count = ARRAY_SIZE(s->attached);
        for (u32 i = 0; i < back_count; i++) {
            DdSurface* b = state_surface_new(st);
            if (!b || FAILED(surface_alloc(b, w, h, pf))) {
                delete b;
                break;
            }
            b->is_legacy_caps = s->is_legacy_caps;
            b->caps = DDSCAPS_BACKBUFFER | DDSCAPS_FLIP | DDSCAPS_COMPLEX;
            if (SUCCEEDED(s->AddAttachedSurface(b)))
                state_track(st, b);
            b->Release();
        }
    } else if ((caps & DDSCAPS_TEXTURE) &&
               (desc->dwFlags & DDSD_MIPMAPCOUNT)) {
        DdSurface* parent = s;
        i32 mw = w;
        i32 mh = h;
        for (u32 i = 1; i < desc->dwMipMapCount && i < 8; i++) {
            mw = mw > 1 ? mw / 2 : 1;
            mh = mh > 1 ? mh / 2 : 1;
            DdSurface* m = state_surface_new(st);
            if (!m || FAILED(surface_alloc(m, mw, mh, pf))) {
                delete m;
                break;
            }
            m->is_legacy_caps = s->is_legacy_caps;
            m->caps = DDSCAPS_TEXTURE;
            if (FAILED(parent->AddAttachedSurface(m))) {
                m->Release();
                break;
            }
            state_track(st, m);
            m->Release();
            parent = m;
        }
    }

    state_track(st, s);
    *out = s;
    return DD_OK;
}

u32 surface_pixel(const DdSurface* s, i32 x, i32 y) {
    if (!s || !s->bits || x < 0 || y < 0 || x >= s->width || y >= s->height)
        return 0;
    return pixel_read(*s, s->bits + (usize)y * s->pitch, x);
}

void surface_set(DdSurface* s, i32 x, i32 y, u32 argb) {
    if (!s || !s->bits || x < 0 || y < 0 || x >= s->width || y >= s->height)
        return;
    pixel_write(*s, s->bits + (usize)y * s->pitch, x, argb);
}

u32 surface_raw_pixel(const DdSurface* s, i32 x, i32 y) {
    if (!s || !s->bits || (s->pf.dwFlags & DDPF_FOURCC) ||
        x < 0 || y < 0 || x >= s->width || y >= s->height)
        return 0;
    const u8* row = s->bits + (usize)y * s->pitch;
    switch (s->pf.dwRGBBitCount) {
    case 32: {
        u32 v;
        memcpy(&v, row + (usize)x * 4, 4);
        return v;
    }
    case 24: {
        const u8* p = row + (usize)x * 3;
        return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16);
    }
    case 16: {
        u16 v;
        memcpy(&v, row + (usize)x * 2, 2);
        return v;
    }
    case 8:
        return row[x];
    case 4: {
        const u8 v = row[x / 2];
        return (x & 1) ? (v & 0x0fu) : (v >> 4);
    }
    case 1:
        return (row[x / 8] >> (7 - (x & 7))) & 1u;
    default:
        return 0;
    }
}

void surface_set_raw(DdSurface* s, i32 x, i32 y, u32 raw) {
    if (!s || !s->bits || (s->pf.dwFlags & DDPF_FOURCC) ||
        x < 0 || y < 0 || x >= s->width || y >= s->height)
        return;
    u8* row = s->bits + (usize)y * s->pitch;
    switch (s->pf.dwRGBBitCount) {
    case 32:
        memcpy(row + (usize)x * 4, &raw, 4);
        return;
    case 24: {
        u8* p = row + (usize)x * 3;
        p[0] = (u8)(raw & 0xffu);
        p[1] = (u8)((raw >> 8) & 0xffu);
        p[2] = (u8)((raw >> 16) & 0xffu);
        return;
    }
    case 16: {
        u16 v = (u16)(raw & 0xffffu);
        memcpy(row + (usize)x * 2, &v, 2);
        return;
    }
    case 8:
        row[x] = (u8)(raw & 0xffu);
        return;
    case 4: {
        u8* p = &row[x / 2];
        u8 idx = (u8)(raw & 0x0fu);
        if (x & 1)
            *p = (u8)((*p & 0xf0u) | idx);
        else
            *p = (u8)((*p & 0x0fu) | (idx << 4));
        return;
    }
    case 1: {
        u8* p = &row[x / 8];
        const u8 bit = (u8)(1u << (7 - (x & 7)));
        if (raw & 1u)
            *p = (u8)(*p | bit);
        else
            *p = (u8)(*p & ~bit);
        return;
    }
    default:
        return;
    }
}

bool same_pixel_format(const DDPIXELFORMAT& a, const DDPIXELFORMAT& b) {
    if ((a.dwFlags & DDPF_FOURCC) || (b.dwFlags & DDPF_FOURCC))
        return false;
    return a.dwRGBBitCount == b.dwRGBBitCount &&
           a.dwRBitMask == b.dwRBitMask &&
           a.dwGBitMask == b.dwGBitMask &&
           a.dwBBitMask == b.dwBBitMask &&
           a.dwRGBAlphaBitMask == b.dwRGBAlphaBitMask;
}

bool color_in_key(u32 color, const DDCOLORKEY& key) {
    u32 low = key.dwColorSpaceLowValue;
    u32 high = key.dwColorSpaceHighValue;
    if (high < low)
        high = low;
    return color >= low && color <= high;
}

void present_primary(DdDrawState* st) {
    if (!st || !st->primary || !st->hwnd)
        return;
    DdSurface* p = st->primary;
    if (!p->bits || p->width <= 0 || p->height <= 0)
        return;
    void* window_pixels = nullptr;
    int ww = 0;
    int wh = 0;
    if (!user32_get_backbuffer(st->hwnd, &window_pixels, &ww, &wh) ||
        !window_pixels || ww <= 0 || wh <= 0)
        return;

    // Nearest-neighbour stretch from the primary surface into the window.
    u32* dst = (u32*)window_pixels;
    for (i32 y = 0; y < wh; y++) {
        const i32 sy = (i32)((i64)y * p->height / wh);
        for (i32 x = 0; x < ww; x++) {
            const i32 sx = (i32)((i64)x * p->width / ww);
            dst[(usize)y * (usize)ww + (usize)x] = surface_pixel(p, sx, sy);
        }
    }
    user32_present_gdi_window(st->hwnd);
}

} // namespace

// ---------------------------------------------------------------------------
// Surface blitting, presentation and GDI DCs
// ---------------------------------------------------------------------------

namespace {

void destroy_surface_dc(DdSurface* s) {
    if (!s || !s->dc)
        return;
    if (s->dc_old_bitmap)
        SelectObject(s->dc, s->dc_old_bitmap);
    if (s->dc_bitmap)
        DeleteObject(s->dc_bitmap);
    DeleteDC(s->dc);
    s->dc = 0;
    s->dc_bitmap = 0;
    s->dc_old_bitmap = 0;
    s->dc_bits = nullptr;
    s->dc_pitch = 0;
}

} // namespace

HRESULT STDMETHODCALLTYPE DdSurface::GetDC(HDC* out) {
    if (!out)
        return DDERR_INVALIDPARAMS;
    *out = nullptr;
    if (lost)
        return DDERR_SURFACELOST;
    if (!bits)
        return DDERR_INVALIDOBJECT;
    if (pf.dwFlags & DDPF_FOURCC)
        return DDERR_UNSUPPORTED;

    const u32 bpp = pf.dwRGBBitCount;
    if (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32)
        return DDERR_UNSUPPORTED;
    if (dc)
        return DDERR_DCALREADYCREATED;

    const u32 mem = CreateCompatibleDC(0);
    if (!mem)
        return DDERR_CANTCREATEDC;

    u32 bitmap = 0;
    void* dib_bits = nullptr;

    if (bpp == 1 || bpp == 4 || bpp == 8) {
        BITMAPINFO* bmi = (BITMAPINFO*)calloc(
            1, sizeof(BITMAPINFOHEADER) + 256 * sizeof(u32));
        if (!bmi) {
            DeleteDC(mem);
            return DDERR_OUTOFMEMORY;
        }
        bmi->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi->bmiHeader.biWidth = width;
        bmi->bmiHeader.biHeight = -height;
        bmi->bmiHeader.biPlanes = 1;
        bmi->bmiHeader.biBitCount = bpp;
        bmi->bmiHeader.biCompression = DdBI_RGB;
        bmi->bmiHeader.biClrUsed = bpp == 8 ? 256 : (bpp == 4 ? 16 : 2);
        u32* colors = (u32*)((u8*)bmi + sizeof(BITMAPINFOHEADER));
        if (bpp == 1) {
            colors[0] = 0;
            colors[1] = 0xffffffu;
        } else {
            for (u32 i = 0; i < 256; i++) {
                const u32 r = palette ? palette->entries[i].peRed : (u8)i;
                const u32 g = palette ? palette->entries[i].peGreen : (u8)i;
                const u32 b = palette ? palette->entries[i].peBlue : (u8)i;
                colors[i] = (r << 16) | (g << 8) | b;
            }
        }
        bitmap = CreateDIBSection(mem, bmi, DdDIB_RGB_COLORS, &dib_bits, 0, 0);
        free(bmi);
    } else {
        struct DibInfo {
            BITMAPINFOHEADER header;
            DWORD masks[3];
        } bmi = {};
        bmi.header.biSize = sizeof(BITMAPINFOHEADER);
        bmi.header.biWidth = width;
        bmi.header.biHeight = -height;
        bmi.header.biPlanes = 1;
        bmi.header.biBitCount = bpp;
        const bool has_masks = (pf.dwRBitMask || pf.dwGBitMask || pf.dwBBitMask);
        bmi.header.biCompression = (bpp != 24 && has_masks) ? DdBI_BITFIELDS : DdBI_RGB;
        bmi.masks[0] = pf.dwRBitMask;
        bmi.masks[1] = pf.dwGBitMask;
        bmi.masks[2] = pf.dwBBitMask;
        bitmap = CreateDIBSection(mem, (const BITMAPINFO*)&bmi, DdDIB_RGB_COLORS,
                                  &dib_bits, 0, 0);
    }

    if (!bitmap || !dib_bits) {
        if (bitmap)
            DeleteObject(bitmap);
        DeleteDC(mem);
        return DDERR_CANTCREATEDC;
    }

    const u32 old = SelectObject(mem, bitmap);
    if (!old || old == 0xffffffffu) {
        DeleteObject(bitmap);
        DeleteDC(mem);
        return DDERR_CANTCREATEDC;
    }

    dc = mem;
    dc_bitmap = bitmap;
    dc_old_bitmap = old;
    dc_bits = (u8*)dib_bits;
    dc_pitch = surface_pitch(width, pf);

    // HDC drawing starts from the current surface contents.
    if (dc_pitch && pitch) {
        const u32 rows = (u32)height;
        const u32 row_bytes = pitch < dc_pitch ? pitch : dc_pitch;
        for (u32 y = 0; y < rows; y++)
            memcpy(dc_bits + (usize)y * dc_pitch,
                   bits + (usize)y * pitch, row_bytes);
    }

    *out = (HDC)(uptr)mem;
    return DD_OK;
}

HRESULT STDMETHODCALLTYPE DdSurface::ReleaseDC(HDC hdc) {
    if (!dc || (u32)(uptr)hdc != dc)
        return DDERR_NODC;
    if (!dc_bits || !bits) {
        destroy_surface_dc(this);
        return DDERR_INVALIDOBJECT;
    }
    if (dc_pitch && pitch) {
        const u32 rows = (u32)height;
        const u32 row_bytes = pitch < dc_pitch ? pitch : dc_pitch;
        for (u32 y = 0; y < rows; y++)
            memcpy(bits + (usize)y * pitch,
                   dc_bits + (usize)y * dc_pitch, row_bytes);
    }

    const bool present = is_primary;
    destroy_surface_dc(this);
    if (present)
        present_primary(state);
    return DD_OK;
}

HRESULT STDMETHODCALLTYPE DdSurface::Blt(LPRECT dst_rect, LPDIRECTDRAWSURFACE7 src,
                                         LPRECT src_rect, DWORD flags,
                                         LPDDBLTFX fx) {
    if (lost)
        return DDERR_SURFACELOST;

    RECT orig_d = {0, 0, width, height};
    if (dst_rect)
        orig_d = *dst_rect;
    if (orig_d.left >= orig_d.right || orig_d.top >= orig_d.bottom)
        return DD_OK;

    RECT d = orig_d;
    if (d.left < 0) d.left = 0;
    if (d.top < 0) d.top = 0;
    if (d.right > width) d.right = width;
    if (d.bottom > height) d.bottom = height;
    if (clipper && clipper->has_rect)
        clipper->clip_rect(d);
    if (d.left >= d.right || d.top >= d.bottom)
        return DD_OK;

    if (!src) {
        if (!(flags & DDBLT_COLORFILL))
            return DDERR_INVALIDPARAMS;
        const u32 color = fx ? fx->dwFillColor : 0;
        for (i32 y = d.top; y < d.bottom; y++)
            for (i32 x = d.left; x < d.right; x++)
                surface_set_raw(this, x, y, color);
        return DD_OK;
    }

    DdSurface* s = reinterpret_cast<DdSurface*>(src);
    if (lost || s->lost)
        return DDERR_SURFACELOST;

    RECT sd = {0, 0, s->width, s->height};
    if (src_rect)
        sd = *src_rect;
    if (sd.left < 0) sd.left = 0;
    if (sd.top < 0) sd.top = 0;
    if (sd.right > s->width) sd.right = s->width;
    if (sd.bottom > s->height) sd.bottom = s->height;
    if (sd.left >= sd.right || sd.top >= sd.bottom)
        return DD_OK;

    const i32 orig_dw = orig_d.right - orig_d.left;
    const i32 orig_dh = orig_d.bottom - orig_d.top;
    const i32 src_w = sd.right - sd.left;
    const i32 src_h = sd.bottom - sd.top;

    const bool use_src_override = (flags & DDBLT_KEYSRCOVERRIDE) && fx;
    const bool use_src_key = use_src_override ||
                             ((flags & DDBLT_KEYSRC) && (s->ckey_flags & DDCKEY_SRCBLT));
    const DDCOLORKEY src_key = use_src_override ? fx->ddckSrcColorkey : s->src_ckey;

    const bool use_dst_override = (flags & DDBLT_KEYDESTOVERRIDE) && fx;
    const bool use_dst_key = use_dst_override ||
                             ((flags & DDBLT_KEYDEST) && (ckey_flags & DDCKEY_DESTBLT));
    const DDCOLORKEY dst_key = use_dst_override ? fx->ddckDestColorkey : dst_ckey;

    const bool same_fmt = same_pixel_format(pf, s->pf);
    const bool overlap = (this == s);
    const bool scaling = (orig_dw != src_w || orig_dh != src_h);

    // For overlapping self-blits with scaling, snapshot source bits first so
    // writing to dst never corrupts unread source pixels.
    DdSurface snapshot;
    const DdSurface* src_view = s;
    u8* snap_buf = nullptr;
    if (overlap && scaling && s->bits && s->pitch && s->height > 0) {
        const usize snap_bytes = (usize)s->pitch * (usize)s->height;
        snap_buf = (u8*)malloc(snap_bytes);
        if (!snap_buf)
            return DDERR_OUTOFMEMORY;
        memcpy(snap_buf, s->bits, snap_bytes);
        snapshot.pf = s->pf;
        snapshot.width = s->width;
        snapshot.height = s->height;
        snapshot.pitch = s->pitch;
        snapshot.bits = snap_buf;
        snapshot.palette = s->palette;
        src_view = &snapshot;
    }

    const bool rev_y = overlap && !scaling && (orig_d.top > sd.top);
    const bool rev_x = overlap && !scaling && (orig_d.top == sd.top && orig_d.left > sd.left);
    const i32 y_start = rev_y ? (d.bottom - 1) : d.top;
    const i32 y_end = rev_y ? (d.top - 1) : d.bottom;
    const i32 y_step = rev_y ? -1 : 1;
    const i32 x_start = rev_x ? (d.right - 1) : d.left;
    const i32 x_end = rev_x ? (d.left - 1) : d.right;
    const i32 x_step = rev_x ? -1 : 1;

    for (i32 dy = y_start; dy != y_end; dy += y_step) {
        const i32 sy = sd.top + (i32)((i64)(dy - orig_d.top) * src_h / orig_dh);
        if (sy < 0 || sy >= src_view->height)
            continue;
        for (i32 dx = x_start; dx != x_end; dx += x_step) {
            const i32 sx = sd.left + (i32)((i64)(dx - orig_d.left) * src_w / orig_dw);
            if (sx < 0 || sx >= src_view->width)
                continue;
            const u32 raw_src = surface_raw_pixel(src_view, sx, sy);
            if (use_src_key && color_in_key(raw_src, src_key))
                continue;
            if (use_dst_key && color_in_key(surface_raw_pixel(this, dx, dy), dst_key))
                continue;
            if (same_fmt)
                surface_set_raw(this, dx, dy, raw_src);
            else
                surface_set(this, dx, dy, surface_pixel(src_view, sx, sy));
        }
    }

    if (snap_buf) {
        snapshot.bits = nullptr;
        snapshot.palette = nullptr;
        free(snap_buf);
    }
    return DD_OK;
}

HRESULT STDMETHODCALLTYPE DdSurface::BltFast(DWORD x, DWORD y, LPDIRECTDRAWSURFACE7 src,
                                             LPRECT src_rect, DWORD flags) {
    if (!src)
        return DDERR_INVALIDPARAMS;
    DdSurface* s = reinterpret_cast<DdSurface*>(src);
    RECT sd = {0, 0, s->width, s->height};
    if (src_rect)
        sd = *src_rect;
    RECT d = {(LONG)x, (LONG)y, (LONG)x + (sd.right - sd.left),
              (LONG)y + (sd.bottom - sd.top)};
    DWORD blt_flags = 0;
    if (flags & DDBLTFAST_SRCCOLORKEY)
        blt_flags |= DDBLT_KEYSRC;
    if (flags & DDBLTFAST_DESTCOLORKEY)
        blt_flags |= DDBLT_KEYDEST;
    return Blt(&d, src, &sd, blt_flags, nullptr);
}

HRESULT STDMETHODCALLTYPE DdSurface::Flip(LPDIRECTDRAWSURFACE7 target, DWORD flags) {
    (void)flags;
    if (lost)
        return DDERR_SURFACELOST;
    DdSurface* p = is_primary ? this : primary;
    if (!p)
        return DDERR_NOTFLIPPABLE;
    if (!is_primary && !primary)
        return DDERR_NOTFLIPPABLE;

    DdSurface* source = this;
    if (is_primary) {
        if (!attached_count)
            return DDERR_NOTFLIPPABLE;
        if (target)
            source = reinterpret_cast<DdSurface*>(target);
        else
            source = attached[p->back_index % p->attached_count];
        p->back_index = (p->back_index + 1) % p->attached_count;
    }
    if (!source || source == p)
        return DD_OK;

    RECT d = {0, 0, p->width, p->height};
    RECT s = {0, 0, source->width, source->height};
    p->Blt(&d, source, &s, 0, nullptr);
    present_primary(state);
    return DD_OK;
}

namespace {

// ---------------------------------------------------------------------------
// DirectDraw core operations shared by the versioned interfaces
// ---------------------------------------------------------------------------

DdDrawState* state_new(void) {
    DdDrawState* st = new DdDrawState();
    return st;
}

HRESULT core_set_coop(DdDrawState* st, HWND hwnd, DWORD flags) {
    st->hwnd = (u32)(uptr)hwnd;
    st->coop = flags;
    return DD_OK;
}

HRESULT core_set_mode(DdDrawState* st, DWORD w, DWORD h, DWORD bpp) {
    if (w < 1 || h < 1 || w > 16384 || h > 16384)
        return DDERR_INVALIDPARAMS;
    if (bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32)
        return DDERR_INVALIDPARAMS;
    st->mode_w = (i32)w;
    st->mode_h = (i32)h;
    st->mode_bpp = (i32)bpp;
    return DD_OK;
}

void core_fill_mode(DdDrawState* st, DDSURFACEDESC2* desc) {
    if (!desc || desc->dwSize < sizeof(DDSURFACEDESC))
        return;
    const DWORD size = desc->dwSize;
    memset(desc, 0, size >= sizeof(DDSURFACEDESC2) ? sizeof(DDSURFACEDESC2)
                                                  : sizeof(DDSURFACEDESC));
    desc->dwSize = size;
    desc->dwFlags = DDSD_HEIGHT | DDSD_WIDTH | DDSD_PIXELFORMAT | DDSD_REFRESHRATE;
    desc->dwWidth = (DWORD)st->mode_w;
    desc->dwHeight = (DWORD)st->mode_h;
    desc->dwRefreshRate = 60;
    desc->ddpfPixelFormat = make_rgb_format((u32)st->mode_bpp);
}

HRESULT core_get_caps(LPDDCAPS driver, LPDDCAPS hel) {
    if (!driver && !hel)
        return DDERR_INVALIDPARAMS;
    DDCAPS full = {};
    full.dwCaps = DDCAPS_BLT | DDCAPS_BLTCOLORFILL | DDCAPS_BLTSTRETCH |
                  DDCAPS_COLORKEY | DDCAPS_COLORKEYHWASSIST;
    full.dwCaps2 = DDCAPS2_CERTIFIED | DDCAPS2_NOPAGELOCKREQUIRED;
    full.dwVidMemTotal = 64u * 1024u * 1024u;
    full.dwVidMemFree = 32u * 1024u * 1024u;
    full.dwNumFourCCCodes = 0;
    for (u32 i = 0; i < 2; i++) {
        LPDDCAPS caps = i ? hel : driver;
        if (!caps)
            continue;
        if (caps->dwSize < sizeof(DDCAPS_DX3))
            return DDERR_INVALIDPARAMS;
        const DWORD size = caps->dwSize;
        memset(caps, 0, size);
        const usize copy_bytes = size < sizeof(full) ? (usize)size : sizeof(full);
        memcpy(caps, &full, copy_bytes);
        caps->dwSize = size;
    }
    return DD_OK;
}

HRESULT core_create_surface(DdDrawState* st, DDSURFACEDESC2* desc, DdSurface** out) {
    return create_surface_common(st, desc, out);
}

HRESULT core_create_palette(DdDrawState* st, DWORD flags, LPPALETTEENTRY table,
                            LPDIRECTDRAWPALETTE* out) {
    if (!out)
        return DDERR_INVALIDPARAMS;
    *out = (LPDIRECTDRAWPALETTE) new DdPalette(st, flags, table);
    return DD_OK;
}

HRESULT core_create_clipper(DWORD flags, u32 hwnd, LPDIRECTDRAWCLIPPER* out) {
    if (!out)
        return DDERR_INVALIDPARAMS;
    *out = (LPDIRECTDRAWCLIPPER) new DdClipper(flags, hwnd);
    return DD_OK;
}

HRESULT core_get_available_vidmem(DWORD* total, DWORD* free_mem) {
    if (total)
        *total = 64u * 1024u * 1024u;
    if (free_mem)
        *free_mem = 32u * 1024u * 1024u;
    return DD_OK;
}

template <typename Cb, typename Desc>
HRESULT core_enum_modes(Cb cb, void* ctx, Desc* filter_desc) {
    if (!cb)
        return DDERR_INVALIDPARAMS;
    static const struct { DWORD w, h; } modes[] = {
        {640, 480}, {800, 600}, {1024, 768}, {1280, 1024}, {1600, 1200},
    };
    const DWORD bpps[] = {16, 32};
    for (u32 i = 0; i < ARRAY_SIZE(modes); i++) {
        for (u32 b = 0; b < ARRAY_SIZE(bpps); b++) {
            if (filter_desc && (filter_desc->dwFlags & DDSD_WIDTH) &&
                filter_desc->dwWidth != modes[i].w)
                continue;
            if (filter_desc && (filter_desc->dwFlags & DDSD_HEIGHT) &&
                filter_desc->dwHeight != modes[i].h)
                continue;
            if (filter_desc && (filter_desc->dwFlags & DDSD_PIXELFORMAT) &&
                filter_desc->ddpfPixelFormat.dwRGBBitCount &&
                filter_desc->ddpfPixelFormat.dwRGBBitCount != bpps[b])
                continue;
            Desc desc = {};
            desc.dwSize = sizeof(Desc);
            desc.dwFlags = DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
            desc.dwWidth = modes[i].w;
            desc.dwHeight = modes[i].h;
            desc.ddpfPixelFormat = make_rgb_format(bpps[b]);
            if (cb(&desc, ctx) != DDENUMRET_OK)
                return DD_OK;
        }
    }
    return DD_OK;
}

} // namespace

namespace {

constexpr HRESULT DDERR_NOAGGREGATION_NATIVE = (HRESULT)0x80040110u;

class DdDraw1;
class DdDraw4;
class DdDraw7;
class DdD3D1;
class DdD3D2;
class DdD3D3;
class DdD3D7;

// ---------------------------------------------------------------------------
// DirectDraw 1/2
// ---------------------------------------------------------------------------

class DdDraw2;

class DdDraw1 final : public IDirectDraw {
public:
    DdDrawState* state;
    u32 refs = 1;

    explicit DdDraw1(DdDrawState* st) : state(st) { state_addref(state); }
    ~DdDraw1() { state_release(state); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override;
    ULONG STDMETHODCALLTYPE AddRef() override { return ref_inc(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        u32 r = ref_dec(&refs);
        if (r == 0)
            delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE Compact() override { return DD_OK; }

    HRESULT STDMETHODCALLTYPE CreateClipper(DWORD flags, LPDIRECTDRAWCLIPPER* out,
                                             IUnknown* outer) override {
        if (outer)
            return DDERR_NOAGGREGATION_NATIVE;
        return core_create_clipper(flags, 0, out);
    }

    HRESULT STDMETHODCALLTYPE CreatePalette(DWORD flags, LPPALETTEENTRY table,
                                             LPDIRECTDRAWPALETTE* out,
                                             IUnknown* outer) override {
        if (outer)
            return DDERR_NOAGGREGATION_NATIVE;
        return core_create_palette(state, flags, table, out);
    }

    HRESULT STDMETHODCALLTYPE CreateSurface(LPDDSURFACEDESC desc, LPDIRECTDRAWSURFACE* out,
                                             IUnknown* outer) override {
        if (outer)
            return DDERR_NOAGGREGATION_NATIVE;
        if (!out)
            return DDERR_INVALIDPARAMS;
        *out = nullptr;
        DdSurface* s = nullptr;
        HRESULT hr = core_create_surface(state, (DDSURFACEDESC2*)desc, &s);
        if (SUCCEEDED(hr))
            *out = reinterpret_cast<LPDIRECTDRAWSURFACE>(s);
        return hr;
    }

    HRESULT STDMETHODCALLTYPE DuplicateSurface(LPDIRECTDRAWSURFACE src,
                                                LPDIRECTDRAWSURFACE* out) override {
        if (!src || !out)
            return DDERR_INVALIDPARAMS;
        *out = nullptr;
        DdSurface* s = reinterpret_cast<DdSurface*>(src);
        DDSURFACEDESC2 desc = {};
        desc.dwSize = sizeof(desc);
        desc.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
        desc.dwWidth = (DWORD)s->width;
        desc.dwHeight = (DWORD)s->height;
        desc.ddpfPixelFormat = s->pf;
        desc.ddsCaps.dwCaps = s->caps;
        DdSurface* copy = nullptr;
        HRESULT hr = core_create_surface(state, &desc, &copy);
        if (FAILED(hr))
            return hr;
        RECT d = {0, 0, copy->width, copy->height};
        RECT r = {0, 0, s->width, s->height};
        copy->Blt(&d, s, &r, DDBLT_WAIT, nullptr);
        *out = reinterpret_cast<LPDIRECTDRAWSURFACE>(copy);
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE EnumDisplayModes(DWORD flags, LPDDSURFACEDESC filter,
                                                LPVOID ctx,
                                                LPDDENUMMODESCALLBACK cb) override {
        (void)flags;
        return core_enum_modes(cb, ctx, filter);
    }

    HRESULT STDMETHODCALLTYPE EnumSurfaces(DWORD flags, LPDDSURFACEDESC filter,
                                            LPVOID ctx,
                                            LPDDENUMSURFACESCALLBACK cb) override {
        (void)flags;
        if (!cb)
            return DDERR_INVALIDPARAMS;
        for (u32 i = 0; i < state->surface_count; i++) {
            DdSurface* s = state->surfaces[i];
            if (filter && (filter->dwFlags & DDSD_CAPS) &&
                (s->caps & filter->ddsCaps.dwCaps) != filter->ddsCaps.dwCaps)
                continue;
            DDSURFACEDESC desc = {};
            desc.dwSize = sizeof(desc);
            desc.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
            desc.dwWidth = (DWORD)s->width;
            desc.dwHeight = (DWORD)s->height;
            desc.ddpfPixelFormat = s->pf;
            desc.ddsCaps.dwCaps = s->caps;
            s->AddRef();
            if (cb(reinterpret_cast<LPDIRECTDRAWSURFACE>(s), &desc, ctx) != DDENUMRET_OK)
                break;
        }
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE FlipToGDISurface() override {
        if (!state->gdi)
            return DDERR_NOTFOUND;
        RECT d = {0, 0, state->gdi->width, state->gdi->height};
        RECT s = {0, 0, state->gdi->width, state->gdi->height};
        state->gdi->Blt(&d, state->gdi, &s, 0, nullptr);
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetCaps(LPDDCAPS driver, LPDDCAPS hel) override {
        return core_get_caps(driver, hel);
    }

    HRESULT STDMETHODCALLTYPE GetDisplayMode(LPDDSURFACEDESC out) override {
        if (!out)
            return DDERR_INVALIDPARAMS;
        core_fill_mode(state, (DDSURFACEDESC2*)out);
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetFourCCCodes(LPDWORD count, LPDWORD codes) override {
        if (count)
            *count = 0;
        (void)codes;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetGDISurface(LPDIRECTDRAWSURFACE* out) override {
        if (!out)
            return DDERR_INVALIDPARAMS;
        if (state->gdi)
            state->gdi->AddRef();
        *out = state->gdi ? reinterpret_cast<LPDIRECTDRAWSURFACE>(state->gdi) : nullptr;
        return state->gdi ? DD_OK : DDERR_NOTFOUND;
    }

    HRESULT STDMETHODCALLTYPE GetMonitorFrequency(LPDWORD out) override {
        if (out)
            *out = 60;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetScanLine(LPDWORD out) override {
        if (out)
            *out = 0;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetVerticalBlankStatus(WINBOOL* out) override {
        if (out)
            *out = TRUE;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE Initialize(GUID* guid) override {
        (void)guid;
        return DDERR_ALREADYINITIALIZED;
    }

    HRESULT STDMETHODCALLTYPE RestoreDisplayMode() override { return DD_OK; }

    HRESULT STDMETHODCALLTYPE SetCooperativeLevel(HWND hwnd, DWORD flags) override {
        return core_set_coop(state, hwnd, flags);
    }

    HRESULT STDMETHODCALLTYPE SetDisplayMode(DWORD w, DWORD h, DWORD bpp) override {
        return core_set_mode(state, w, h, bpp);
    }

    HRESULT STDMETHODCALLTYPE WaitForVerticalBlank(DWORD flags, HANDLE event) override {
        (void)flags;
        (void)event;
        return DD_OK;
    }

};

// ---------------------------------------------------------------------------
// DirectDraw 2
// ---------------------------------------------------------------------------

class DdDraw2 final : public IDirectDraw2 {
public:
    DdDrawState* state;
    u32 refs = 1;

    explicit DdDraw2(DdDrawState* st) : state(st) { state_addref(state); }
    ~DdDraw2() { state_release(state); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override;
    ULONG STDMETHODCALLTYPE AddRef() override { return ref_inc(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        u32 r = ref_dec(&refs);
        if (r == 0)
            delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE Compact() override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE CreateClipper(DWORD flags, LPDIRECTDRAWCLIPPER* out, IUnknown* outer) override {
        if (outer) return (HRESULT)0x80040110u;
        return core_create_clipper(flags, 0, out);
    }
    HRESULT STDMETHODCALLTYPE CreatePalette(DWORD flags, LPPALETTEENTRY table, LPDIRECTDRAWPALETTE* out, IUnknown* outer) override {
        if (outer) return (HRESULT)0x80040110u;
        return core_create_palette(state, flags, table, out);
    }
    HRESULT STDMETHODCALLTYPE CreateSurface(LPDDSURFACEDESC desc, LPDIRECTDRAWSURFACE* out, IUnknown* outer) override {
        if (outer) return (HRESULT)0x80040110u;
        if (!out) return DDERR_INVALIDPARAMS;
        *out = nullptr;
        DdSurface* s = nullptr;
        HRESULT hr = core_create_surface(state, (DDSURFACEDESC2*)desc, &s);
        if (SUCCEEDED(hr)) *out = reinterpret_cast<LPDIRECTDRAWSURFACE>(s);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE DuplicateSurface(LPDIRECTDRAWSURFACE src, LPDIRECTDRAWSURFACE* out) override {
        if (!src || !out) return DDERR_INVALIDPARAMS;
        *out = nullptr;
        DdSurface* s = reinterpret_cast<DdSurface*>(src);
        DDSURFACEDESC2 desc = {};
        desc.dwSize = sizeof(desc);
        desc.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
        desc.dwWidth = (DWORD)s->width;
        desc.dwHeight = (DWORD)s->height;
        desc.ddpfPixelFormat = s->pf;
        desc.ddsCaps.dwCaps = s->caps;
        DdSurface* copy = nullptr;
        HRESULT hr = core_create_surface(state, &desc, &copy);
        if (FAILED(hr)) return hr;
        RECT d = {0, 0, copy->width, copy->height};
        RECT r = {0, 0, s->width, s->height};
        copy->Blt(&d, s, &r, 0, nullptr);
        *out = reinterpret_cast<LPDIRECTDRAWSURFACE>(copy);
        return DD_OK;
    }
    HRESULT STDMETHODCALLTYPE EnumDisplayModes(DWORD flags, LPDDSURFACEDESC filter, LPVOID ctx, LPDDENUMMODESCALLBACK cb) override {
        (void)flags;
        return core_enum_modes(cb, ctx, filter);
    }
    HRESULT STDMETHODCALLTYPE EnumSurfaces(DWORD flags, LPDDSURFACEDESC filter, LPVOID ctx, LPDDENUMSURFACESCALLBACK cb) override {
        (void)flags;
        if (!cb) return DDERR_INVALIDPARAMS;
        for (u32 i = 0; i < state->surface_count; i++) {
            DdSurface* s = state->surfaces[i];
            if (filter && (filter->dwFlags & DDSD_CAPS) &&
                (s->caps & filter->ddsCaps.dwCaps) != filter->ddsCaps.dwCaps)
                continue;
            DDSURFACEDESC desc = {};
            desc.dwSize = sizeof(desc);
            desc.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
            desc.dwWidth = (DWORD)s->width;
            desc.dwHeight = (DWORD)s->height;
            desc.ddpfPixelFormat = s->pf;
            desc.ddsCaps.dwCaps = s->caps;
            s->AddRef();
            if (cb(reinterpret_cast<LPDIRECTDRAWSURFACE>(s), &desc, ctx) != DDENUMRET_OK) break;
        }
        return DD_OK;
    }
    HRESULT STDMETHODCALLTYPE FlipToGDISurface() override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetCaps(LPDDCAPS driver, LPDDCAPS hel) override { return core_get_caps(driver, hel); }
    HRESULT STDMETHODCALLTYPE GetDisplayMode(LPDDSURFACEDESC out) override {
        if (!out) return DDERR_INVALIDPARAMS;
        core_fill_mode(state, (DDSURFACEDESC2*)out);
        return DD_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFourCCCodes(LPDWORD count, LPDWORD codes) override {
        if (count) *count = 0;
        (void)codes;
        return DD_OK;
    }
    HRESULT STDMETHODCALLTYPE GetGDISurface(LPDIRECTDRAWSURFACE* out) override {
        if (!out) return DDERR_INVALIDPARAMS;
        if (state->gdi) state->gdi->AddRef();
        *out = state->gdi ? reinterpret_cast<LPDIRECTDRAWSURFACE>(state->gdi) : nullptr;
        return state->gdi ? DD_OK : DDERR_NOTFOUND;
    }
    HRESULT STDMETHODCALLTYPE GetMonitorFrequency(LPDWORD out) override { if (out) *out = 60; return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetScanLine(LPDWORD out) override { if (out) *out = 0; return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetVerticalBlankStatus(WINBOOL* out) override { if (out) *out = TRUE; return DD_OK; }
    HRESULT STDMETHODCALLTYPE Initialize(GUID*) override { return DDERR_ALREADYINITIALIZED; }
    HRESULT STDMETHODCALLTYPE RestoreDisplayMode() override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE SetCooperativeLevel(HWND hwnd, DWORD flags) override { return core_set_coop(state, hwnd, flags); }
    HRESULT STDMETHODCALLTYPE SetDisplayMode(DWORD w, DWORD h, DWORD bpp, DWORD refresh, DWORD flags) override {
        (void)refresh;
        (void)flags;
        return core_set_mode(state, w, h, bpp);
    }
    HRESULT STDMETHODCALLTYPE WaitForVerticalBlank(DWORD, HANDLE) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE GetAvailableVidMem(LPDDSCAPS caps, LPDWORD total, LPDWORD free_mem) override {
        (void)caps;
        return core_get_available_vidmem(total, free_mem);
    }
};

// ---------------------------------------------------------------------------
// DirectDraw 4
// ---------------------------------------------------------------------------

class DdDraw4 final : public IDirectDraw4 {
public:
    DdDrawState* state;
    u32 refs = 1;

    explicit DdDraw4(DdDrawState* st) : state(st) { state_addref(state); }
    ~DdDraw4() { state_release(state); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override;
    ULONG STDMETHODCALLTYPE AddRef() override { return ref_inc(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        u32 r = ref_dec(&refs);
        if (r == 0)
            delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE Compact() override { return DD_OK; }

    HRESULT STDMETHODCALLTYPE CreateClipper(DWORD flags, LPDIRECTDRAWCLIPPER* out,
                                             IUnknown* outer) override {
        if (outer)
            return DDERR_NOAGGREGATION_NATIVE;
        return core_create_clipper(flags, 0, out);
    }

    HRESULT STDMETHODCALLTYPE CreatePalette(DWORD flags, LPPALETTEENTRY table,
                                             LPDIRECTDRAWPALETTE* out,
                                             IUnknown* outer) override {
        if (outer)
            return DDERR_NOAGGREGATION_NATIVE;
        return core_create_palette(state, flags, table, out);
    }

    HRESULT STDMETHODCALLTYPE CreateSurface(LPDDSURFACEDESC2 desc,
                                             LPDIRECTDRAWSURFACE4* out,
                                             IUnknown* outer) override {
        if (outer)
            return DDERR_NOAGGREGATION_NATIVE;
        if (!out)
            return DDERR_INVALIDPARAMS;
        *out = nullptr;
        DdSurface* s = nullptr;
        HRESULT hr = core_create_surface(state, desc, &s);
        if (SUCCEEDED(hr))
            *out = reinterpret_cast<LPDIRECTDRAWSURFACE4>(s);
        return hr;
    }

    HRESULT STDMETHODCALLTYPE DuplicateSurface(LPDIRECTDRAWSURFACE4 src,
                                                LPDIRECTDRAWSURFACE4* out) override {
        if (!src || !out)
            return DDERR_INVALIDPARAMS;
        *out = nullptr;
        DdSurface* s = reinterpret_cast<DdSurface*>(src);
        DDSURFACEDESC2 desc = {};
        desc.dwSize = sizeof(desc);
        desc.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
        desc.dwWidth = (DWORD)s->width;
        desc.dwHeight = (DWORD)s->height;
        desc.ddpfPixelFormat = s->pf;
        desc.ddsCaps.dwCaps = s->caps;
        DdSurface* copy = nullptr;
        HRESULT hr = core_create_surface(state, &desc, &copy);
        if (FAILED(hr))
            return hr;
        RECT d = {0, 0, copy->width, copy->height};
        RECT r = {0, 0, s->width, s->height};
        copy->Blt(&d, s, &r, DDBLT_WAIT, nullptr);
        *out = reinterpret_cast<LPDIRECTDRAWSURFACE4>(copy);
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE EnumDisplayModes(DWORD flags, LPDDSURFACEDESC2 filter,
                                                LPVOID ctx,
                                                LPDDENUMMODESCALLBACK2 cb) override {
        (void)flags;
        return core_enum_modes(cb, ctx, filter);
    }

    HRESULT STDMETHODCALLTYPE EnumSurfaces(DWORD flags, LPDDSURFACEDESC2 filter,
                                            LPVOID ctx,
                                            LPDDENUMSURFACESCALLBACK2 cb) override {
        (void)flags;
        if (!cb)
            return DDERR_INVALIDPARAMS;
        for (u32 i = 0; i < state->surface_count; i++) {
            DdSurface* s = state->surfaces[i];
            if (filter && (filter->dwFlags & DDSD_CAPS) &&
                (s->caps & filter->ddsCaps.dwCaps) != filter->ddsCaps.dwCaps)
                continue;
            DDSURFACEDESC2 desc = {};
            desc.dwSize = sizeof(desc);
            desc.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
            desc.dwWidth = (DWORD)s->width;
            desc.dwHeight = (DWORD)s->height;
            desc.ddpfPixelFormat = s->pf;
            desc.ddsCaps.dwCaps = s->caps;
            s->AddRef();
            if (cb(reinterpret_cast<LPDIRECTDRAWSURFACE4>(s), &desc, ctx) != DDENUMRET_OK)
                break;
        }
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE FlipToGDISurface() override { return DD_OK; }

    HRESULT STDMETHODCALLTYPE GetCaps(LPDDCAPS driver, LPDDCAPS hel) override {
        return core_get_caps(driver, hel);
    }

    HRESULT STDMETHODCALLTYPE GetDisplayMode(LPDDSURFACEDESC2 out) override {
        if (!out)
            return DDERR_INVALIDPARAMS;
        core_fill_mode(state, out);
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetFourCCCodes(LPDWORD count, LPDWORD codes) override {
        if (count)
            *count = 0;
        (void)codes;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetGDISurface(LPDIRECTDRAWSURFACE4* out) override {
        if (!out)
            return DDERR_INVALIDPARAMS;
        if (state->gdi)
            state->gdi->AddRef();
        *out = state->gdi ? reinterpret_cast<LPDIRECTDRAWSURFACE4>(state->gdi) : nullptr;
        return state->gdi ? DD_OK : DDERR_NOTFOUND;
    }

    HRESULT STDMETHODCALLTYPE GetMonitorFrequency(LPDWORD out) override {
        if (out)
            *out = 60;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetScanLine(LPDWORD out) override {
        if (out)
            *out = 0;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetVerticalBlankStatus(WINBOOL* out) override {
        if (out)
            *out = TRUE;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE Initialize(GUID* guid) override {
        (void)guid;
        return DDERR_ALREADYINITIALIZED;
    }

    HRESULT STDMETHODCALLTYPE RestoreDisplayMode() override { return DD_OK; }

    HRESULT STDMETHODCALLTYPE SetCooperativeLevel(HWND hwnd, DWORD flags) override {
        return core_set_coop(state, hwnd, flags);
    }

    HRESULT STDMETHODCALLTYPE SetDisplayMode(DWORD w, DWORD h, DWORD bpp,
                                              DWORD refresh, DWORD flags) override {
        (void)refresh;
        (void)flags;
        return core_set_mode(state, w, h, bpp);
    }

    HRESULT STDMETHODCALLTYPE WaitForVerticalBlank(DWORD flags, HANDLE event) override {
        (void)flags;
        (void)event;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetAvailableVidMem(LPDDSCAPS2 caps, LPDWORD total,
                                                  LPDWORD free_mem) override {
        (void)caps;
        return core_get_available_vidmem(total, free_mem);
    }

    HRESULT STDMETHODCALLTYPE GetSurfaceFromDC(HDC dc, LPDIRECTDRAWSURFACE4* out) override {
        (void)dc;
        if (out)
            *out = nullptr;
        return DDERR_NOTFOUND;
    }

    HRESULT STDMETHODCALLTYPE RestoreAllSurfaces() override {
        for (u32 i = 0; i < state->surface_count; i++)
            state->surfaces[i]->lost = false;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE TestCooperativeLevel() override { return DD_OK; }

    HRESULT STDMETHODCALLTYPE GetDeviceIdentifier(LPDDDEVICEIDENTIFIER out,
                                                    DWORD flags) override {
        (void)flags;
        if (out) {
            memset(out, 0, sizeof(*out));
            out->szDriver[0] = 0;
            out->szDescription[0] = 0;
        }
        return DD_OK;
    }
};

// ---------------------------------------------------------------------------
// DirectDraw 7
// ---------------------------------------------------------------------------

class DdDraw7 final : public IDirectDraw7 {
public:
    DdDrawState* state;
    u32 refs = 1;

    explicit DdDraw7(DdDrawState* st) : state(st) { state_addref(state); }
    ~DdDraw7() { state_release(state); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override;
    ULONG STDMETHODCALLTYPE AddRef() override { return ref_inc(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        u32 r = ref_dec(&refs);
        if (r == 0)
            delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE Compact() override { return DD_OK; }

    HRESULT STDMETHODCALLTYPE CreateClipper(DWORD flags, LPDIRECTDRAWCLIPPER* out,
                                             IUnknown* outer) override {
        if (outer)
            return DDERR_NOAGGREGATION_NATIVE;
        return core_create_clipper(flags, 0, out);
    }

    HRESULT STDMETHODCALLTYPE CreatePalette(DWORD flags, LPPALETTEENTRY table,
                                             LPDIRECTDRAWPALETTE* out,
                                             IUnknown* outer) override {
        if (outer)
            return DDERR_NOAGGREGATION_NATIVE;
        return core_create_palette(state, flags, table, out);
    }

    HRESULT STDMETHODCALLTYPE CreateSurface(LPDDSURFACEDESC2 desc,
                                             LPDIRECTDRAWSURFACE7* out,
                                             IUnknown* outer) override {
        if (outer)
            return DDERR_NOAGGREGATION_NATIVE;
        if (!out)
            return DDERR_INVALIDPARAMS;
        *out = nullptr;
        DdSurface* s = nullptr;
        HRESULT hr = core_create_surface(state, desc, &s);
        if (SUCCEEDED(hr))
            *out = s;
        return hr;
    }

    HRESULT STDMETHODCALLTYPE DuplicateSurface(LPDIRECTDRAWSURFACE7 src,
                                                LPDIRECTDRAWSURFACE7* out) override {
        if (!src || !out)
            return DDERR_INVALIDPARAMS;
        *out = nullptr;
        DdSurface* s = reinterpret_cast<DdSurface*>(src);
        DDSURFACEDESC2 desc = {};
        desc.dwSize = sizeof(desc);
        desc.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
        desc.dwWidth = (DWORD)s->width;
        desc.dwHeight = (DWORD)s->height;
        desc.ddpfPixelFormat = s->pf;
        desc.ddsCaps.dwCaps = s->caps;
        DdSurface* copy = nullptr;
        HRESULT hr = core_create_surface(state, &desc, &copy);
        if (FAILED(hr))
            return hr;
        RECT d = {0, 0, copy->width, copy->height};
        RECT r = {0, 0, s->width, s->height};
        copy->Blt(&d, s, &r, DDBLT_WAIT, nullptr);
        *out = copy;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE EnumDisplayModes(DWORD flags, LPDDSURFACEDESC2 filter,
                                                LPVOID ctx,
                                                LPDDENUMMODESCALLBACK2 cb) override {
        (void)flags;
        return core_enum_modes(cb, ctx, filter);
    }

    HRESULT STDMETHODCALLTYPE EnumSurfaces(DWORD flags, LPDDSURFACEDESC2 filter,
                                            LPVOID ctx,
                                            LPDDENUMSURFACESCALLBACK7 cb) override {
        (void)flags;
        if (!cb)
            return DDERR_INVALIDPARAMS;
        for (u32 i = 0; i < state->surface_count; i++) {
            DdSurface* s = state->surfaces[i];
            if (filter && (filter->dwFlags & DDSD_CAPS) &&
                (s->caps & filter->ddsCaps.dwCaps) != filter->ddsCaps.dwCaps)
                continue;
            DDSURFACEDESC2 desc = {};
            desc.dwSize = sizeof(desc);
            desc.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
            desc.dwWidth = (DWORD)s->width;
            desc.dwHeight = (DWORD)s->height;
            desc.ddpfPixelFormat = s->pf;
            desc.ddsCaps.dwCaps = s->caps;
            s->AddRef();
            if (cb(s, &desc, ctx) != DDENUMRET_OK)
                break;
        }
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE FlipToGDISurface() override {
        if (!state->gdi)
            return DDERR_NOTFOUND;
        RECT d = {0, 0, state->gdi->width, state->gdi->height};
        RECT s = {0, 0, state->gdi->width, state->gdi->height};
        state->gdi->Blt(&d, state->gdi, &s, 0, nullptr);
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetCaps(LPDDCAPS driver, LPDDCAPS hel) override {
        return core_get_caps(driver, hel);
    }

    HRESULT STDMETHODCALLTYPE GetDisplayMode(LPDDSURFACEDESC2 out) override {
        if (!out)
            return DDERR_INVALIDPARAMS;
        core_fill_mode(state, out);
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetFourCCCodes(LPDWORD count, LPDWORD codes) override {
        if (count)
            *count = 0;
        (void)codes;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetGDISurface(LPDIRECTDRAWSURFACE7* out) override {
        if (!out)
            return DDERR_INVALIDPARAMS;
        if (state->gdi)
            state->gdi->AddRef();
        *out = state->gdi;
        return state->gdi ? DD_OK : DDERR_NOTFOUND;
    }

    HRESULT STDMETHODCALLTYPE GetMonitorFrequency(LPDWORD out) override {
        if (out)
            *out = 60;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetScanLine(LPDWORD out) override {
        if (out)
            *out = 0;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetVerticalBlankStatus(WINBOOL* out) override {
        if (out)
            *out = TRUE;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE Initialize(GUID* guid) override {
        (void)guid;
        return DDERR_ALREADYINITIALIZED;
    }

    HRESULT STDMETHODCALLTYPE RestoreDisplayMode() override { return DD_OK; }

    HRESULT STDMETHODCALLTYPE SetCooperativeLevel(HWND hwnd, DWORD flags) override {
        return core_set_coop(state, hwnd, flags);
    }

    HRESULT STDMETHODCALLTYPE SetDisplayMode(DWORD w, DWORD h, DWORD bpp,
                                              DWORD refresh, DWORD flags) override {
        (void)refresh;
        (void)flags;
        return core_set_mode(state, w, h, bpp);
    }

    HRESULT STDMETHODCALLTYPE WaitForVerticalBlank(DWORD flags, HANDLE event) override {
        (void)flags;
        (void)event;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE GetAvailableVidMem(LPDDSCAPS2 caps, LPDWORD total,
                                                  LPDWORD free_mem) override {
        (void)caps;
        return core_get_available_vidmem(total, free_mem);
    }

    HRESULT STDMETHODCALLTYPE GetSurfaceFromDC(HDC dc, LPDIRECTDRAWSURFACE7* out) override {
        (void)dc;
        if (out)
            *out = nullptr;
        return DDERR_NOTFOUND;
    }

    HRESULT STDMETHODCALLTYPE RestoreAllSurfaces() override {
        for (u32 i = 0; i < state->surface_count; i++)
            state->surfaces[i]->lost = false;
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE TestCooperativeLevel() override { return DD_OK; }

    HRESULT STDMETHODCALLTYPE GetDeviceIdentifier(LPDDDEVICEIDENTIFIER2 out,
                                                    DWORD flags) override {
        (void)flags;
        if (out) {
            memset(out, 0, sizeof(*out));
            out->szDriver[0] = 0;
            out->szDescription[0] = 0;
        }
        return DD_OK;
    }

    HRESULT STDMETHODCALLTYPE StartModeTest(LPSIZE, DWORD, DWORD) override { return DD_OK; }
    HRESULT STDMETHODCALLTYPE EvaluateMode(DWORD, DWORD* timeout) override {
        if (timeout)
            *timeout = 0;
        return DD_OK;
    }
};

// ---------------------------------------------------------------------------
// Direct3D 3/5/6/7 entry objects
// ---------------------------------------------------------------------------

class DdD3D1 final : public IDirect3D {
public:
    DdDrawState* state;
    u32 refs = 1;
    explicit DdD3D1(DdDrawState* st) : state(st) { state_addref(state); }
    ~DdD3D1() { state_release(state); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (same_iid(riid, IID_IUnknown) || same_iid(riid, IID_IDirect3D)) {
            AddRef();
            *out = this;
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ref_inc(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        u32 r = ref_dec(&refs);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Initialize(REFIID) override { return DDERR_ALREADYINITIALIZED; }
    HRESULT STDMETHODCALLTYPE EnumDevices(LPD3DENUMDEVICESCALLBACK, void*) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE CreateLight(LPDIRECT3DLIGHT*, IUnknown*) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE CreateMaterial(LPDIRECT3DMATERIAL*, IUnknown*) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE CreateViewport(LPDIRECT3DVIEWPORT*, IUnknown*) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE FindDevice(LPD3DFINDDEVICESEARCH, LPD3DFINDDEVICERESULT) override { return DDERR_UNSUPPORTED; }
};

class DdD3D2 final : public IDirect3D2 {
public:
    DdDrawState* state;
    u32 refs = 1;
    explicit DdD3D2(DdDrawState* st) : state(st) { state_addref(state); }
    ~DdD3D2() { state_release(state); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override;
    ULONG STDMETHODCALLTYPE AddRef() override { return ref_inc(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        u32 r = ref_dec(&refs);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE EnumDevices(LPD3DENUMDEVICESCALLBACK, void*) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE CreateLight(LPDIRECT3DLIGHT*, IUnknown*) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE CreateMaterial(LPDIRECT3DMATERIAL2*, IUnknown*) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE CreateViewport(LPDIRECT3DVIEWPORT2*, IUnknown*) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE FindDevice(LPD3DFINDDEVICESEARCH, LPD3DFINDDEVICERESULT) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE CreateDevice(REFCLSID, LPDIRECTDRAWSURFACE, LPDIRECT3DDEVICE2*) override { return DDERR_UNSUPPORTED; }
};

class DdD3D3 final : public IDirect3D3 {
public:
    DdDrawState* state;
    u32 refs = 1;
    explicit DdD3D3(DdDrawState* st) : state(st) { state_addref(state); }
    ~DdD3D3() { state_release(state); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override;
    ULONG STDMETHODCALLTYPE AddRef() override { return ref_inc(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        u32 r = ref_dec(&refs);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE EnumDevices(LPD3DENUMDEVICESCALLBACK, void*) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE CreateLight(LPDIRECT3DLIGHT*, IUnknown*) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE CreateMaterial(LPDIRECT3DMATERIAL3*, IUnknown*) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE CreateViewport(LPDIRECT3DVIEWPORT3*, IUnknown*) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE FindDevice(LPD3DFINDDEVICESEARCH, LPD3DFINDDEVICERESULT) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE CreateDevice(REFCLSID, LPDIRECTDRAWSURFACE4, LPDIRECT3DDEVICE3*, IUnknown*) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE CreateVertexBuffer(D3DVERTEXBUFFERDESC*, LPDIRECT3DVERTEXBUFFER*, DWORD, IUnknown*) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumZBufferFormats(REFCLSID, LPD3DENUMPIXELFORMATSCALLBACK, void*) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EvictManagedTextures() override { return DD_OK; }
};

class DdD3D7 final : public IDirect3D7 {
public:
    DdDrawState* state;
    u32 refs = 1;
    explicit DdD3D7(DdDrawState* st) : state(st) { state_addref(state); }
    ~DdD3D7() { state_release(state); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (same_iid(riid, IID_IUnknown) || same_iid(riid, IID_IDirect3D7)) {
            AddRef();
            *out = this;
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ref_inc(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        u32 r = ref_dec(&refs);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE EnumDevices(LPD3DENUMDEVICESCALLBACK7, void*) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE CreateDevice(REFCLSID, IDirectDrawSurface7* surface,
                                            IDirect3DDevice7** out) override {
        if (!out)
            return DDERR_INVALIDPARAMS;
        // D7VK only forwards IDirect3DDevice7::Load to this object.
        *out = static_cast<IDirect3DDevice7*>(new DdDevice7(state, surface));
        return *out ? DD_OK : DDERR_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE CreateVertexBuffer(D3DVERTEXBUFFERDESC*, LPDIRECT3DVERTEXBUFFER7*, DWORD) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumZBufferFormats(REFCLSID, LPD3DENUMPIXELFORMATSCALLBACK, void*) override { return DDERR_UNSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EvictManagedTextures() override { return DD_OK; }
};

} // namespace

// QueryInterface bodies are out of line so every target interface is complete.

HRESULT STDMETHODCALLTYPE DdSurface::GetDDInterface(LPVOID* out) {
    if (!out)
        return DDERR_INVALIDPARAMS;
    *out = nullptr;
    if (!state)
        return DDERR_INVALIDOBJECT;
    DdDraw7* dd = new DdDraw7(state);
    if (!dd)
        return DDERR_OUTOFMEMORY;
    *out = static_cast<IDirectDraw7*>(dd);
    return DD_OK;
}

HRESULT STDMETHODCALLTYPE DdDraw1::QueryInterface(REFIID riid, void** out) {
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (same_iid(riid, IID_IUnknown) || same_iid(riid, IID_IDirectDraw)) {
        AddRef();
        *out = static_cast<IDirectDraw*>(this);
        return S_OK;
    }
    if (same_iid(riid, IID_IDirectDraw2)) {
        *out = static_cast<IDirectDraw2*>(new DdDraw2(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirectDraw4)) {
        *out = static_cast<IDirectDraw4*>(new DdDraw4(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirectDraw7)) {
        *out = static_cast<IDirectDraw7*>(new DdDraw7(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirect3D)) {
        *out = static_cast<IDirect3D*>(new DdD3D1(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirect3D2)) {
        *out = static_cast<IDirect3D2*>(new DdD3D2(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirect3D3)) {
        *out = static_cast<IDirect3D3*>(new DdD3D3(state));
        return S_OK;
    }
    return E_NOINTERFACE;
}

HRESULT STDMETHODCALLTYPE DdDraw2::QueryInterface(REFIID riid, void** out) {
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (same_iid(riid, IID_IUnknown) || same_iid(riid, IID_IDirectDraw2)) {
        AddRef();
        *out = static_cast<IDirectDraw2*>(this);
        return S_OK;
    }
    if (same_iid(riid, IID_IDirectDraw)) {
        *out = static_cast<IDirectDraw*>(new DdDraw1(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirectDraw4)) {
        *out = static_cast<IDirectDraw4*>(new DdDraw4(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirectDraw7)) {
        *out = static_cast<IDirectDraw7*>(new DdDraw7(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirect3D)) {
        *out = static_cast<IDirect3D*>(new DdD3D1(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirect3D2)) {
        *out = static_cast<IDirect3D2*>(new DdD3D2(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirect3D3)) {
        *out = static_cast<IDirect3D3*>(new DdD3D3(state));
        return S_OK;
    }
    return E_NOINTERFACE;
}

HRESULT STDMETHODCALLTYPE DdDraw4::QueryInterface(REFIID riid, void** out) {
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (same_iid(riid, IID_IUnknown) || same_iid(riid, IID_IDirectDraw4)) {
        AddRef();
        *out = static_cast<IDirectDraw4*>(this);
        return S_OK;
    }
    if (same_iid(riid, IID_IDirectDraw)) {
        *out = static_cast<IDirectDraw*>(new DdDraw1(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirectDraw2)) {
        *out = static_cast<IDirectDraw2*>(new DdDraw2(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirectDraw7)) {
        *out = static_cast<IDirectDraw7*>(new DdDraw7(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirect3D)) {
        *out = static_cast<IDirect3D*>(new DdD3D1(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirect3D2)) {
        *out = static_cast<IDirect3D2*>(new DdD3D2(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirect3D3)) {
        *out = static_cast<IDirect3D3*>(new DdD3D3(state));
        return S_OK;
    }
    return E_NOINTERFACE;
}

HRESULT STDMETHODCALLTYPE DdDraw7::QueryInterface(REFIID riid, void** out) {
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (same_iid(riid, IID_IUnknown) || same_iid(riid, IID_IDirectDraw7)) {
        AddRef();
        *out = static_cast<IDirectDraw7*>(this);
        return S_OK;
    }
    if (same_iid(riid, IID_IDirectDraw)) {
        *out = static_cast<IDirectDraw*>(new DdDraw1(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirectDraw2)) {
        *out = static_cast<IDirectDraw2*>(new DdDraw2(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirectDraw4)) {
        *out = static_cast<IDirectDraw4*>(new DdDraw4(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirect3D)) {
        *out = static_cast<IDirect3D*>(new DdD3D1(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirect3D2)) {
        *out = static_cast<IDirect3D2*>(new DdD3D2(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirect3D3)) {
        *out = static_cast<IDirect3D3*>(new DdD3D3(state));
        return S_OK;
    }
    if (same_iid(riid, IID_IDirect3D7)) {
        *out = static_cast<IDirect3D7*>(new DdD3D7(state));
        return S_OK;
    }
    return E_NOINTERFACE;
}

HRESULT STDMETHODCALLTYPE DdD3D2::QueryInterface(REFIID riid, void** out) {
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (same_iid(riid, IID_IUnknown) || same_iid(riid, IID_IDirect3D2)) {
        AddRef();
        *out = static_cast<IDirect3D2*>(this);
        return S_OK;
    }
    if (same_iid(riid, IID_IDirect3D3)) {
        *out = static_cast<IDirect3D3*>(new DdD3D3(state));
        return S_OK;
    }
    return E_NOINTERFACE;
}

HRESULT STDMETHODCALLTYPE DdD3D3::QueryInterface(REFIID riid, void** out) {
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (same_iid(riid, IID_IUnknown) || same_iid(riid, IID_IDirect3D3)) {
        AddRef();
        *out = static_cast<IDirect3D3*>(this);
        return S_OK;
    }
    if (same_iid(riid, IID_IDirect3D7)) {
        *out = static_cast<IDirect3D7*>(new DdD3D7(state));
        return S_OK;
    }
    return E_NOINTERFACE;
}

// ---------------------------------------------------------------------------
// Exported DirectDraw entry points
// ---------------------------------------------------------------------------

namespace {

extern "C" HRESULT MEW4GAPI dd_native_create(GUID* guid, void** out, IUnknown* outer) {
    if (!out)
        return DDERR_INVALIDPARAMS;
    if (outer)
        return DDERR_NOAGGREGATION_NATIVE;
    (void)guid;
    DdDrawState* state = state_new();
    if (!state)
        return DDERR_OUTOFMEMORY;
    *out = static_cast<IDirectDraw*>(new DdDraw1(state));
    return DD_OK;
}

extern "C" HRESULT MEW4GAPI dd_native_create_ex(GUID* guid, void** out, REFIID riid,
                                                 IUnknown* outer) {
    if (!out)
        return DDERR_INVALIDPARAMS;
    if (outer)
        return DDERR_NOAGGREGATION_NATIVE;
    if (!same_iid(riid, IID_IDirectDraw7))
        return DDERR_INVALIDPARAMS;
    (void)guid;
    DdDrawState* state = state_new();
    if (!state)
        return DDERR_OUTOFMEMORY;
    *out = static_cast<IDirectDraw7*>(new DdDraw7(state));
    return DD_OK;
}

extern "C" HRESULT MEW4GAPI dd_native_clipper(DWORD flags, LPDIRECTDRAWCLIPPER* out,
                                               IUnknown* outer) {
    if (outer)
        return DDERR_NOAGGREGATION_NATIVE;
    return core_create_clipper(flags, 0, out);
}

extern "C" HRESULT MEW4GAPI dd_native_enumerate_a(LPDDENUMCALLBACKA cb, void* ctx) {
    if (!cb)
        return DDERR_INVALIDPARAMS;
    char driver[] = "mew4g DirectDraw";
    char desc[] = "mew4g";
    cb(nullptr, driver, desc, ctx);
    return DD_OK;
}

extern "C" HRESULT MEW4GAPI dd_native_enumerate_ex_a(LPDDENUMCALLBACKEXA cb, void* ctx,
                                                       DWORD flags) {
    (void)flags;
    if (!cb)
        return DDERR_INVALIDPARAMS;
    char driver[] = "mew4g DirectDraw";
    char desc[] = "mew4g";
    cb(nullptr, driver, desc, ctx, nullptr);
    return DD_OK;
}

extern "C" HRESULT MEW4GAPI dd_native_enumerate_w(LPDDENUMCALLBACKW cb, void* ctx) {
    if (!cb)
        return DDERR_INVALIDPARAMS;
    WCHAR driver[] = {'m','e','w','4','g',' ','D','i','r','e','c','t','D','r','a','w',0};
    WCHAR desc[] = {'m','e','w','4','g',0};
    cb(nullptr, driver, desc, ctx);
    return DD_OK;
}

extern "C" HRESULT MEW4GAPI dd_native_enumerate_ex_w(LPDDENUMCALLBACKEXW cb, void* ctx,
                                                       DWORD flags) {
    (void)flags;
    if (!cb)
        return DDERR_INVALIDPARAMS;
    WCHAR driver[] = {'m','e','w','4','g',' ','D','i','r','e','c','t','D','r','a','w',0};
    WCHAR desc[] = {'m','e','w','4','g',0};
    cb(nullptr, driver, desc, ctx, nullptr);
    return DD_OK;
}

extern "C" HRESULT MEW4GAPI dd_native_thread_lock(void) { return DD_OK; }
extern "C" HRESULT MEW4GAPI dd_native_thread_unlock(void) { return DD_OK; }
extern "C" HRESULT MEW4GAPI dd_native_can_unload(void) { return S_FALSE; }

const ModuleExport g_ddraw_native_exports[] = {
    {"DirectDrawCreate", 9, (void*)&dd_native_create, nullptr},
    {"DirectDrawCreateEx", 11, (void*)&dd_native_create_ex, nullptr},
    {"DirectDrawCreateClipper", 10, (void*)&dd_native_clipper, nullptr},
    {"DirectDrawEnumerateA", 3, (void*)&dd_native_enumerate_a, nullptr},
    {"DirectDrawEnumerateW", 4, (void*)&dd_native_enumerate_w, nullptr},
    {"DirectDrawEnumerateExA", 5, (void*)&dd_native_enumerate_ex_a, nullptr},
    {"DirectDrawEnumerateExW", 6, (void*)&dd_native_enumerate_ex_w, nullptr},
    {"DllCanUnloadNow", 18, (void*)&dd_native_can_unload, nullptr},
};

} // namespace

extern "C" void ddraw_native_init(void) {
    module_register_builtin("ddraw_.dll", g_ddraw_native_exports,
                            (u32)(sizeof(g_ddraw_native_exports) /
                                  sizeof(g_ddraw_native_exports[0])),
                            1, nullptr);
}
