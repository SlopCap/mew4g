#include "win32/gdi/gdi.h"
#include "bridge/ui_bridge.h"
#include "win32/win32.h"
#include "win32/user32.h"
#include "core/fp_state.h"
#include "core/handles.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/fp_state.h"
#include "core/sync.h"
#include "core/teb.h"
#include "module/module.h"
#include "vfs/vfs.h"

#include <ft2build.h>
#include FT_FREETYPE_H

#include <dirent.h>
#include <math.h>
#include <strings.h>
#include <sys/stat.h>

struct FontFile {
    char path[512];
    char family[128];
    char style[64];
    const u8* mem;
    u32 mem_size;
};

struct FontObj {
    FT_Face face;
    char face_name[128];
    i32 height;
    i32 lf_height; // height exactly as CreateFont received it
    i32 weight;
    bool italic;
    u32 select_count; // DCs this object is currently selected into
};

// tagTEXTMETRICW. The character fields are WCHAR in the Windows ABI, so this
// is *not* the same layout as TEXTMETRICA; filling a W buffer through the A
// structure shifts tmItalic..tmCharSet by four bytes.
struct TEXTMETRICW_ {
    i32 tmHeight, tmAscent, tmDescent, tmInternalLeading, tmExternalLeading;
    i32 tmAveCharWidth, tmMaxCharWidth, tmWeight, tmOverhang;
    i32 tmDigitizedAspectX, tmDigitizedAspectY;
    u16 tmFirstChar, tmLastChar, tmDefaultChar, tmBreakChar;
    u8 tmItalic, tmUnderlined, tmStruckOut, tmPitchAndFamily, tmCharSet;
};

// A CreateDIBSection bitmap keeps two views of the same image: pixels is the
// 32-bpp canvas every GDI drawing path works on, and dib_bits is the storage
// the guest sees through *ppvBits, in the exact pixel format it asked for.
// Reads/writes translate between the two, so a game writing its own 16/24/8-bpp
// pixels is neither corrupted nor corrupts GDI's view.
struct Surface {
    u32* pixels;
    i32 width;
    i32 height;
    i32 pitch; // pixels
    bool owns_pixels;
    u8* dib_bits;
    i32 dib_pitch; // bytes per DIB scan line
    u32 dib_bpp;
    bool dib_top_down;
    bool dib_bitfields;
    u32 dib_red_mask, dib_green_mask, dib_blue_mask;
    u32 dib_palette[256];
    u32 dib_palette_count;
};

struct BitmapObj {
    Surface* surface;
    bool owns;
    u32 color_table[256];
    u32 color_count;
    bool is_dib;
    i32 dib_height; // sign preserves the DIB orientation
    u32 select_count;
};

struct BrushObj {
    u32 color;
    u32 style;
    u32 select_count;
};

struct PenObj {
    u32 color;
    i32 width;
    u32 style;
    u32 select_count;
};

// GetObject sizes/structures that wingdi.h would normally provide.
struct LOGPEN {
    u32 lopnStyle;
    POINT lopnWidth;
    u32 lopnColor;
};

struct DIBSECTION {
    BITMAP dsBm;
    BITMAPINFOHEADER dsBmih;
    u32 dsBitfields[3];
    void* dshSection;
    u32 dsOffset;
};
static_assert(sizeof(DIBSECTION) == 84, "DIBSECTION layout");

struct DcState {
    u32 selected_bitmap;
    u32 font_handle;
    FontObj* font;
    u32 brush_handle;
    BrushObj* brush;
    u32 pen_handle;
    PenObj* pen;
    u32 palette;
    i32 cur_x, cur_y;
    u32 text_color, bk_color, bk_mode, text_align;
    i32 map_mode;
    i32 wnd_org_x, wnd_org_y, vp_org_x, vp_org_y;
    i32 wnd_ext_x, wnd_ext_y, vp_ext_x, vp_ext_y;
    u32 rop2, poly_fill, stretch_mode;
    i32 brush_org_x, brush_org_y;
    bool has_clip;
    RECT clip;
};

struct DcObj {
    Surface* surface;
    Surface* own_surface;
    u32 selected_bitmap;
    bool owns_surface;
    u32 hwnd;
    u32 font_handle;
    FontObj* font;
    u32 brush_handle;
    BrushObj* brush;
    u32 pen_handle;
    PenObj* pen;
    i32 cur_x;
    i32 cur_y;
    u32 text_color;
    u32 bk_color;
    u32 bk_mode;
    u32 text_align;
    bool has_clip;
    RECT clip;
    // Extended graphics state used by the GDI state and mapping calls.
    u32 palette;
    i32 map_mode;
    i32 wnd_org_x, wnd_org_y, vp_org_x, vp_org_y;
    i32 wnd_ext_x, wnd_ext_y, vp_ext_x, vp_ext_y;
    u32 rop2, poly_fill, stretch_mode;
    i32 brush_org_x, brush_org_y;
    DcState* saved;
    u32 saved_count;
    u32 saved_cap;
    bool is_metafile;
    RECT mf_bounds;
};

struct RegionObj {
    u32 count;
    RECT rects[256];
};

struct PaletteEntry_ {
    u8 peRed, peGreen, peBlue, peFlags;
};

struct PaletteObj {
    u16 version;
    u32 count;
    PaletteEntry_ entries[256];
};

struct MetafileObj {
    RECT bounds;
    u32 bytes;
    u8* data;
};

// GDI region/palette/metafile state and the handful of extra constants the
// extended drawing entry points need.
constexpr i32 RGN_ERROR = 0;
constexpr i32 RGN_NULL = 1;
constexpr i32 RGN_EMPTY = 1;
constexpr i32 RGN_SIMPLE = 2;
constexpr i32 RGN_COMPLEX = 3;
constexpr u32 RGN_AND = 1, RGN_OR = 2, RGN_XOR = 3, RGN_DIFF = 4, RGN_COPY = 5;
constexpr u32 RDH_RECTANGLES = 1;
constexpr i32 MM_TEXT_ = 1;
constexpr u32 R2_COPYPEN = 13;
constexpr u32 WINDING = 2;
constexpr u32 TCI_SRCCHARSET = 1, TCI_SRCCODEPAGE = 2, TCI_SRCFONTSIG = 3;
constexpr u32 FLOODFILLBORDER = 0, FLOODFILLSURFACE = 1;
constexpr u32 SRCCOPY_ = 0x00CC0020u;
constexpr u32 PATCOPY_ = 0x00F00021u;
constexpr u32 PATINVERT_ = 0x005A0049u;
constexpr u32 DSTINVERT_ = 0x00550009u;
constexpr u32 TMPF_TRUETYPE_ = 0x04;
constexpr u32 FF_SWISS_ = 0x20;
constexpr u32 PS_GEOMETRIC = 0x00010000u;
constexpr u32 PS_ENDCAP_ROUND = 0x00000000u;
constexpr u32 PS_JOIN_ROUND = 0x00000000u;


// Pixel format description shared by the DIB entry points and by the
// CreateDIBSection translation layer. Palette colours are 0x00RRGGBB.
struct DibFormat {
    u16 bpp;
    bool bitfields;
    u32 rmask, gmask, bmask;
    const u32* palette;
    u32 palette_count;
};

// ---------------------------------------------------------------------------
// Text metrics and helpers shared with user32
// ---------------------------------------------------------------------------

struct ABC_ {
    i32 abcA;
    u32 abcB;
    i32 abcC;
};
static_assert(sizeof(ABC_) == 12, "ABC layout");

struct CHARSETINFO_ {
    u32 ciCharset;
    u32 ciACP;
    u32 fsUsb[4];
    u32 fsCsb[2];
};

struct ABCFLOAT_ { float abcA, abcB, abcC; };

struct GLYPHSET_ {
    u32 cbThis;
    u32 flAccel;
    u32 cGlyphsSupported;
    u32 cRanges;
    u16 ranges[1];
};

// Shared GDI state.
extern FT_Library g_ft;
extern FontFile g_fonts[512];
extern u32 g_font_count;
extern bool g_fontdb_ready;
extern mew4g_mutex_t g_gdi_ft_lock;
extern mew4g_mutex_t g_gdi_obj_lock;
extern mew4g_mutex_t g_gdi_stock_lock;
extern u32 g_stock_objects[20];
extern u32 g_stock_bitmap;

struct FtLock {
    HostCallFp fp;
    FtLock() { mew4g_mutex_lock(&g_gdi_ft_lock); }
    ~FtLock() { mew4g_mutex_unlock(&g_gdi_ft_lock); }
};

static inline u32 colorref_to_argb(u32 cr) {
    return 0xff000000u | ((cr & 0xffu) << 16) | (cr & 0x00ff00u) |
           ((cr >> 16) & 0xffu);
}

static inline u32 argb_to_colorref(u32 p) {
    return ((p & 0xffu) << 16) | (p & 0x00ff00u) | ((p >> 16) & 0xffu);
}

// Internal helpers shared across the GDI subsystems.
void dc_init_defaults(DcObj* dc, bool is_memdc = false);
void dc_release_selections(DcObj* dc);
void region_from_polygon(RegionObj* reg, const POINT* pts, u32 n);
Surface* surface_create(i32 w, i32 h);
void surface_destroy(Surface* s);
u32 dib_mask_shift(u32 mask);
u32 dib_unpack(u32 v, u32 mask);
u32 dib_pack(u32 c, u32 mask);
u32 dib_palette_color(const DibFormat* f, u32 idx);
u32 dib_decode_pixel(const u8* row, const DibFormat* f, i32 x);
void dib_encode_pixel(u8* row, const DibFormat* f, i32 x, u32 color);
DibFormat surface_dib_format(const Surface* s);
u8* surface_dib_row(const Surface* s, i32 y);
u32 surface_dib_get(const Surface* s, i32 x, i32 y);
void surface_dib_set(Surface* s, i32 x, i32 y, u32 color);
void surface_dib_sync(Surface* s);
i32 dib_pitch_for(i32 width, u32 bpp);
bool dib_format_from_bmi(const BITMAPINFO* bmi, DibFormat* f, u32* palette);
DcObj* dc_from_handle(u32 hdc);
FontObj* font_from_handle(u32 hfont);
BitmapObj* bitmap_from_handle(u32 hbm);
BrushObj* brush_from_handle(u32 hbr);
PenObj* pen_from_handle(u32 hpen);
RegionObj* region_from_handle(u32 hrgn);
PaletteObj* palette_from_handle(u32 hpal);
MetafileObj* metafile_from_handle(u32 hmf);
FontFile* fontdb_find_locked(const char* family);
u32 create_font_handle(i32 height, i32 weight, bool italic, const char* family);
u32 make_brush(u32 color, u32 style);
u32 make_pen(u32 color, i32 width, u32 style);
void put_pixel(Surface* s, i32 x, i32 y, u32 color);
u32 get_pixel(Surface* s, i32 x, i32 y);
bool dc_clip_point(const DcObj* dc, i32 x, i32 y);
bool dc_clip_span(const DcObj* dc, RECT* r);
void blend_pixel(Surface* s, i32 x, i32 y, u32 argb, u32 alpha, u32 bg);
void fill_rect(Surface* s, RECT r, u32 color);
i32 utf8_cp(const char** pp, const char* end);
i32 text_width_locked(FontObj* font, const char* text, i32 count);
i32 text_width(FontObj* font, const char* text, i32 count);
void draw_text(DcObj* dc, i32 x, i32 y, const char* text, i32 count,
               const RECT* clip_rect);

// GDI exports; gdi32_init() registers these by name.
extern "C" {
u32 MEW4GAPI CreateFontA(i32 height, i32 width, i32 esc, i32 orient, i32 weight, u32 italic,
                       u32 underline, u32 strikeout, u32 charset, u32 outprec, u32 clipprec,
                       u32 quality, u32 pitch, const char* face);
u32 MEW4GAPI CreateFontW(i32 height, i32 width, i32 esc, i32 orient, i32 weight, u32 italic,
                       u32 underline, u32 strikeout, u32 charset, u32 outprec, u32 clipprec,
                       u32 quality, u32 pitch, const u16* face);
u32 MEW4GAPI SelectObject(u32 hdc, u32 obj);
BOOL MEW4GAPI DeleteObject(u32 obj);
u32 MEW4GAPI CreateCompatibleDC(u32 hdc);
BOOL MEW4GAPI DeleteDC(u32 hdc);
u32 MEW4GAPI CreateDCA(const char* driver, const char* device, const char* port, const void* init);
u32 MEW4GAPI CreateDCW(const u16* driver, const u16* device, const u16* port, const void* init);
u32 MEW4GAPI GetDC(u32 hwnd);
i32 MEW4GAPI ReleaseDC(u32 hwnd, u32 hdc);
u32 MEW4GAPI BeginPaint(u32 hwnd, PAINTSTRUCT* ps);
BOOL MEW4GAPI EndPaint(u32 hwnd, const PAINTSTRUCT* ps);
BOOL MEW4GAPI TextOutA(u32 hdc, i32 x, i32 y, const char* text, i32 count);
BOOL MEW4GAPI TextOutW(u32 hdc, i32 x, i32 y, const u16* text, i32 count);
BOOL MEW4GAPI ExtTextOutA(u32 hdc, i32 x, i32 y, u32 options, const RECT* rect,
                        const char* text, u32 count, const i32* dx);
BOOL MEW4GAPI ExtTextOutW(u32 hdc, i32 x, i32 y, u32 options, const RECT* rect,
                        const u16* text, u32 count, const i32* dx);
BOOL MEW4GAPI GetTextExtentPoint32A(u32 hdc, const char* text, i32 count, SIZE* size);
BOOL MEW4GAPI GetTextExtentPoint32W(u32 hdc, const u16* text, i32 count, SIZE* size);
BOOL MEW4GAPI GetTextMetricsA(u32 hdc, TEXTMETRICA* tm);
BOOL MEW4GAPI GetTextMetricsW(u32 hdc, void* tm);
i32 MEW4GAPI GetTextFaceA(u32 hdc, i32 count, char* name);
u32 MEW4GAPI SetTextColor(u32 hdc, u32 color);
u32 MEW4GAPI SetBkColor(u32 hdc, u32 color);
i32 MEW4GAPI SetBkMode(u32 hdc, i32 mode);
u32 MEW4GAPI SetTextAlign(u32 hdc, u32 align);
u32 MEW4GAPI GetTextAlign(u32 hdc);
i32 MEW4GAPI GetDeviceCaps(u32 hdc, i32 index);
BOOL MEW4GAPI GetDeviceGammaRamp(u32 hdc, void* ramp);
BOOL MEW4GAPI SetDeviceGammaRamp(u32 hdc, void* ramp);
BOOL MEW4GAPI BitBlt(u32 hdcDest, i32 x, i32 y, i32 w, i32 h, u32 hdcSrc, i32 sx, i32 sy,
                   u32 rop);
BOOL MEW4GAPI StretchBlt(u32 hdcDest, i32 x, i32 y, i32 w, i32 h, u32 hdcSrc, i32 sx, i32 sy,
                       i32 sw, i32 sh, u32 rop);
BOOL MEW4GAPI PatBlt(u32 hdc, i32 x, i32 y, i32 w, i32 h, u32 rop);
}

u32 MEW4GAPI CreateCompatibleBitmap(u32 hdc, i32 w, i32 h);
u32 MEW4GAPI CreateBitmap(i32 w, i32 h, u32 planes, u32 bpp, const void* bits);
u32 MEW4GAPI CreateDIBSection(u32 hdc, const BITMAPINFO* bmi, u32 usage, void** bits,
                            u32 section, u32 offset);
u32 MEW4GAPI GetObjectA(u32 obj, i32 size, void* out);
u32 MEW4GAPI gdi_bitmap_clone(u32 hbm);
u32 MEW4GAPI GetObjectW(u32 obj, i32 size, void* out);
i32 MEW4GAPI GetDIBits(u32 hdc, u32 hbm, u32 start, u32 lines, void* bits,
                     BITMAPINFO* bmi, u32 usage);
i32 MEW4GAPI SetDIBits(u32 hdc, u32 hbm, u32 start, u32 lines, const void* bits,
                     const BITMAPINFO* bmi, u32 usage);
i32 MEW4GAPI SetDIBitsToDevice(u32 hdc, i32 x, i32 y, u32 w, u32 h, i32 srcx, i32 srcy,
                             u32 start, u32 lines, const void* bits,
                             const BITMAPINFO* bmi, u32 usage);
i32 MEW4GAPI StretchDIBits(u32 hdc, i32 x, i32 y, i32 w, i32 h, i32 srcx, i32 srcy,
                         i32 srcw, i32 srch, const void* bits,
                         const BITMAPINFO* bmi, u32 usage, u32 rop);
u32 MEW4GAPI GetPixel(u32 hdc, i32 x, i32 y);
u32 MEW4GAPI SetPixel(u32 hdc, i32 x, i32 y, u32 color);
u32 MEW4GAPI CreateSolidBrush(u32 color);
u32 MEW4GAPI CreateBrushIndirect(const LOGBRUSH* lb);
u32 MEW4GAPI CreatePen(i32 style, i32 width, u32 color);
u32 MEW4GAPI GetStockObject(i32 index);
BOOL MEW4GAPI MoveToEx(u32 hdc, i32 x, i32 y, POINT* old);
BOOL MEW4GAPI LineTo(u32 hdc, i32 x, i32 y);
BOOL MEW4GAPI Rectangle(u32 hdc, i32 left, i32 top, i32 right, i32 bottom);
BOOL MEW4GAPI Ellipse(u32 hdc, i32 left, i32 top, i32 right, i32 bottom);
i32 MEW4GAPI FillRect(u32 hdc, const RECT* rect, u32 hbrush);
i32 MEW4GAPI FrameRect(u32 hdc, const RECT* rect, u32 hbrush);
u32 MEW4GAPI CreateFontIndirectA(const LOGFONTA* lf);
u32 MEW4GAPI CreateFontIndirectW(const LOGFONTW* lf);
BOOL MEW4GAPI DrawTextA(u32 hdc, const char* text, i32 count, RECT* rect, u32 format);
BOOL MEW4GAPI DrawTextW(u32 hdc, const u16* text, i32 count, RECT* rect, u32 format);
BOOL MEW4GAPI DrawTextExA(u32 hdc, const char* text, i32 count, RECT* rect, u32 format,
                        void* params);
BOOL MEW4GAPI DrawTextExW(u32 hdc, const u16* text, i32 count, RECT* rect, u32 format,
                        void* params);
BOOL MEW4GAPI GetTextExtentExPointA(u32 hdc, const char* text, i32 count, i32 max_extent,
                                  i32* fit, i32* dx, SIZE* size);
BOOL MEW4GAPI GetTextExtentExPointW(u32 hdc, const u16* text, i32 count, i32 max_extent,
                                  i32* fit, i32* dx, SIZE* size);
u32 MEW4GAPI GetGlyphIndicesA(u32 hdc, const char* text, i32 count, u16* indices, u32 flags);
u32 MEW4GAPI GetGlyphIndicesW(u32 hdc, const u16* text, i32 count, u16* indices, u32 flags);
u32 MEW4GAPI GetGlyphOutlineA(u32 hdc, u32 ch, u32 format, GLYPHMETRICS* gm, u32 buffer_size,
                            void* buffer, const MAT2* mat);
u32 MEW4GAPI GetGlyphOutlineW(u32 hdc, u32 ch, u32 format, GLYPHMETRICS* gm, u32 buffer_size,
                            void* buffer, const MAT2* mat);
u32 MEW4GAPI CreateRectRgn(i32 l, i32 t, i32 r, i32 b);
u32 MEW4GAPI CreateRectRgnIndirect(const RECT* rc);
u32 MEW4GAPI CreatePolygonRgn(const POINT* pts, i32 count, i32 mode);
u32 MEW4GAPI ExtCreateRegion(const void* xform, u32 bytes, const void* data);
i32 MEW4GAPI CombineRgn(u32 dst, u32 src1, u32 src2, i32 mode);
BOOL MEW4GAPI EqualRgn(u32 r1, u32 r2);
i32 MEW4GAPI OffsetRgn(u32 hrgn, i32 dx, i32 dy);
u32 MEW4GAPI GetRegionData(u32 hrgn, u32 size, void* data);
i32 MEW4GAPI GetRgnBox(u32 hrgn, RECT* out);
BOOL MEW4GAPI PtInRegion(u32 hrgn, i32 x, i32 y);
BOOL MEW4GAPI RectInRegion(u32 hrgn, const RECT* rc);
i32 MEW4GAPI SelectClipRgn(u32 hdc, u32 hrgn);
i32 MEW4GAPI ExtSelectClipRgn(u32 hdc, u32 hrgn, i32 mode);
i32 MEW4GAPI ExcludeClipRect(u32 hdc, i32 l, i32 t, i32 r, i32 b);
i32 MEW4GAPI GetClipBox(u32 hdc, RECT* out);
BOOL MEW4GAPI PtVisible(u32 hdc, i32 x, i32 y);
BOOL MEW4GAPI RectVisible(u32 hdc, const RECT* rc);
i32 MEW4GAPI SaveDC(u32 hdc);
BOOL MEW4GAPI RestoreDC(u32 hdc, i32 level);
i32 MEW4GAPI SetMapMode(u32 hdc, i32 mode);
BOOL MEW4GAPI SetWindowExtEx(u32 hdc, i32 cx, i32 cy, SIZE* old);
BOOL MEW4GAPI SetViewportExtEx(u32 hdc, i32 cx, i32 cy, SIZE* old);
BOOL MEW4GAPI SetWindowOrgEx(u32 hdc, i32 x, i32 y, POINT* old);
BOOL MEW4GAPI SetViewportOrgEx(u32 hdc, i32 x, i32 y, POINT* old);
BOOL MEW4GAPI OffsetViewportOrgEx(u32 hdc, i32 dx, i32 dy, POINT* old);
BOOL MEW4GAPI ScaleWindowExtEx(u32 hdc, i32 xn, i32 xd, i32 yn, i32 yd, SIZE* old);
BOOL MEW4GAPI ScaleViewportExtEx(u32 hdc, i32 xn, i32 xd, i32 yn, i32 yd, SIZE* old);
u32 MEW4GAPI GetBkColor(u32 hdc);
u32 MEW4GAPI GetTextColor(u32 hdc);
i32 MEW4GAPI SetROP2(u32 hdc, i32 rop);
i32 MEW4GAPI SetPolyFillMode(u32 hdc, i32 mode);
i32 MEW4GAPI SetStretchBltMode(u32 hdc, i32 mode);
BOOL MEW4GAPI SetBrushOrgEx(u32 hdc, i32 x, i32 y, POINT* old);
u32 MEW4GAPI GetCurrentObject(u32 hdc, u32 type);
BOOL MEW4GAPI GdiFlush(void);
BOOL MEW4GAPI MaskBlt(u32 hdcDest, i32 x, i32 y, i32 w, i32 h, u32 hdcSrc,
                      i32 sx, i32 sy, u32 hbmMask, i32 mx, i32 my, u32 rop);
u32 MEW4GAPI CreateICW(const u16* driver, const u16* device, const u16* port,
                       const void* init);
i32 MEW4GAPI Escape(u32 hdc, i32 escape, i32 in_size, const char* in,
                    void* out);
i32 MEW4GAPI ExtEscape(u32 hdc, i32 escape, i32 in_size, const char* in,
                       i32 out_size, char* out);
i32 MEW4GAPI StartDocW(u32 hdc, const void* doc_info);
i32 MEW4GAPI StartPage(u32 hdc);
i32 MEW4GAPI EndPage(u32 hdc);
i32 MEW4GAPI EndDoc(u32 hdc);
i32 MEW4GAPI SetAbortProc(u32 hdc, u32 proc);
u32 MEW4GAPI CreatePalette(const void* logpal);
u32 MEW4GAPI SelectPalette(u32 hdc, u32 hpal, BOOL force_bk);
u32 MEW4GAPI RealizePalette(u32 hdc);
u32 MEW4GAPI GetPaletteEntries(u32 hpal, u32 start, u32 count, void* out);
u32 MEW4GAPI GetNearestPaletteIndex(u32 hpal, u32 color);
u32 MEW4GAPI GetSystemPaletteEntries(u32 hdc, u32 start, u32 count, void* out);
u32 MEW4GAPI GetDIBColorTable(u32 hdc, u32 start, u32 count, u32* out);
u32 MEW4GAPI SetDIBColorTable(u32 hdc, u32 start, u32 count, const u32* in);
u32 MEW4GAPI CreateBitmapIndirect(const BITMAP* bm);
u32 MEW4GAPI CreateDIBitmap(u32 hdc, const BITMAPINFOHEADER* header, u32 init,
                            const void* bits, const BITMAPINFO* bmi, u32 usage);
u32 MEW4GAPI CreateHatchBrush(i32 style, u32 color);
u32 MEW4GAPI CreatePatternBrush(u32 hbm);
u32 MEW4GAPI ExtCreatePen(u32 style, i32 width, const LOGBRUSH* brush, u32 count,
                          const u32* dashes);
u32 MEW4GAPI CreateEnhMetaFileW(u32 hdc, const u16* file, const RECT* bounds,
                               const u16* description);
u32 MEW4GAPI CloseEnhMetaFile(u32 hdc);
BOOL MEW4GAPI DeleteEnhMetaFile(u32 hmf);
u32 MEW4GAPI CopyEnhMetaFileW(u32 hmf, const u16* file);
u32 MEW4GAPI GetEnhMetaFileW(const u16* name);
u32 MEW4GAPI GetEnhMetaFileHeader(u32 hmf, u32 size, void* out);
BOOL MEW4GAPI PlayEnhMetaFile(u32 hdc, u32 hmf, const RECT* bounds);
u32 MEW4GAPI SetMetaFileBitsEx(u32 size, const u8* data);
u32 MEW4GAPI GetMetaFileBitsEx(u32 hmf, u32 size, void* data);
u32 MEW4GAPI SetWinMetaFileBits(u32 size, const u8* data, u32 hdc,
                              const void* meta);
u32 MEW4GAPI GetWinMetaFileBits(u32 hmf, u32 size, u8* data, i32 map_mode, u32 hdc);
BOOL MEW4GAPI Arc(u32 hdc, i32 l, i32 t, i32 r, i32 b, i32 xs, i32 ys,
                  i32 xe, i32 ye);
BOOL MEW4GAPI Pie(u32 hdc, i32 l, i32 t, i32 r, i32 b, i32 xs, i32 ys,
                  i32 xe, i32 ye);
BOOL MEW4GAPI RoundRect(u32 hdc, i32 l, i32 t, i32 r, i32 b, i32 ew, i32 eh);
BOOL MEW4GAPI Polygon(u32 hdc, const POINT* pts, i32 count);
BOOL MEW4GAPI Polyline(u32 hdc, const POINT* pts, i32 count);
BOOL MEW4GAPI PolyBezier(u32 hdc, const POINT* pts, u32 count);
BOOL MEW4GAPI PolyPolygon(u32 hdc, const POINT* pts, const i32* counts, i32 polygons);
BOOL MEW4GAPI ExtFloodFill(u32 hdc, i32 x, i32 y, u32 color, u32 fill_type);
BOOL MEW4GAPI GetCharABCWidthsW(u32 hdc, u32 first, u32 last, ABC_* out);
u32 MEW4GAPI GetKerningPairsW(u32 hdc, u32 count, void* pairs);
u32 MEW4GAPI GetOutlineTextMetricsA(u32 hdc, u32 size, void* out);
u32 MEW4GAPI GetCharacterPlacementA(u32 hdc, const char* text, i32 count, i32 max_extent,
                                  void* results, u32 flags);
u32 MEW4GAPI GetCharacterPlacementW(u32 hdc, const u16* text, i32 count, i32 max_extent,
                                  void* results, u32 flags);
u32 MEW4GAPI GetFontLanguageInfo(u32 hdc);
BOOL MEW4GAPI TranslateCharsetInfo(u32* src, CHARSETINFO_* dst, u32 flags);
u32 MEW4GAPI EnumFontFamiliesExW(u32 hdc, const LOGFONTW* lf, u32 callback,
                              i32 lparam, u32 flags);
BOOL MEW4GAPI gdi_draw_edge_proc(u32 hdc, const RECT* r, u32 edge, u32 flags);
BOOL MEW4GAPI gdi_draw_focus_rect_proc(u32 hdc, const RECT* r);
BOOL MEW4GAPI gdi_draw_frame_control_proc(u32 hdc, const RECT* r, u32 type, u32 state);
i32 MEW4GAPI D3DKMTOpenAdapterFromHdc(void* info);
i32 MEW4GAPI D3DKMTCloseAdapter(void* info);
i32 MEW4GAPI D3DKMTEscape(void* info);
BOOL MEW4GAPI DPtoLP(u32 hdc, POINT* pts, i32 count);
BOOL MEW4GAPI LPtoDP(u32 hdc, POINT* pts, i32 count);
BOOL MEW4GAPI GetTextExtentPointA(u32 hdc, const char* text, i32 count, SIZE* size);
BOOL MEW4GAPI GetTextExtentPointW(u32 hdc, const u16* text, i32 count, SIZE* size);
i32 MEW4GAPI GetMapMode(u32 hdc);
u32 MEW4GAPI SetBitmapBits(u32 hbm, u32 bytes, const void* bits);
u32 MEW4GAPI GetBitmapBits(u32 hbm, u32 bytes, void* bits);
u32 MEW4GAPI GetOutlineTextMetricsW(u32 hdc, u32 size, void* out);
u32 MEW4GAPI SetPaletteEntries(u32 hpal, u32 start, u32 count, const void* in);
i32 MEW4GAPI GetTextFaceW(u32 hdc, i32 count, u16* name);
u32 MEW4GAPI GetSystemPaletteUse(u32 hdc);
u32 MEW4GAPI SetSystemPaletteUse(u32 hdc, u32 use);
BOOL MEW4GAPI UnrealizeObject(u32 obj);
BOOL MEW4GAPI GetCharABCWidthsA(u32 hdc, u32 first, u32 last, ABC_* out);
BOOL MEW4GAPI GetCharABCWidthsFloatA(u32 hdc, u32 first, u32 last, ABCFLOAT_* out);
BOOL MEW4GAPI GetCharABCWidthsFloatW(u32 hdc, u32 first, u32 last, ABCFLOAT_* out);
u32 MEW4GAPI GetKerningPairsA(u32 hdc, u32 count, void* pairs);
BOOL MEW4GAPI GetCharWidth32A(u32 hdc, u32 first, u32 last, i32* out);
BOOL MEW4GAPI GetCharWidth32W(u32 hdc, u32 first, u32 last, i32* out);
BOOL MEW4GAPI GetCharWidthA(u32 hdc, u32 first, u32 last, i32* out);
BOOL MEW4GAPI GetCharWidthW(u32 hdc, u32 first, u32 last, i32* out);
BOOL MEW4GAPI GetCharWidthI(u32 hdc, u32 first, u32 count, const u16* glyphs, i32* out);
BOOL MEW4GAPI GetCharABCWidthsI(u32 hdc, u32 first, u32 count, const u16* glyphs, ABC_* out);
BOOL MEW4GAPI GetTextExtentPointI(u32 hdc, const u16* glyphs, i32 count, SIZE* size);
BOOL MEW4GAPI GetTextExtentExPointI(u32 hdc, const u16* glyphs, i32 count, i32 max_extent,
                                    i32* fitted, i32* dxs, SIZE* size);
u32 MEW4GAPI GetFontUnicodeRanges(u32 hdc, GLYPHSET_* out);
u32 MEW4GAPI CreateICA(const char* driver, const char* device, const char* port,
                       const void* init);
u32 MEW4GAPI CopyEnhMetaFileA(u32 hmf, const char* file);
u32 MEW4GAPI CreateEnhMetaFileA(u32 hdc, const char* file, const RECT* bounds,
                                const char* description);
u32 MEW4GAPI AddFontMemResourceEx(void* data, u32 size, void* reserved, u32* count);
BOOL MEW4GAPI RemoveFontMemResourceEx(u32 handle);
u32 MEW4GAPI GetEnhMetaFileBits(u32 hmf, u32 size, u8* data);
u32 MEW4GAPI SetEnhMetaFileBits(u32 size, const u8* data);
i32 MEW4GAPI IntersectClipRect(u32 hdc, i32 l, i32 t, i32 r, i32 b);
BOOL MEW4GAPI GetWindowOrgEx(u32 hdc, POINT* out);
u32 MEW4GAPI GetEnhMetaFilePaletteEntries(u32 hmf, u32 count, void* out);
u32 MEW4GAPI GetEnhMetaFileDescriptionA(u32 hmf, u32 count, char* out);
u32 MEW4GAPI GetEnhMetaFileDescriptionW(u32 hmf, u32 count, u16* out);
BOOL MEW4GAPI GetDCOrgEx(u32 hdc, POINT* out);
BOOL MEW4GAPI GetCurrentPositionEx(u32 hdc, POINT* out);
BOOL MEW4GAPI GetBrushOrgEx(u32 hdc, POINT* out);
i32 MEW4GAPI GetPolyFillMode(u32 hdc);
u32 MEW4GAPI EnumFontFamiliesExA(u32 hdc, const void* lf, u32 callback, i32 lparam,
                                 u32 flags);
u32 MEW4GAPI CreatePenIndirect(const void* pen);
u32 MEW4GAPI CreateHalftonePalette(u32 hdc);
u32 MEW4GAPI AddFontResourceA(const char* path);
u32 MEW4GAPI AddFontResourceW(const u16* path);
u32 MEW4GAPI AddFontResourceExA(const char* path, u32 flags, void* reserved);
u32 MEW4GAPI AddFontResourceExW(const u16* path, u32 flags, void* reserved);
BOOL MEW4GAPI RemoveFontResourceA(const char* path);
BOOL MEW4GAPI RemoveFontResourceW(const u16* path);
BOOL MEW4GAPI RemoveFontResourceExA(const char* path, u32 flags, void* reserved);
BOOL MEW4GAPI RemoveFontResourceExW(const u16* path, u32 flags, void* reserved);
u32 MEW4GAPI EnumFontsA(u32 hdc, const char* face, u32 callback, i32 lparam);
u32 MEW4GAPI EnumFontFamiliesA(u32 hdc, const char* face, u32 callback, i32 lparam);
u32 MEW4GAPI EnumFontFamiliesW(u32 hdc, const u16* face, u32 callback, i32 lparam);
u32 MEW4GAPI CreateMetaFileA(const char* file);
u32 MEW4GAPI CreateMetaFileW(const u16* file);
u32 MEW4GAPI CopyMetaFileA(u32 hmf, const char* file);
u32 MEW4GAPI CopyMetaFileW(u32 hmf, const u16* file);
i32 MEW4GAPI AbortDoc(u32 hdc);
BOOL MEW4GAPI SetRectRgn(u32 hrgn, i32 l, i32 t, i32 r, i32 b);
u32 MEW4GAPI CreateDIBPatternBrushPt(const void* packed, u32 usage);
BOOL MEW4GAPI PlayMetaFile(u32 hdc, u32 hmf);
BOOL MEW4GAPI EnumMetaFile(u32 hdc, u32 hmf, u32 callback, i32 lparam);
u32 MEW4GAPI GetObjectType(u32 obj);
BOOL MEW4GAPI PlayMetaFileRecord(u32 hdc, u32 handle_table, const void* record, u32 count);
BOOL MEW4GAPI SelectClipPath(u32 hdc, i32 mode);
i32 MEW4GAPI GetClipRgn(u32 hdc, u32 hrgn);
u32 MEW4GAPI PolyBezierTo(u32 hdc, const POINT* pts, u32 count);
BOOL MEW4GAPI SetColorAdjustment(u32 hdc, const void* adj);
BOOL MEW4GAPI PolylineTo(u32 hdc, const POINT* pts, u32 count);
BOOL MEW4GAPI PolyDraw(u32 hdc, const POINT* pts, const u8* types, i32 count);
i32 MEW4GAPI SetArcDirection(u32 hdc, i32 direction);
BOOL MEW4GAPI ArcTo(u32 hdc, i32 l, i32 t, i32 r, i32 b, i32 xs, i32 ys, i32 xe, i32 ye);
u32 MEW4GAPI SetMapperFlags(u32 hdc, u32 flags);
i32 MEW4GAPI SetTextCharacterExtra(u32 hdc, i32 extra);
BOOL MEW4GAPI SetTextJustification(u32 hdc, i32 extra, i32 count);
i32 MEW4GAPI OffsetClipRgn(u32 hdc, i32 dx, i32 dy);
BOOL MEW4GAPI OffsetWindowOrgEx(u32 hdc, i32 dx, i32 dy, POINT* old);
i32 MEW4GAPI StartDocA(u32 hdc, const void* info);
u32 MEW4GAPI CloseMetaFile(u32 hdc);
BOOL MEW4GAPI DeleteMetaFile(u32 hmf);
BOOL MEW4GAPI GetViewportOrgEx(u32 hdc, POINT* out);
BOOL MEW4GAPI GetWindowExtEx(u32 hdc, SIZE* out);
BOOL MEW4GAPI GetViewportExtEx(u32 hdc, SIZE* out);
i32 MEW4GAPI GetROP2(u32 hdc);
i32 MEW4GAPI GetBkMode(u32 hdc);
u32 MEW4GAPI GetNearestColor(u32 hdc, u32 color);
i32 MEW4GAPI GetStretchBltMode(u32 hdc);
u32 MEW4GAPI CreateRoundRectRgn(i32 l, i32 t, i32 r, i32 b, i32 ew, i32 eh);
u32 MEW4GAPI CreateEllipticRgn(i32 l, i32 t, i32 r, i32 b);
BOOL MEW4GAPI FillRgn(u32 hdc, u32 hrgn, u32 hbrush);
BOOL MEW4GAPI FrameRgn(u32 hdc, u32 hrgn, u32 hbrush, i32 w, i32 h);
u32 MEW4GAPI GetBoundsRect(u32 hdc, RECT* out, u32 flags);
BOOL MEW4GAPI SetPixelV(u32 hdc, i32 x, i32 y, u32 color);
i32 MEW4GAPI GetTextCharsetInfo(u32 hdc, void* signature, u32 flags);
BOOL MEW4GAPI ModifyWorldTransform(u32 hdc, const void* xform, u32 mode);
BOOL MEW4GAPI SetWorldTransform(u32 hdc, const void* xform);
i32 MEW4GAPI SetGraphicsMode(u32 hdc, i32 mode);
BOOL MEW4GAPI PlgBlt(u32 dst, const POINT* dst_pts, u32 src, i32 sx, i32 sy, i32 sw, i32 sh,
                     u32 mask, i32 mx, i32 my);
BOOL MEW4GAPI GetBitmapDimensionEx(u32 hbm, SIZE* out);
