#include "win32/gdiplus.h"
#include "bridge/ui_bridge.h"
#include "core/common.h"
#include "core/log.h"
#include "core/strings.h"
#include "module/module.h"
#include "vfs/vfs.h"
#include "win32/win32.h"

#include <limits.h>
#include <stdint.h>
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

// Guest CLSID layout is 4 + 2 + 2 + 8 bytes with no padding.
struct GpEncoderId {
    u32 data1;
    u16 data2;
    u16 data3;
    u8 data4[8];
};
static_assert(sizeof(GpEncoderId) == 16, "GpEncoderId must match CLSID layout");

// Encoder CLSIDs published by GDI+; only the formats the runtime can write are
// listed, the rest are recognised so they can be rejected explicitly.
constexpr GpEncoderId kBmpEncoder = {0x557CF400u, 0x1A04u, 0x11D3u,
                                     {0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E}};
constexpr GpEncoderId kJpegEncoder = {0x557CF401u, 0x1A04u, 0x11D3u,
                                      {0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E}};
constexpr GpEncoderId kGifEncoder = {0x557CF402u, 0x1A04u, 0x11D3u,
                                     {0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E}};
constexpr GpEncoderId kTiffEncoder = {0x557CF405u, 0x1A04u, 0x11D3u,
                                      {0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E}};
constexpr GpEncoderId kPngEncoder = {0x557CF406u, 0x1A04u, 0x11D3u,
                                     {0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E}};

// Standard GDI+ ImageFormat GUIDs.
constexpr GpEncoderId kFormatBmp = {0xB96B3CABu, 0x0728u, 0x11D3u,
                                    {0x9D, 0x7B, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E}};
constexpr GpEncoderId kFormatPng = {0xB96B3CAFu, 0x0728u, 0x11D3u,
                                    {0x9D, 0x7B, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E}};

static GpImageObj* gp_image_from(void* p) {
    if (!p)
        return nullptr;
    GpImageObj* img = (GpImageObj*)p;
    return img->magic == kGpImageMagic ? img : nullptr;
}

// 32-bit Windows Gdiplus::ImageCodecInfo (76 bytes).
struct GpCodecInfo {
    GpEncoderId Clsid;
    GpEncoderId FormatID;
    const u16* CodecName;
    const u16* DllName;
    const u16* FormatDescription;
    const u16* FilenameExtension;
    const u16* MimeType;
    u32 Flags;
    u32 Version;
    u32 SigCount;
    u32 SigSize;
    const u8* SigPattern;
    const u8* SigMask;
};
static_assert(sizeof(GpCodecInfo) == 76, "ImageCodecInfo must match the 32-bit GDI+ layout");

constexpr u32 kCodecFlagsBuiltinRw = 0x00010007u; // Encoder | Decoder | SupportBitmap | Builtin

constexpr char16_t kBmpCodecName[] = u"Built-in BMP Codec";
constexpr char16_t kBmpExtension[] = u"*.BMP";
constexpr char16_t kBmpMime[] = u"image/bmp";
constexpr char16_t kBmpDescription[] = u"BMP";
constexpr u8 kBmpSigPattern[] = {0x42, 0x4D};
constexpr u8 kBmpSigMask[] = {0xFF, 0xFF};

constexpr char16_t kPngCodecName[] = u"Built-in PNG Codec";
constexpr char16_t kPngExtension[] = u"*.PNG";
constexpr char16_t kPngMime[] = u"image/png";
constexpr char16_t kPngDescription[] = u"PNG";
constexpr u8 kPngSigPattern[] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
constexpr u8 kPngSigMask[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

// Only the formats the runtime can actually read and write are advertised;
// GdipGetImageEncoders consumers that look for "image/png" find it.
const GpCodecInfo kCodecInfos[] = {
    {kPngEncoder, kFormatPng, reinterpret_cast<const u16*>(kPngCodecName), nullptr,
     reinterpret_cast<const u16*>(kPngDescription),
     reinterpret_cast<const u16*>(kPngExtension),
     reinterpret_cast<const u16*>(kPngMime), kCodecFlagsBuiltinRw, 1, 1,
     sizeof(kPngSigPattern), kPngSigPattern, kPngSigMask},
    {kBmpEncoder, kFormatBmp, reinterpret_cast<const u16*>(kBmpCodecName), nullptr,
     reinterpret_cast<const u16*>(kBmpDescription),
     reinterpret_cast<const u16*>(kBmpExtension),
     reinterpret_cast<const u16*>(kBmpMime), kCodecFlagsBuiltinRw, 1, 1,
     sizeof(kBmpSigPattern), kBmpSigPattern, kBmpSigMask},
};

static bool gp_clsid_is(const void* clsid, const GpEncoderId& id) {
    return clsid && memcmp(clsid, &id, sizeof(GpEncoderId)) == 0;
}

static bool gp_path_ends_with(const char* path, const char* ext) {
    usize path_len = strlen(path);
    usize ext_len = strlen(ext);
    if (path_len < ext_len)
        return false;
    const char* tail = path + path_len - ext_len;
    for (usize i = 0; i < ext_len; i++) {
        char a = tail[i], b = ext[i];
        if (a >= 'A' && a <= 'Z')
            a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z')
            b = (char)(b - 'A' + 'a');
        if (a != b)
            return false;
    }
    return true;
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

static i32 MEW4GAPI GdipCreateBitmapFromScan0(i32 width, i32 height, i32 stride,
                                              u32 format, const u8* scan0,
                                              void** bitmap) {
    if (!bitmap || width <= 0 || height <= 0)
        return kGdipInvalidParameter;
    *bitmap = nullptr;
    // The format's bits 8..15 hold the pixel depth; 0 is tolerated as the
    // default 32-bpp ARGB because some callers pass an uninitialised value.
    constexpr u32 kPixelFormatAlpha = 0x00040000u;
    u32 bpp = (format >> 8) & 0xFFu;
    if (bpp == 0)
        bpp = 32;
    if (bpp != 24 && bpp != 32)
        return kGdipInvalidParameter;
    u64 row_bytes64 = (u64)(u32)width * (bpp / 8);
    if (row_bytes64 > (u64)INT32_MAX)
        return kGdipInvalidParameter;
    if (stride == 0)
        stride = (i32)row_bytes64;
    i64 stride64 = (i64)stride;
    u64 step64 = (u64)(stride64 < 0 ? -stride64 : stride64);
    if (step64 < row_bytes64)
        return kGdipInvalidParameter;

    u64 pixel_count64 = (u64)(u32)width * (u64)(u32)height;
    if (pixel_count64 > (u64)(SIZE_MAX / sizeof(u32)))
        return kGdipOutOfMemory;

    GpImageObj* img = (GpImageObj*)calloc(1, sizeof(GpImageObj));
    if (!img)
        return kGdipOutOfMemory;
    usize pixel_count = (usize)pixel_count64;
    img->pixels = (u32*)calloc(pixel_count ? pixel_count : 1, sizeof(u32));
    if (!img->pixels) {
        free(img);
        return kGdipOutOfMemory;
    }
    img->magic = kGpImageMagic;
    img->width = (u32)width;
    img->height = (u32)height;

    if (scan0) {
        // In GDI+, a negative stride means scan0 points to the first (top)
        // scanline at the high end of the buffer and each subsequent row sits
        // at scan0 + y * stride (stepping backwards in memory).
        bool has_alpha = (format == 0) || ((format & kPixelFormatAlpha) != 0);
        for (u32 y = 0; y < img->height; y++) {
            const u8* src = stride64 < 0
                ? scan0 - (usize)((u64)y * step64)
                : scan0 + (usize)((u64)y * step64);
            u32* dst = img->pixels + (usize)y * img->width;
            if (bpp == 32) {
                memcpy(dst, src, (usize)img->width * sizeof(u32));
                if (!has_alpha) {
                    for (u32 x = 0; x < img->width; x++)
                        dst[x] |= 0xFF000000u;
                }
            } else {
                for (u32 x = 0; x < img->width; x++)
                    dst[x] = 0xFF000000u | ((u32)src[x * 3]) |
                             ((u32)src[x * 3 + 1] << 8) |
                             ((u32)src[x * 3 + 2] << 16);
            }
        }
    }
    *bitmap = img;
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

static i32 MEW4GAPI GdipGetImageCodecs(u32 count, u32 size, void* out) {
    if (!out)
        return kGdipInvalidParameter;
    u32 available = (u32)ARRAY_SIZE(kCodecInfos);
    u32 n = count < available ? count : available;
    if (size < n * (u32)sizeof(GpCodecInfo))
        return kGdipInvalidParameter;
    GpCodecInfo* infos = (GpCodecInfo*)out;
    for (u32 i = 0; i < n; i++)
        infos[i] = kCodecInfos[i];
    return kGdipOk;
}

static i32 MEW4GAPI GdipGetImageEncodersSize(u32* count, u32* size) {
    if (!count || !size)
        return kGdipInvalidParameter;
    *count = (u32)ARRAY_SIZE(kCodecInfos);
    *size = (u32)sizeof(kCodecInfos);
    return kGdipOk;
}

static i32 MEW4GAPI GdipGetImageEncoders(u32 count, u32 size, void* out) {
    return GdipGetImageCodecs(count, size, out);
}

static i32 MEW4GAPI GdipGetImageDecodersSize(u32* count, u32* size) {
    return GdipGetImageEncodersSize(count, size);
}

static i32 MEW4GAPI GdipGetImageDecoders(u32 count, u32 size, void* out) {
    return GdipGetImageCodecs(count, size, out);
}

static i32 MEW4GAPI GdipSaveImageToFile(void* image, const u16* filename,
                                       const void* encoder_clsid,
                                       const void* encoder_params) {
    (void)encoder_params;
    GpImageObj* img = gp_image_from(image);
    if (!img || !filename || !encoder_clsid)
        return kGdipInvalidParameter;
    char guest[1024];
    if (utf16_to_utf8(filename, -1, guest, sizeof(guest)) < 0)
        return kGdipInvalidParameter;
    bool png;
    if (gp_clsid_is(encoder_clsid, kPngEncoder)) {
        png = true;
    } else if (gp_clsid_is(encoder_clsid, kBmpEncoder)) {
        png = false;
    } else if (gp_clsid_is(encoder_clsid, kJpegEncoder) ||
               gp_clsid_is(encoder_clsid, kGifEncoder) ||
               gp_clsid_is(encoder_clsid, kTiffEncoder)) {
        LOG_WARN("gdiplus: image encoder for '%s' is not supported", guest);
        return kGdipGenericError;
    } else {
        // Unknown GUID: fall back to the format the file name asks for.
        png = !gp_path_ends_with(guest, ".bmp");
    }
    char host[1024];
    if (!vfs_resolve(guest, host, sizeof(host), true)) {
        LOG_DEBUG("gdiplus: cannot create '%s'", guest);
        return kGdipFileNotFound;
    }
    if (!ui_bridge_save_image_argb(host, img->pixels, img->width, img->height, png)) {
        LOG_WARN("gdiplus: failed to write '%s' (%s)", guest, host);
        return kGdipGenericError;
    }
    LOG_DEBUG("gdiplus: saved '%s' (%ux%u, %s)", guest, img->width, img->height,
              png ? "PNG" : "BMP");
    return kGdipOk;
}

} // extern "C"

static const ModuleExport g_gdiplus_exports[] = {
    {"GdiplusStartup", 0, (void*)(uptr)&GdiplusStartup, nullptr},
    {"GdiplusShutdown", 0, (void*)(uptr)&GdiplusShutdown, nullptr},
    {"GdipAlloc", 0, (void*)(uptr)&GdipAlloc, nullptr},
    {"GdipFree", 0, (void*)(uptr)&GdipFree, nullptr},
    {"GdipCreateBitmapFromFile", 0, (void*)(uptr)&GdipCreateBitmapFromFile, nullptr},
    {"GdipCreateBitmapFromScan0", 0, (void*)(uptr)&GdipCreateBitmapFromScan0, nullptr},
    {"GdipDisposeImage", 0, (void*)(uptr)&GdipDisposeImage, nullptr},
    {"GdipCloneImage", 0, (void*)(uptr)&GdipCloneImage, nullptr},
    {"GdipBitmapGetPixel", 0, (void*)(uptr)&GdipBitmapGetPixel, nullptr},
    {"GdipGetImageWidth", 0, (void*)(uptr)&GdipGetImageWidth, nullptr},
    {"GdipGetImageHeight", 0, (void*)(uptr)&GdipGetImageHeight, nullptr},
    {"GdipSaveImageToFile", 0, (void*)(uptr)&GdipSaveImageToFile, nullptr},
    {"GdipGetImageEncodersSize", 0, (void*)(uptr)&GdipGetImageEncodersSize, nullptr},
    {"GdipGetImageEncoders", 0, (void*)(uptr)&GdipGetImageEncoders, nullptr},
    {"GdipGetImageDecodersSize", 0, (void*)(uptr)&GdipGetImageDecodersSize, nullptr},
    {"GdipGetImageDecoders", 0, (void*)(uptr)&GdipGetImageDecoders, nullptr},
};

void gdiplus_init(void) {
    module_register_builtin("gdiplus.dll", g_gdiplus_exports,
                            (u32)ARRAY_SIZE(g_gdiplus_exports), 0, nullptr);
}
