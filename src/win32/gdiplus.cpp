#include "win32/gdiplus.h"
#include "bridge/ui_bridge.h"
#include "core/common.h"
#include "core/log.h"
#include "core/strings.h"
#include "module/module.h"
#include "vfs/vfs.h"
#include "win32/win32.h"

#include <stdlib.h>
#include <string.h>

extern "C" u32 MEW4GAPI GetProcessHeap(void);
extern "C" void* MEW4GAPI HeapAlloc(u32 heap, u32 flags, u32 size);
extern "C" BOOL MEW4GAPI HeapFree(u32 heap, u32 flags, void* mem);

namespace {

constexpr i32 kGdipOk = 0;
constexpr i32 kGdipGenericError = 1;
constexpr i32 kGdipInvalidParameter = 2;
constexpr i32 kGdipOutOfMemory = 3;
constexpr i32 kGdipFileNotFound = 10;

struct GpImageObj {
    u32 magic;
    u32 width;
    u32 height;
    u32* pixels; // ARGB8888, width * height
};

constexpr u32 kGpImageMagic = 0x4750494Du; // 'GPIM'

static GpImageObj* gp_image_from(void* p) {
    if (!p)
        return nullptr;
    GpImageObj* img = (GpImageObj*)p;
    return img->magic == kGpImageMagic ? img : nullptr;
}

} // namespace

extern "C" {

static i32 MEW4GAPI GdiplusStartup(u32* token, const void* input, void* output) {
    (void)input;
    (void)output;
    if (!token)
        return kGdipInvalidParameter;
    *token = 0x47504C53u;
    return kGdipOk;
}

static void MEW4GAPI GdiplusShutdown(u32 token) {
    (void)token;
}

static void* MEW4GAPI GdipAlloc(u32 size) {
    return HeapAlloc(GetProcessHeap(), 0x00000008u /* HEAP_ZERO_MEMORY */,
                     size ? size : 1);
}

static void MEW4GAPI GdipFree(void* ptr) {
    if (ptr)
        HeapFree(GetProcessHeap(), 0, ptr);
}

static i32 MEW4GAPI GdipCreateBitmapFromFile(const u16* filename, void** bitmap) {
    if (!filename || !bitmap)
        return kGdipInvalidParameter;
    *bitmap = nullptr;
    char guest[1024];
    if (utf16_to_utf8(filename, -1, guest, sizeof(guest)) < 0)
        return kGdipInvalidParameter;
    char host[1024];
    if (!vfs_resolve(guest, host, sizeof(host), false)) {
        LOG_DEBUG("gdiplus: file not found '%s'", guest);
        return kGdipFileNotFound;
    }
    u32* pixels = nullptr;
    u32 w = 0, h = 0;
    if (!ui_bridge_load_image_argb(host, &pixels, &w, &h)) {
        LOG_WARN("gdiplus: failed to decode '%s' (%s)", guest, host);
        return kGdipGenericError;
    }
    GpImageObj* img = (GpImageObj*)calloc(1, sizeof(GpImageObj));
    if (!img) {
        free(pixels);
        return kGdipOutOfMemory;
    }
    img->magic = kGpImageMagic;
    img->width = w;
    img->height = h;
    img->pixels = pixels;
    *bitmap = img;
    LOG_DEBUG("gdiplus: loaded '%s' (%ux%u)", guest, w, h);
    return kGdipOk;
}

static i32 MEW4GAPI GdipDisposeImage(void* image) {
    GpImageObj* img = gp_image_from(image);
    if (!img)
        return kGdipInvalidParameter;
    img->magic = 0;
    free(img->pixels);
    free(img);
    return kGdipOk;
}

static i32 MEW4GAPI GdipCloneImage(void* image, void** clone) {
    GpImageObj* src = gp_image_from(image);
    if (!src || !clone)
        return kGdipInvalidParameter;
    *clone = nullptr;
    GpImageObj* dst = (GpImageObj*)calloc(1, sizeof(GpImageObj));
    if (!dst)
        return kGdipOutOfMemory;
    usize bytes = (usize)src->width * (usize)src->height * sizeof(u32);
    dst->pixels = (u32*)malloc(bytes ? bytes : 4);
    if (!dst->pixels) {
        free(dst);
        return kGdipOutOfMemory;
    }
    if (bytes)
        memcpy(dst->pixels, src->pixels, bytes);
    dst->magic = kGpImageMagic;
    dst->width = src->width;
    dst->height = src->height;
    *clone = dst;
    return kGdipOk;
}

static i32 MEW4GAPI GdipBitmapGetPixel(void* bitmap, i32 x, i32 y, u32* color) {
    GpImageObj* img = gp_image_from(bitmap);
    if (!img || !color)
        return kGdipInvalidParameter;
    if (x < 0 || y < 0 || (u32)x >= img->width || (u32)y >= img->height)
        return kGdipInvalidParameter;
    *color = img->pixels[(usize)(u32)y * img->width + (u32)x];
    return kGdipOk;
}

static i32 MEW4GAPI GdipGetImageWidth(void* image, u32* width) {
    GpImageObj* img = gp_image_from(image);
    if (!img || !width)
        return kGdipInvalidParameter;
    *width = img->width;
    return kGdipOk;
}

static i32 MEW4GAPI GdipGetImageHeight(void* image, u32* height) {
    GpImageObj* img = gp_image_from(image);
    if (!img || !height)
        return kGdipInvalidParameter;
    *height = img->height;
    return kGdipOk;
}

} // extern "C"

static const ModuleExport g_gdiplus_exports[] = {
    {"GdiplusStartup", 0, (void*)(uptr)&GdiplusStartup, nullptr},
    {"GdiplusShutdown", 0, (void*)(uptr)&GdiplusShutdown, nullptr},
    {"GdipAlloc", 0, (void*)(uptr)&GdipAlloc, nullptr},
    {"GdipFree", 0, (void*)(uptr)&GdipFree, nullptr},
    {"GdipCreateBitmapFromFile", 0, (void*)(uptr)&GdipCreateBitmapFromFile, nullptr},
    {"GdipDisposeImage", 0, (void*)(uptr)&GdipDisposeImage, nullptr},
    {"GdipCloneImage", 0, (void*)(uptr)&GdipCloneImage, nullptr},
    {"GdipBitmapGetPixel", 0, (void*)(uptr)&GdipBitmapGetPixel, nullptr},
    {"GdipGetImageWidth", 0, (void*)(uptr)&GdipGetImageWidth, nullptr},
    {"GdipGetImageHeight", 0, (void*)(uptr)&GdipGetImageHeight, nullptr},
};

void gdiplus_init(void) {
    module_register_builtin("gdiplus.dll", g_gdiplus_exports,
                            (u32)ARRAY_SIZE(g_gdiplus_exports), 0, nullptr);
}
