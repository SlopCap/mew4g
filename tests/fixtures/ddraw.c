#include <windows.h>
#include <ddraw.h>
#include <d3d.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static void num(DWORD v) {
    char buf[16];
    int i = 0;
    if (!v)
        buf[i++] = '0';
    while (v) {
        buf[i++] = (char)('0' + v % 10);
        v /= 10;
    }
    while (i) {
        DWORD written = 0;
        char c = buf[--i];
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), &c, 1, &written, 0);
    }
}

static void fail(const char* where, HRESULT hr) {
    out("ddraw: ");
    out(where);
    out(" failed hr=");
    num((DWORD)hr);
    out("\n");
    ExitProcess(1);
}

static void require(HRESULT hr, const char* where) {
    if (FAILED(hr))
        fail(where, hr);
}

static void fill_desc(DDSURFACEDESC2* d, DWORD caps, DWORD w, DWORD h) {
    d->dwSize = sizeof(*d);
    d->dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
    d->dwWidth = w;
    d->dwHeight = h;
    d->ddsCaps.dwCaps = caps;
    d->ddpfPixelFormat.dwSize = sizeof(DDPIXELFORMAT);
    d->ddpfPixelFormat.dwFlags = DDPF_RGB;
    d->ddpfPixelFormat.dwRGBBitCount = 32;
    d->ddpfPixelFormat.dwRBitMask = 0x00ff0000;
    d->ddpfPixelFormat.dwGBitMask = 0x0000ff00;
    d->ddpfPixelFormat.dwBBitMask = 0x000000ff;
}

static IDirectDraw7* create_ddraw(void) {
    IDirectDraw7* dd = 0;
    HRESULT hr = DirectDrawCreateEx(0, (void**)&dd, &IID_IDirectDraw7, 0);
    require(hr, "DirectDrawCreateEx");
    if (!dd) {
        out("ddraw: DirectDrawCreateEx returned no object\n");
        ExitProcess(1);
    }
    hr = IDirectDraw7_SetCooperativeLevel(dd, GetDesktopWindow(), DDSCL_NORMAL);
    require(hr, "SetCooperativeLevel");
    return dd;
}

static void test_surfaces(void) {
    IDirectDraw7* dd = create_ddraw();

    DDSURFACEDESC2 desc;
    fill_desc(&desc, DDSCAPS_OFFSCREENPLAIN, 64, 64);
    IDirectDrawSurface7* s = 0;
    HRESULT hr = IDirectDraw7_CreateSurface(dd, &desc, &s, 0);
    require(hr, "CreateSurface offscreen");
    if (!s) {
        out("ddraw: CreateSurface returned no surface\n");
        ExitProcess(1);
    }

    DDSURFACEDESC2 lock = {0};
    lock.dwSize = sizeof(lock);
    hr = IDirectDrawSurface7_Lock(s, 0, &lock, DDLOCK_WAIT, 0);
    require(hr, "Lock offscreen");
    if (!lock.lpSurface || lock.lPitch != 256) {
        out("ddraw: offscreen lock pitch=");
        num((DWORD)lock.lPitch);
        out(" pixels=");
        num((DWORD)(ULONG_PTR)lock.lpSurface);
        out("\n");
        ExitProcess(1);
    }
    *(DWORD*)lock.lpSurface = 0x00ff00ff;
    IDirectDrawSurface7_Unlock(s, 0);

    // GDI draws into a DIB section, and ReleaseDC() copies it back into the
    // DirectDraw surface. A second GetDC() must observe the same pixel.
    HDC dc = 0;
    hr = IDirectDrawSurface7_GetDC(s, &dc);
    require(hr, "GetDC");
    if (!dc) {
        out("ddraw: GetDC returned no DC\n");
        ExitProcess(1);
    }

    HDC duplicate = 0;
    hr = IDirectDrawSurface7_GetDC(s, &duplicate);
    if (hr != DDERR_DCALREADYCREATED) {
        out("ddraw: second GetDC hr=");
        num((DWORD)hr);
        out("\n");
        ExitProcess(1);
    }

    const COLORREF drawn = RGB(0x44, 0x55, 0x66);
    if (SetPixel(dc, 5, 7, drawn) == CLR_INVALID) {
        out("ddraw: SetPixel failed\n");
        ExitProcess(1);
    }
    hr = IDirectDrawSurface7_ReleaseDC(s, dc);
    require(hr, "ReleaseDC");

    // Check the raw 32-bit surface word, not just the decoded GetPixel value.
    DDSURFACEDESC2 raw_desc = {0};
    raw_desc.dwSize = sizeof(raw_desc);
    hr = IDirectDrawSurface7_Lock(s, 0, &raw_desc, DDLOCK_WAIT, 0);
    require(hr, "Lock after ReleaseDC");
    const DWORD raw = *(DWORD*)((BYTE*)raw_desc.lpSurface + 7 * raw_desc.lPitch + 5 * 4);
    IDirectDrawSurface7_Unlock(s, 0);
    // COLORREF is 0x00BBGGRR; the 32-bit surface stores 0x00RRGGBB.
    const DWORD expected_raw = ((DWORD)GetRValue(drawn) << 16) |
                               ((DWORD)GetGValue(drawn) << 8) |
                               (DWORD)GetBValue(drawn);
    if (raw != expected_raw) {
        out("ddraw: 32-bit raw surface word did not round-trip\n");
        ExitProcess(1);
    }

    dc = 0;
    hr = IDirectDrawSurface7_GetDC(s, &dc);
    require(hr, "GetDC after ReleaseDC");
    if (!dc || GetPixel(dc, 5, 7) != drawn) {
        out("ddraw: GDI pixel did not round-trip\n");
        ExitProcess(1);
    }
    hr = IDirectDrawSurface7_ReleaseDC(s, dc);
    require(hr, "ReleaseDC after verification");
    IDirectDrawSurface7_Release(s);

    PALETTEENTRY table[256] = {{0}};
    IDirectDrawPalette* palette = 0;
    hr = IDirectDraw7_CreatePalette(dd, DDPCAPS_8BIT | DDPCAPS_ALLOW256, table,
                                    &palette, 0);
    require(hr, "CreatePalette");
    if (palette)
        IDirectDrawPalette_Release(palette);

    IDirectDrawClipper* clipper = 0;
    hr = IDirectDraw7_CreateClipper(dd, 0, &clipper, 0);
    require(hr, "CreateClipper");
    if (clipper) {
        (void)IDirectDrawClipper_SetHWnd(clipper, 0, GetDesktopWindow());
        IDirectDrawClipper_Release(clipper);
    }

    fill_desc(&desc, DDSCAPS_PRIMARYSURFACE | DDSCAPS_COMPLEX |
                         DDSCAPS_FLIP | DDSCAPS_3DDEVICE, 64, 64);
    desc.dwFlags |= DDSD_BACKBUFFERCOUNT;
    desc.dwBackBufferCount = 1;
    IDirectDrawSurface7* primary = 0;
    hr = IDirectDraw7_CreateSurface(dd, &desc, &primary, 0);
    require(hr, "CreateSurface primary");
    if (!primary) {
        out("ddraw: CreateSurface primary returned no surface\n");
        ExitProcess(1);
    }

    DDSCAPS2 caps = {0};
    caps.dwCaps = DDSCAPS_BACKBUFFER;
    IDirectDrawSurface7* back = 0;
    hr = IDirectDrawSurface7_GetAttachedSurface(primary, &caps, &back);
    require(hr, "GetAttachedSurface");
    if (!back) {
        out("ddraw: GetAttachedSurface returned no surface\n");
        ExitProcess(1);
    }

    DDSURFACEDESC2 back_lock = {0};
    back_lock.dwSize = sizeof(back_lock);
    hr = IDirectDrawSurface7_Lock(back, 0, &back_lock, DDLOCK_WAIT, 0);
    require(hr, "Lock back buffer");
    if (back_lock.lpSurface)
        *(DWORD*)back_lock.lpSurface = 0x0000ff00;
    IDirectDrawSurface7_Unlock(back, 0);
    hr = IDirectDrawSurface7_Flip(primary, 0, 0);
    require(hr, "Flip");
    IDirectDrawSurface7_Release(back);
    IDirectDrawSurface7_Release(primary);

    // Exercise the surface table after primary/back-buffer setup: a game may
    // create and drop more than the 256 tracked slots over its lifetime.
    for (DWORD i = 0; i < 300; i++) {
        fill_desc(&desc, DDSCAPS_OFFSCREENPLAIN, 8, 8);
        IDirectDrawSurface7* loop = 0;
        hr = IDirectDraw7_CreateSurface(dd, &desc, &loop, 0);
        require(hr, "CreateSurface loop");
        if (!loop) {
            out("ddraw: CreateSurface loop returned no surface\n");
            ExitProcess(1);
        }
        IDirectDrawSurface7_Release(loop);
    }

    IDirectDraw7_Release(dd);
}

static void test_dc_16bit(void) {
    IDirectDraw7* dd = create_ddraw();

    DDSURFACEDESC2 desc;
    fill_desc(&desc, DDSCAPS_OFFSCREENPLAIN, 64, 64);
    desc.ddpfPixelFormat.dwRGBBitCount = 16;
    desc.ddpfPixelFormat.dwRBitMask = 0xf800;
    desc.ddpfPixelFormat.dwGBitMask = 0x07e0;
    desc.ddpfPixelFormat.dwBBitMask = 0x001f;

    IDirectDrawSurface7* s = 0;
    HRESULT hr = IDirectDraw7_CreateSurface(dd, &desc, &s, 0);
    require(hr, "CreateSurface 16-bit");
    if (!s) {
        out("ddraw: 16-bit CreateSurface returned no surface\n");
        ExitProcess(1);
    }

    HDC dc = 0;
    hr = IDirectDrawSurface7_GetDC(s, &dc);
    require(hr, "GetDC 16-bit");
    if (!dc) {
        out("ddraw: 16-bit GetDC returned no DC\n");
        ExitProcess(1);
    }

    if (SetPixel(dc, 9, 11, RGB(0x44, 0x55, 0x66)) == CLR_INVALID) {
        out("ddraw: 16-bit SetPixel failed\n");
        ExitProcess(1);
    }
    const COLORREF quantized = GetPixel(dc, 9, 11);
    if (quantized == CLR_INVALID || quantized == 0) {
        out("ddraw: 16-bit GetPixel failed\n");
        ExitProcess(1);
    }

    hr = IDirectDrawSurface7_ReleaseDC(s, dc);
    require(hr, "ReleaseDC 16-bit");

    // ReleaseDC() copies the DIB back into the surface. Check the raw 5-6-5
    // word, not just the decoded GetPixel() value.
    DDSURFACEDESC2 raw_desc = {0};
    raw_desc.dwSize = sizeof(raw_desc);
    hr = IDirectDrawSurface7_Lock(s, 0, &raw_desc, DDLOCK_WAIT, 0);
    require(hr, "Lock 16-bit after ReleaseDC");
    WORD raw = *(WORD*)((BYTE*)raw_desc.lpSurface + 11 * raw_desc.lPitch + 9 * 2);
    IDirectDrawSurface7_Unlock(s, 0);
    const DWORD expected_raw = ((0x44u * 31 + 127) / 255) << 11 |
                               ((0x55u * 63 + 127) / 255) << 5 |
                               ((0x66u * 31 + 127) / 255);
    if (raw != (WORD)expected_raw) {
        out("ddraw: 16-bit raw 5-6-5 word did not round-trip\n");
        ExitProcess(1);
    }

    dc = 0;
    hr = IDirectDrawSurface7_GetDC(s, &dc);
    require(hr, "GetDC 16-bit after ReleaseDC");
    if (!dc || GetPixel(dc, 9, 11) != quantized) {
        out("ddraw: 16-bit GDI pixel did not round-trip\n");
        ExitProcess(1);
    }
    hr = IDirectDrawSurface7_ReleaseDC(s, dc);
    require(hr, "ReleaseDC 16-bit after verification");
    IDirectDrawSurface7_Release(s);
    IDirectDraw7_Release(dd);
}

static void test_dc_16bit_555(void) {
    IDirectDraw7* dd = create_ddraw();

    DDSURFACEDESC2 desc;
    fill_desc(&desc, DDSCAPS_OFFSCREENPLAIN, 64, 64);
    desc.ddpfPixelFormat.dwRGBBitCount = 16;
    desc.ddpfPixelFormat.dwRBitMask = 0x7c00;
    desc.ddpfPixelFormat.dwGBitMask = 0x03e0;
    desc.ddpfPixelFormat.dwBBitMask = 0x001f;

    IDirectDrawSurface7* s = 0;
    HRESULT hr = IDirectDraw7_CreateSurface(dd, &desc, &s, 0);
    require(hr, "CreateSurface 16-bit 5-5-5");
    if (!s) {
        out("ddraw: 16-bit 5-5-5 CreateSurface returned no surface\n");
        ExitProcess(1);
    }

    HDC dc = 0;
    hr = IDirectDrawSurface7_GetDC(s, &dc);
    require(hr, "GetDC 16-bit 5-5-5");
    if (!dc) {
        out("ddraw: 16-bit 5-5-5 GetDC returned no DC\n");
        ExitProcess(1);
    }

    if (SetPixel(dc, 9, 11, RGB(0x44, 0x55, 0x66)) == CLR_INVALID) {
        out("ddraw: 16-bit 5-5-5 SetPixel failed\n");
        ExitProcess(1);
    }
    const COLORREF quantized = GetPixel(dc, 9, 11);
    if (quantized == CLR_INVALID) {
        out("ddraw: 16-bit 5-5-5 GetPixel failed\n");
        ExitProcess(1);
    }

    hr = IDirectDrawSurface7_ReleaseDC(s, dc);
    require(hr, "ReleaseDC 16-bit 5-5-5");

    DDSURFACEDESC2 raw_desc = {0};
    raw_desc.dwSize = sizeof(raw_desc);
    hr = IDirectDrawSurface7_Lock(s, 0, &raw_desc, DDLOCK_WAIT, 0);
    require(hr, "Lock 16-bit 5-5-5 after ReleaseDC");
    WORD raw = *(WORD*)((BYTE*)raw_desc.lpSurface + 11 * raw_desc.lPitch + 9 * 2);
    IDirectDrawSurface7_Unlock(s, 0);
    const DWORD expected_raw = ((0x44u * 31 + 127) / 255) << 10 |
                               ((0x55u * 31 + 127) / 255) << 5 |
                               ((0x66u * 31 + 127) / 255);
    if (raw != (WORD)expected_raw) {
        out("ddraw: 16-bit 5-5-5 raw word did not round-trip\n");
        ExitProcess(1);
    }

    dc = 0;
    hr = IDirectDrawSurface7_GetDC(s, &dc);
    require(hr, "GetDC 16-bit 5-5-5 after ReleaseDC");
    if (!dc || GetPixel(dc, 9, 11) != quantized) {
        out("ddraw: 16-bit 5-5-5 GDI pixel did not round-trip\n");
        ExitProcess(1);
    }
    hr = IDirectDrawSurface7_ReleaseDC(s, dc);
    require(hr, "ReleaseDC 16-bit 5-5-5 after verification");
    IDirectDrawSurface7_Release(s);
    IDirectDraw7_Release(dd);
}

static void test_dc_8bit(void) {
    IDirectDraw7* dd = create_ddraw();

    PALETTEENTRY table[256] = {0};
    table[1].peRed = 0xff;
    table[2].peGreen = 0xff;
    IDirectDrawPalette* palette = 0;
    HRESULT hr = IDirectDraw7_CreatePalette(
        dd, DDPCAPS_8BIT | DDPCAPS_ALLOW256, table, &palette, 0);
    require(hr, "CreatePalette 8-bit");
    if (!palette) {
        out("ddraw: 8-bit CreatePalette returned no palette\n");
        ExitProcess(1);
    }

    DDSURFACEDESC2 desc;
    fill_desc(&desc, DDSCAPS_OFFSCREENPLAIN, 64, 64);
    desc.ddpfPixelFormat.dwFlags = DDPF_RGB | DDPF_PALETTEINDEXED8;
    desc.ddpfPixelFormat.dwRGBBitCount = 8;

    IDirectDrawSurface7* s = 0;
    hr = IDirectDraw7_CreateSurface(dd, &desc, &s, 0);
    require(hr, "CreateSurface 8-bit");
    if (!s) {
        out("ddraw: 8-bit CreateSurface returned no surface\n");
        ExitProcess(1);
    }
    hr = IDirectDrawSurface7_SetPalette(s, palette);
    require(hr, "SetPalette 8-bit");

    DDSURFACEDESC2 lock_desc = {0};
    lock_desc.dwSize = sizeof(lock_desc);
    hr = IDirectDrawSurface7_Lock(s, 0, &lock_desc, DDLOCK_WAIT, 0);
    require(hr, "Lock 8-bit");
    ((BYTE*)lock_desc.lpSurface)[7 * lock_desc.lPitch + 5] = 1;
    IDirectDrawSurface7_Unlock(s, 0);

    HDC dc = 0;
    hr = IDirectDrawSurface7_GetDC(s, &dc);
    require(hr, "GetDC 8-bit");
    if (!dc) {
        out("ddraw: 8-bit GetDC returned no DC\n");
        ExitProcess(1);
    }
    if (GetPixel(dc, 5, 7) != RGB(0xff, 0, 0)) {
        out("ddraw: 8-bit palette index 1 was not red\n");
        ExitProcess(1);
    }

    if (SetPixel(dc, 5, 7, RGB(0, 0xff, 0)) == CLR_INVALID) {
        out("ddraw: 8-bit SetPixel failed\n");
        ExitProcess(1);
    }
    hr = IDirectDrawSurface7_ReleaseDC(s, dc);
    require(hr, "ReleaseDC 8-bit");

    // Palette indexed 8-bit GDI drawing must find the palette entry, not just
    // fall back to a luminance index.
    lock_desc = (DDSURFACEDESC2){0};
    lock_desc.dwSize = sizeof(lock_desc);
    hr = IDirectDrawSurface7_Lock(s, 0, &lock_desc, DDLOCK_WAIT, 0);
    require(hr, "Lock 8-bit after ReleaseDC");
    BYTE index = ((BYTE*)lock_desc.lpSurface)[7 * lock_desc.lPitch + 5];
    IDirectDrawSurface7_Unlock(s, 0);
    if (index != 2) {
        out("ddraw: 8-bit SetPixel chose the wrong palette index\n");
        ExitProcess(1);
    }

    dc = 0;
    hr = IDirectDrawSurface7_GetDC(s, &dc);
    require(hr, "GetDC 8-bit after ReleaseDC");
    if (!dc || GetPixel(dc, 5, 7) != RGB(0, 0xff, 0)) {
        out("ddraw: 8-bit GDI pixel did not round-trip\n");
        ExitProcess(1);
    }
    hr = IDirectDrawSurface7_ReleaseDC(s, dc);
    require(hr, "ReleaseDC 8-bit after verification");
    IDirectDrawSurface7_Release(s);
    IDirectDrawPalette_Release(palette);
    IDirectDraw7_Release(dd);
}

static void test_dc_8bit_palette_update(void) {
    IDirectDraw7* dd = create_ddraw();

    PALETTEENTRY table[256] = {0};
    table[1].peRed = 0xff;
    IDirectDrawPalette* palette = 0;
    HRESULT hr = IDirectDraw7_CreatePalette(
        dd, DDPCAPS_8BIT | DDPCAPS_ALLOW256, table, &palette, 0);
    require(hr, "CreatePalette 8-bit update");
    if (!palette) {
        out("ddraw: 8-bit update CreatePalette returned no palette\n");
        ExitProcess(1);
    }

    DDSURFACEDESC2 desc;
    fill_desc(&desc, DDSCAPS_OFFSCREENPLAIN, 64, 64);
    desc.ddpfPixelFormat.dwFlags = DDPF_RGB | DDPF_PALETTEINDEXED8;
    desc.ddpfPixelFormat.dwRGBBitCount = 8;

    IDirectDrawSurface7* s = 0;
    hr = IDirectDraw7_CreateSurface(dd, &desc, &s, 0);
    require(hr, "CreateSurface 8-bit update");
    if (!s) {
        out("ddraw: 8-bit update CreateSurface returned no surface\n");
        ExitProcess(1);
    }
    hr = IDirectDrawSurface7_SetPalette(s, palette);
    require(hr, "SetPalette 8-bit update");

    DDSURFACEDESC2 lock_desc = {0};
    lock_desc.dwSize = sizeof(lock_desc);
    hr = IDirectDrawSurface7_Lock(s, 0, &lock_desc, DDLOCK_WAIT, 0);
    require(hr, "Lock 8-bit update");
    ((BYTE*)lock_desc.lpSurface)[7 * lock_desc.lPitch + 5] = 1;
    IDirectDrawSurface7_Unlock(s, 0);

    HDC dc = 0;
    hr = IDirectDrawSurface7_GetDC(s, &dc);
    require(hr, "GetDC 8-bit update");
    if (!dc || GetPixel(dc, 5, 7) != RGB(0xff, 0, 0)) {
        out("ddraw: 8-bit update initial colour was not red\n");
        ExitProcess(1);
    }

    PALETTEENTRY changed = {0};
    changed.peBlue = 0xff;
    hr = IDirectDrawPalette_SetEntries(palette, 0, 1, 1, &changed);
    require(hr, "SetEntries 8-bit update");

    // The HDC is still open. SetEntries() must update its colour table so the
    // same raw index now maps to the new palette colour.
    if (GetPixel(dc, 5, 7) != RGB(0, 0, 0xff)) {
        out("ddraw: 8-bit open DC did not see the palette update\n");
        ExitProcess(1);
    }

    hr = IDirectDrawSurface7_ReleaseDC(s, dc);
    require(hr, "ReleaseDC 8-bit update");

    dc = 0;
    hr = IDirectDrawSurface7_GetDC(s, &dc);
    require(hr, "GetDC 8-bit update after ReleaseDC");
    if (!dc || GetPixel(dc, 5, 7) != RGB(0, 0, 0xff)) {
        out("ddraw: 8-bit updated palette did not round-trip\n");
        ExitProcess(1);
    }
    hr = IDirectDrawSurface7_ReleaseDC(s, dc);
    require(hr, "ReleaseDC 8-bit update after verification");
    IDirectDrawSurface7_Release(s);
    IDirectDrawPalette_Release(palette);
    IDirectDraw7_Release(dd);
}

static void test_dc_4bit_palette_update(void) {
    IDirectDraw7* dd = create_ddraw();

    PALETTEENTRY table[16] = {0};
    table[1].peRed = 0xff;
    IDirectDrawPalette* palette = 0;
    HRESULT hr = IDirectDraw7_CreatePalette(dd, DDPCAPS_4BIT, table, &palette, 0);
    require(hr, "CreatePalette 4-bit update");
    if (!palette) {
        out("ddraw: 4-bit update CreatePalette returned no palette\n");
        ExitProcess(1);
    }

    DDSURFACEDESC2 desc;
    fill_desc(&desc, DDSCAPS_OFFSCREENPLAIN, 64, 64);
    desc.ddpfPixelFormat.dwFlags = DDPF_RGB | DDPF_PALETTEINDEXED4;
    desc.ddpfPixelFormat.dwRGBBitCount = 4;

    IDirectDrawSurface7* s = 0;
    hr = IDirectDraw7_CreateSurface(dd, &desc, &s, 0);
    require(hr, "CreateSurface 4-bit update");
    if (!s) {
        out("ddraw: 4-bit update CreateSurface returned no surface\n");
        ExitProcess(1);
    }
    hr = IDirectDrawSurface7_SetPalette(s, palette);
    require(hr, "SetPalette 4-bit update");

    DDSURFACEDESC2 lock_desc = {0};
    lock_desc.dwSize = sizeof(lock_desc);
    hr = IDirectDrawSurface7_Lock(s, 0, &lock_desc, DDLOCK_WAIT, 0);
    require(hr, "Lock 4-bit update");
    ((BYTE*)lock_desc.lpSurface)[7 * lock_desc.lPitch + 2] = 0x01;
    IDirectDrawSurface7_Unlock(s, 0);

    HDC dc = 0;
    hr = IDirectDrawSurface7_GetDC(s, &dc);
    require(hr, "GetDC 4-bit update");
    if (!dc || GetPixel(dc, 5, 7) != RGB(0xff, 0, 0)) {
        out("ddraw: 4-bit update initial colour was not red\n");
        ExitProcess(1);
    }

    PALETTEENTRY changed = {0};
    changed.peBlue = 0xff;
    hr = IDirectDrawPalette_SetEntries(palette, 0, 1, 1, &changed);
    require(hr, "SetEntries 4-bit update");

    if (GetPixel(dc, 5, 7) != RGB(0, 0, 0xff)) {
        out("ddraw: 4-bit open DC did not see the palette update\n");
        ExitProcess(1);
    }

    hr = IDirectDrawSurface7_ReleaseDC(s, dc);
    require(hr, "ReleaseDC 4-bit update");

    dc = 0;
    hr = IDirectDrawSurface7_GetDC(s, &dc);
    require(hr, "GetDC 4-bit update after ReleaseDC");
    if (!dc || GetPixel(dc, 5, 7) != RGB(0, 0, 0xff)) {
        out("ddraw: 4-bit updated palette did not round-trip\n");
        ExitProcess(1);
    }
    hr = IDirectDrawSurface7_ReleaseDC(s, dc);
    require(hr, "ReleaseDC 4-bit update after verification");
    IDirectDrawSurface7_Release(s);
    IDirectDrawPalette_Release(palette);
    IDirectDraw7_Release(dd);
}

static void test_dc_1bit(void) {
    IDirectDraw7* dd = create_ddraw();

    DDSURFACEDESC2 desc;
    fill_desc(&desc, DDSCAPS_OFFSCREENPLAIN, 64, 64);
    desc.ddpfPixelFormat.dwFlags = DDPF_RGB;
    desc.ddpfPixelFormat.dwRGBBitCount = 1;

    IDirectDrawSurface7* s = 0;
    HRESULT hr = IDirectDraw7_CreateSurface(dd, &desc, &s, 0);
    require(hr, "CreateSurface 1-bit");
    if (!s) {
        out("ddraw: 1-bit CreateSurface returned no surface\n");
        ExitProcess(1);
    }

    DDSURFACEDESC2 lock_desc = {0};
    lock_desc.dwSize = sizeof(lock_desc);
    hr = IDirectDrawSurface7_Lock(s, 0, &lock_desc, DDLOCK_WAIT, 0);
    require(hr, "Lock 1-bit");
    ((BYTE*)lock_desc.lpSurface)[7 * lock_desc.lPitch] = 0x04;
    IDirectDrawSurface7_Unlock(s, 0);

    HDC dc = 0;
    hr = IDirectDrawSurface7_GetDC(s, &dc);
    require(hr, "GetDC 1-bit");
    if (!dc) {
        out("ddraw: 1-bit GetDC returned no DC\n");
        ExitProcess(1);
    }
    if (GetPixel(dc, 5, 7) != RGB(0xff, 0xff, 0xff)) {
        out("ddraw: 1-bit white bit was not white\n");
        ExitProcess(1);
    }

    if (SetPixel(dc, 5, 7, RGB(0, 0, 0)) == CLR_INVALID) {
        out("ddraw: 1-bit SetPixel failed\n");
        ExitProcess(1);
    }
    hr = IDirectDrawSurface7_ReleaseDC(s, dc);
    require(hr, "ReleaseDC 1-bit");

    lock_desc = (DDSURFACEDESC2){0};
    lock_desc.dwSize = sizeof(lock_desc);
    hr = IDirectDrawSurface7_Lock(s, 0, &lock_desc, DDLOCK_WAIT, 0);
    require(hr, "Lock 1-bit after ReleaseDC");
    BYTE packed = ((BYTE*)lock_desc.lpSurface)[7 * lock_desc.lPitch];
    IDirectDrawSurface7_Unlock(s, 0);
    if (packed != 0) {
        out("ddraw: 1-bit black bit did not round-trip\n");
        ExitProcess(1);
    }

    dc = 0;
    hr = IDirectDrawSurface7_GetDC(s, &dc);
    require(hr, "GetDC 1-bit after ReleaseDC");
    if (!dc || GetPixel(dc, 5, 7) != RGB(0, 0, 0)) {
        out("ddraw: 1-bit GDI pixel did not round-trip\n");
        ExitProcess(1);
    }
    hr = IDirectDrawSurface7_ReleaseDC(s, dc);
    require(hr, "ReleaseDC 1-bit after verification");
    IDirectDrawSurface7_Release(s);
    IDirectDraw7_Release(dd);
}

static void test_dc_4bit(void) {
    IDirectDraw7* dd = create_ddraw();

    PALETTEENTRY table[16] = {0};
    table[1].peRed = 0xff;
    table[2].peGreen = 0xff;
    IDirectDrawPalette* palette = 0;
    HRESULT hr = IDirectDraw7_CreatePalette(dd, DDPCAPS_4BIT, table, &palette, 0);
    require(hr, "CreatePalette 4-bit");
    if (!palette) {
        out("ddraw: 4-bit CreatePalette returned no palette\n");
        ExitProcess(1);
    }

    DDSURFACEDESC2 desc;
    fill_desc(&desc, DDSCAPS_OFFSCREENPLAIN, 64, 64);
    desc.ddpfPixelFormat.dwFlags = DDPF_RGB | DDPF_PALETTEINDEXED4;
    desc.ddpfPixelFormat.dwRGBBitCount = 4;

    IDirectDrawSurface7* s = 0;
    hr = IDirectDraw7_CreateSurface(dd, &desc, &s, 0);
    require(hr, "CreateSurface 4-bit");
    if (!s) {
        out("ddraw: 4-bit CreateSurface returned no surface\n");
        ExitProcess(1);
    }
    hr = IDirectDrawSurface7_SetPalette(s, palette);
    require(hr, "SetPalette 4-bit");

    DDSURFACEDESC2 lock_desc = {0};
    lock_desc.dwSize = sizeof(lock_desc);
    hr = IDirectDrawSurface7_Lock(s, 0, &lock_desc, DDLOCK_WAIT, 0);
    require(hr, "Lock 4-bit");
    ((BYTE*)lock_desc.lpSurface)[7 * lock_desc.lPitch + 2] = 0x01;
    IDirectDrawSurface7_Unlock(s, 0);

    HDC dc = 0;
    hr = IDirectDrawSurface7_GetDC(s, &dc);
    require(hr, "GetDC 4-bit");
    if (!dc) {
        out("ddraw: 4-bit GetDC returned no DC\n");
        ExitProcess(1);
    }
    if (GetPixel(dc, 5, 7) != RGB(0xff, 0, 0)) {
        out("ddraw: 4-bit palette index 1 was not red\n");
        ExitProcess(1);
    }

    if (SetPixel(dc, 5, 7, RGB(0, 0xff, 0)) == CLR_INVALID) {
        out("ddraw: 4-bit SetPixel failed\n");
        ExitProcess(1);
    }
    hr = IDirectDrawSurface7_ReleaseDC(s, dc);
    require(hr, "ReleaseDC 4-bit");

    lock_desc = (DDSURFACEDESC2){0};
    lock_desc.dwSize = sizeof(lock_desc);
    hr = IDirectDrawSurface7_Lock(s, 0, &lock_desc, DDLOCK_WAIT, 0);
    require(hr, "Lock 4-bit after ReleaseDC");
    BYTE packed = ((BYTE*)lock_desc.lpSurface)[7 * lock_desc.lPitch + 2];
    IDirectDrawSurface7_Unlock(s, 0);
    if ((packed & 0x0f) != 2) {
        out("ddraw: 4-bit SetPixel chose the wrong palette index\n");
        ExitProcess(1);
    }

    dc = 0;
    hr = IDirectDrawSurface7_GetDC(s, &dc);
    require(hr, "GetDC 4-bit after ReleaseDC");
    if (!dc || GetPixel(dc, 5, 7) != RGB(0, 0xff, 0)) {
        out("ddraw: 4-bit GDI pixel did not round-trip\n");
        ExitProcess(1);
    }
    hr = IDirectDrawSurface7_ReleaseDC(s, dc);
    require(hr, "ReleaseDC 4-bit after verification");
    IDirectDrawSurface7_Release(s);
    IDirectDrawPalette_Release(palette);
    IDirectDraw7_Release(dd);
}

static void test_primary_dc(void) {
    HWND window = CreateWindowExA(0, "STATIC", "ddraw primary DC", WS_POPUP,
                                  0, 0, 64, 64, 0, 0, 0, 0);
    if (!window) {
        out("ddraw: primary DC window creation failed\n");
        ExitProcess(1);
    }

    IDirectDraw7* dd = 0;
    HRESULT hr = DirectDrawCreateEx(0, (void**)&dd, &IID_IDirectDraw7, 0);
    require(hr, "primary DirectDrawCreateEx");
    if (!dd) {
        out("ddraw: primary DirectDrawCreateEx returned no object\n");
        ExitProcess(1);
    }

    hr = IDirectDraw7_SetCooperativeLevel(dd, window, DDSCL_NORMAL);
    require(hr, "primary SetCooperativeLevel");

    DDSURFACEDESC2 desc;
    fill_desc(&desc, DDSCAPS_PRIMARYSURFACE | DDSCAPS_3DDEVICE, 64, 64);
    IDirectDrawSurface7* primary = 0;
    hr = IDirectDraw7_CreateSurface(dd, &desc, &primary, 0);
    require(hr, "primary CreateSurface");
    if (!primary) {
        out("ddraw: primary CreateSurface returned no surface\n");
        ExitProcess(1);
    }

    HDC dc = 0;
    hr = IDirectDrawSurface7_GetDC(primary, &dc);
    require(hr, "primary GetDC");
    if (!dc) {
        out("ddraw: primary GetDC returned no DC\n");
        ExitProcess(1);
    }

    const COLORREF drawn = RGB(0x11, 0x22, 0x33);
    if (SetPixel(dc, 2, 3, drawn) == CLR_INVALID) {
        out("ddraw: primary SetPixel failed\n");
        ExitProcess(1);
    }
    hr = IDirectDrawSurface7_ReleaseDC(primary, dc);
    require(hr, "primary ReleaseDC");

    // ReleaseDC() presents the primary surface into the window back buffer.
    // The window DC shares that same buffer, so the drawn pixel must be visible
    // there without another DirectDraw present call.
    HDC window_dc = GetDC(window);
    if (!window_dc) {
        out("ddraw: window GetDC failed\n");
        ExitProcess(1);
    }
    const COLORREF visible = GetPixel(window_dc, 2, 3);
    if (visible != drawn) {
        out("ddraw: primary GDI pixel was not presented\n");
        ExitProcess(1);
    }
    ReleaseDC(window, window_dc);

    IDirectDrawSurface7_Release(primary);
    IDirectDraw7_Release(dd);
    DestroyWindow(window);
}

static void test_primary_8bit_palette(void) {
    HWND window = CreateWindowExA(0, "STATIC", "ddraw primary palette", WS_POPUP,
                                  0, 0, 64, 64, 0, 0, 0, 0);
    if (!window) {
        out("ddraw: primary palette window creation failed\n");
        ExitProcess(1);
    }

    IDirectDraw7* dd = 0;
    HRESULT hr = DirectDrawCreateEx(0, (void**)&dd, &IID_IDirectDraw7, 0);
    require(hr, "primary palette DirectDrawCreateEx");
    if (!dd) {
        out("ddraw: primary palette DirectDrawCreateEx returned no object\n");
        ExitProcess(1);
    }

    hr = IDirectDraw7_SetCooperativeLevel(dd, window, DDSCL_NORMAL);
    require(hr, "primary palette SetCooperativeLevel");

    PALETTEENTRY table[256] = {0};
    table[1].peRed = 0xff;
    table[2].peGreen = 0xff;
    IDirectDrawPalette* palette = 0;
    hr = IDirectDraw7_CreatePalette(
        dd, DDPCAPS_8BIT | DDPCAPS_ALLOW256, table, &palette, 0);
    require(hr, "primary palette CreatePalette");
    if (!palette) {
        out("ddraw: primary palette CreatePalette returned no palette\n");
        ExitProcess(1);
    }

    DDSURFACEDESC2 desc;
    fill_desc(&desc, DDSCAPS_PRIMARYSURFACE | DDSCAPS_3DDEVICE, 64, 64);
    desc.ddpfPixelFormat.dwFlags = DDPF_RGB | DDPF_PALETTEINDEXED8;
    desc.ddpfPixelFormat.dwRGBBitCount = 8;

    IDirectDrawSurface7* primary = 0;
    hr = IDirectDraw7_CreateSurface(dd, &desc, &primary, 0);
    require(hr, "primary palette CreateSurface");
    if (!primary) {
        out("ddraw: primary palette CreateSurface returned no surface\n");
        ExitProcess(1);
    }
    hr = IDirectDrawSurface7_SetPalette(primary, palette);
    require(hr, "primary palette SetPalette");

    DDSURFACEDESC2 lock_desc = {0};
    lock_desc.dwSize = sizeof(lock_desc);
    hr = IDirectDrawSurface7_Lock(primary, 0, &lock_desc, DDLOCK_WAIT, 0);
    require(hr, "primary palette Lock");
    ((BYTE*)lock_desc.lpSurface)[3 * lock_desc.lPitch + 2] = 1;
    ((BYTE*)lock_desc.lpSurface)[3 * lock_desc.lPitch + 10] = 2;
    IDirectDrawSurface7_Unlock(primary, 0);

    HDC dc = 0;
    hr = IDirectDrawSurface7_GetDC(primary, &dc);
    require(hr, "primary palette GetDC");
    hr = IDirectDrawSurface7_ReleaseDC(primary, dc);
    require(hr, "primary palette ReleaseDC");

    HDC window_dc = GetDC(window);
    if (!window_dc || GetPixel(window_dc, 2, 3) != RGB(0xff, 0, 0) ||
        GetPixel(window_dc, 10, 3) != RGB(0, 0xff, 0)) {
        out("ddraw: primary palette did not present both palette colors\n");
        ExitProcess(1);
    }
    ReleaseDC(window, window_dc);

    IDirectDrawSurface7_Release(primary);
    IDirectDrawPalette_Release(palette);
    IDirectDraw7_Release(dd);
    DestroyWindow(window);
}

static void test_d3d7(void) {
    IDirectDraw7* dd = create_ddraw();

    DDSURFACEDESC2 desc;
    fill_desc(&desc, DDSCAPS_PRIMARYSURFACE | DDSCAPS_3DDEVICE, 64, 64);
    IDirectDrawSurface7* rt = 0;
    HRESULT hr = IDirectDraw7_CreateSurface(dd, &desc, &rt, 0);
    require(hr, "D3D7 CreateSurface");
    if (!rt) {
        out("ddraw: D3D7 CreateSurface returned no surface\n");
        ExitProcess(1);
    }

    IDirect3D7* d3d = 0;
    hr = IDirectDraw7_QueryInterface(dd, &IID_IDirect3D7, (void**)&d3d);
    require(hr, "QueryInterface IDirect3D7");
    if (!d3d) {
        out("ddraw: QueryInterface IDirect3D7 returned no object\n");
        ExitProcess(1);
    }

    IDirect3DDevice7* dev = 0;
    hr = IDirect3D7_CreateDevice(d3d, &IID_IDirect3DHALDevice, rt, &dev);
    require(hr, "IDirect3D7::CreateDevice");
    if (!dev) {
        out("ddraw: IDirect3D7::CreateDevice returned no device\n");
        ExitProcess(1);
    }

    fill_desc(&desc, DDSCAPS_TEXTURE, 4, 4);
    IDirectDrawSurface7* src = 0;
    hr = IDirectDraw7_CreateSurface(dd, &desc, &src, 0);
    require(hr, "D3D7 CreateSurface texture");
    if (!src) {
        out("ddraw: D3D7 texture CreateSurface returned no surface\n");
        ExitProcess(1);
    }

    DDSURFACEDESC2 lock = {0};
    lock.dwSize = sizeof(lock);
    hr = IDirectDrawSurface7_Lock(src, 0, &lock, DDLOCK_WAIT, 0);
    require(hr, "D3D7 Lock texture");
    if (lock.lpSurface)
        *(DWORD*)lock.lpSurface = 0xffffffff;
    IDirectDrawSurface7_Unlock(src, 0);

    POINT pt = {0, 0};
    RECT rect = {0, 0, 4, 4};
    hr = IDirect3DDevice7_Load(dev, rt, &pt, src, &rect, 0);
    require(hr, "IDirect3DDevice7::Load");

    IDirect3DDevice7_Release(dev);
    IDirect3D7_Release(d3d);
    IDirectDrawSurface7_Release(src);
    IDirectDrawSurface7_Release(rt);
    IDirectDraw7_Release(dd);
}

static void test_d3d5(void) {
    IDirectDraw7* dd = create_ddraw();

    DDSURFACEDESC2 desc;
    fill_desc(&desc, DDSCAPS_PRIMARYSURFACE | DDSCAPS_3DDEVICE, 64, 64);
    IDirectDrawSurface7* rt7 = 0;
    HRESULT hr = IDirectDraw7_CreateSurface(dd, &desc, &rt7, 0);
    require(hr, "D3D5 CreateSurface");
    if (!rt7) {
        out("ddraw: D3D5 CreateSurface returned no surface\n");
        ExitProcess(1);
    }

    IDirectDrawSurface* rt1 = 0;
    hr = IDirectDrawSurface7_QueryInterface(rt7, &IID_IDirectDrawSurface,
                                             (void**)&rt1);
    require(hr, "QueryInterface IDirectDrawSurface");
    if (!rt1) {
        out("ddraw: QueryInterface IDirectDrawSurface returned no object\n");
        ExitProcess(1);
    }

    IDirectDraw4* dd4 = 0;
    hr = IDirectDraw7_QueryInterface(dd, &IID_IDirectDraw4, (void**)&dd4);
    require(hr, "QueryInterface IDirectDraw4");
    if (!dd4) {
        out("ddraw: QueryInterface IDirectDraw4 returned no object\n");
        ExitProcess(1);
    }

    IDirect3D2* d3d2 = 0;
    hr = IDirectDraw4_QueryInterface(dd4, &IID_IDirect3D2, (void**)&d3d2);
    require(hr, "QueryInterface IDirect3D2");
    if (!d3d2) {
        out("ddraw: QueryInterface IDirect3D2 returned no object\n");
        ExitProcess(1);
    }

    IDirect3DDevice2* dev2 = 0;
    hr = IDirect3D2_CreateDevice(d3d2, &IID_IDirect3DHALDevice, rt1, &dev2);
    require(hr, "IDirect3D2::CreateDevice");
    if (!dev2) {
        out("ddraw: IDirect3D2::CreateDevice returned no device\n");
        ExitProcess(1);
    }

    IDirect3DDevice2_Release(dev2);
    IDirect3D2_Release(d3d2);
    IDirectDraw4_Release(dd4);
    IDirectDrawSurface_Release(rt1);
    IDirectDrawSurface7_Release(rt7);
    IDirectDraw7_Release(dd);
}

void entry(void) {
    test_surfaces();
    test_dc_1bit();
    test_dc_4bit();
    test_dc_4bit_palette_update();
    test_dc_8bit();
    test_dc_8bit_palette_update();
    test_dc_16bit();
    test_dc_16bit_555();
    test_primary_dc();
    test_primary_8bit_palette();
    test_d3d7();
    test_d3d5();
    out("ddraw ok\n");
    ExitProcess(0);
}
