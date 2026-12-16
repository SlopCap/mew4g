#include "core/unicode.h"

#include "core/cp932_table.h"
#include "core/strings.h"

#include <utf8proc.h>

namespace unicode {
namespace {

// Single-byte code page tables, bytes 0x80..0xFF. Generated from the Unicode
// consortium mappings for Windows-1250/1251/1252/1256; bytes the code page
// leaves undefined keep the control character of their own value (the '*' line
// in the original .ucm files), matching what Windows converts them to.
static const u16 kCp1250High[128] = {
    0x20ac,0x0081,0x201a,0x0083,0x201e,0x2026,0x2020,0x2021,
    0x0088,0x2030,0x0160,0x2039,0x015a,0x0164,0x017d,0x0179,
    0x0090,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,
    0x0098,0x2122,0x0161,0x203a,0x015b,0x0165,0x017e,0x017a,
    0x00a0,0x02c7,0x02d8,0x0141,0x00a4,0x0104,0x00a6,0x00a7,
    0x00a8,0x00a9,0x015e,0x00ab,0x00ac,0x00ad,0x00ae,0x017b,
    0x00b0,0x00b1,0x02db,0x0142,0x00b4,0x00b5,0x00b6,0x00b7,
    0x00b8,0x0105,0x015f,0x00bb,0x013d,0x02dd,0x013e,0x017c,
    0x0154,0x00c1,0x00c2,0x0102,0x00c4,0x0139,0x0106,0x00c7,
    0x010c,0x00c9,0x0118,0x00cb,0x011a,0x00cd,0x00ce,0x010e,
    0x0110,0x0143,0x0147,0x00d3,0x00d4,0x0150,0x00d6,0x00d7,
    0x0158,0x016e,0x00da,0x0170,0x00dc,0x00dd,0x0162,0x00df,
    0x0155,0x00e1,0x00e2,0x0103,0x00e4,0x013a,0x0107,0x00e7,
    0x010d,0x00e9,0x0119,0x00eb,0x011b,0x00ed,0x00ee,0x010f,
    0x0111,0x0144,0x0148,0x00f3,0x00f4,0x0151,0x00f6,0x00f7,
    0x0159,0x016f,0x00fa,0x0171,0x00fc,0x00fd,0x0163,0x02d9,
};
static const u16 kCp1251High[128] = {
    0x0402,0x0403,0x201a,0x0453,0x201e,0x2026,0x2020,0x2021,
    0x20ac,0x2030,0x0409,0x2039,0x040a,0x040c,0x040b,0x040f,
    0x0452,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,
    0x0098,0x2122,0x0459,0x203a,0x045a,0x045c,0x045b,0x045f,
    0x00a0,0x040e,0x045e,0x0408,0x00a4,0x0490,0x00a6,0x00a7,
    0x0401,0x00a9,0x0404,0x00ab,0x00ac,0x00ad,0x00ae,0x0407,
    0x00b0,0x00b1,0x0406,0x0456,0x0491,0x00b5,0x00b6,0x00b7,
    0x0451,0x2116,0x0454,0x00bb,0x0458,0x0405,0x0455,0x0457,
    0x0410,0x0411,0x0412,0x0413,0x0414,0x0415,0x0416,0x0417,
    0x0418,0x0419,0x041a,0x041b,0x041c,0x041d,0x041e,0x041f,
    0x0420,0x0421,0x0422,0x0423,0x0424,0x0425,0x0426,0x0427,
    0x0428,0x0429,0x042a,0x042b,0x042c,0x042d,0x042e,0x042f,
    0x0430,0x0431,0x0432,0x0433,0x0434,0x0435,0x0436,0x0437,
    0x0438,0x0439,0x043a,0x043b,0x043c,0x043d,0x043e,0x043f,
    0x0440,0x0441,0x0442,0x0443,0x0444,0x0445,0x0446,0x0447,
    0x0448,0x0449,0x044a,0x044b,0x044c,0x044d,0x044e,0x044f,
};
static const u16 kCp1252High[128] = {
    0x20ac,0x0081,0x201a,0x0192,0x201e,0x2026,0x2020,0x2021,
    0x02c6,0x2030,0x0160,0x2039,0x0152,0x008d,0x017d,0x008f,
    0x0090,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,
    0x02dc,0x2122,0x0161,0x203a,0x0153,0x009d,0x017e,0x0178,
    0x00a0,0x00a1,0x00a2,0x00a3,0x00a4,0x00a5,0x00a6,0x00a7,
    0x00a8,0x00a9,0x00aa,0x00ab,0x00ac,0x00ad,0x00ae,0x00af,
    0x00b0,0x00b1,0x00b2,0x00b3,0x00b4,0x00b5,0x00b6,0x00b7,
    0x00b8,0x00b9,0x00ba,0x00bb,0x00bc,0x00bd,0x00be,0x00bf,
    0x00c0,0x00c1,0x00c2,0x00c3,0x00c4,0x00c5,0x00c6,0x00c7,
    0x00c8,0x00c9,0x00ca,0x00cb,0x00cc,0x00cd,0x00ce,0x00cf,
    0x00d0,0x00d1,0x00d2,0x00d3,0x00d4,0x00d5,0x00d6,0x00d7,
    0x00d8,0x00d9,0x00da,0x00db,0x00dc,0x00dd,0x00de,0x00df,
    0x00e0,0x00e1,0x00e2,0x00e3,0x00e4,0x00e5,0x00e6,0x00e7,
    0x00e8,0x00e9,0x00ea,0x00eb,0x00ec,0x00ed,0x00ee,0x00ef,
    0x00f0,0x00f1,0x00f2,0x00f3,0x00f4,0x00f5,0x00f6,0x00f7,
    0x00f8,0x00f9,0x00fa,0x00fb,0x00fc,0x00fd,0x00fe,0x00ff,
};
static const u16 kCp1256High[128] = {
    0x20ac,0x067e,0x201a,0x0192,0x201e,0x2026,0x2020,0x2021,
    0x02c6,0x2030,0x0679,0x2039,0x0152,0x0686,0x0698,0x0688,
    0x06af,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,
    0x06a9,0x2122,0x0691,0x203a,0x0153,0x200c,0x200d,0x06ba,
    0x00a0,0x060c,0x00a2,0x00a3,0x00a4,0x00a5,0x00a6,0x00a7,
    0x00a8,0x00a9,0x06be,0x00ab,0x00ac,0x00ad,0x00ae,0x00af,
    0x00b0,0x00b1,0x00b2,0x00b3,0x00b4,0x00b5,0x00b6,0x00b7,
    0x00b8,0x00b9,0x061b,0x00bb,0x00bc,0x00bd,0x00be,0x061f,
    0x06c1,0x0621,0x0622,0x0623,0x0624,0x0625,0x0626,0x0627,
    0x0628,0x0629,0x062a,0x062b,0x062c,0x062d,0x062e,0x062f,
    0x0630,0x0631,0x0632,0x0633,0x0634,0x0635,0x0636,0x00d7,
    0x0637,0x0638,0x0639,0x063a,0x0640,0x0641,0x0642,0x0643,
    0x00e0,0x0644,0x00e2,0x0645,0x0646,0x0647,0x0648,0x00e7,
    0x00e8,0x00e9,0x00ea,0x00eb,0x0649,0x064a,0x00ee,0x00ef,
    0x064b,0x064c,0x064d,0x064e,0x00f4,0x064f,0x0650,0x00f7,
    0x0651,0x00f9,0x0652,0x00fb,0x00fc,0x200e,0x200f,0x06d2,
};

static const u16 kCp437High[128] = {
    0x00c7,0x00fc,0x00e9,0x00e2,0x00e4,0x00e0,0x00e5,0x00e7,
    0x00ea,0x00eb,0x00e8,0x00ef,0x00ee,0x00ec,0x00c4,0x00c5,
    0x00c9,0x00e6,0x00c6,0x00f4,0x00f6,0x00f2,0x00fb,0x00f9,
    0x00ff,0x00d6,0x00dc,0x00a2,0x00a3,0x00a5,0x20a7,0x0192,
    0x00e1,0x00ed,0x00f3,0x00fa,0x00f1,0x00d1,0x00aa,0x00ba,
    0x00bf,0x2310,0x00ac,0x00bd,0x00bc,0x00a1,0x00ab,0x00bb,
    0x2591,0x2592,0x2593,0x2502,0x2524,0x2561,0x2562,0x2556,
    0x2555,0x2563,0x2551,0x2557,0x255d,0x255c,0x255b,0x2510,
    0x2514,0x2534,0x252c,0x251c,0x2500,0x253c,0x255e,0x255f,
    0x255a,0x2554,0x2569,0x2566,0x2560,0x2550,0x256c,0x2567,
    0x2568,0x2564,0x2565,0x2559,0x2558,0x2552,0x2553,0x256b,
    0x256a,0x2518,0x250c,0x2588,0x2584,0x258c,0x2590,0x2580,
    0x03b1,0x00df,0x0393,0x03c0,0x03a3,0x03c3,0x00b5,0x03c4,
    0x03a6,0x0398,0x03a9,0x03b4,0x221e,0x03c6,0x03b5,0x2229,
    0x2261,0x00b1,0x2265,0x2264,0x2320,0x2321,0x00f7,0x2248,
    0x00b0,0x2219,0x00b7,0x221a,0x207f,0x00b2,0x25a0,0x00a0,
};
static const u16 kCp1253High[128] = {
    0x20ac,0x0081,0x201a,0x0192,0x201e,0x2026,0x2020,0x2021,
    0x0088,0x2030,0x008a,0x2039,0x008c,0x008d,0x008e,0x008f,
    0x0090,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,
    0x0098,0x2122,0x009a,0x203a,0x009c,0x009d,0x009e,0x009f,
    0x00a0,0x0385,0x0386,0x00a3,0x00a4,0x00a5,0x00a6,0x00a7,
    0x00a8,0x00a9,0x00aa,0x00ab,0x00ac,0x00ad,0x00ae,0x2015,
    0x00b0,0x00b1,0x00b2,0x00b3,0x0384,0x00b5,0x00b6,0x00b7,
    0x0388,0x0389,0x038a,0x00bb,0x038c,0x00bd,0x038e,0x038f,
    0x0390,0x0391,0x0392,0x0393,0x0394,0x0395,0x0396,0x0397,
    0x0398,0x0399,0x039a,0x039b,0x039c,0x039d,0x039e,0x039f,
    0x03a0,0x03a1,0x00d2,0x03a3,0x03a4,0x03a5,0x03a6,0x03a7,
    0x03a8,0x03a9,0x03aa,0x03ab,0x03ac,0x03ad,0x03ae,0x03af,
    0x03b0,0x03b1,0x03b2,0x03b3,0x03b4,0x03b5,0x03b6,0x03b7,
    0x03b8,0x03b9,0x03ba,0x03bb,0x03bc,0x03bd,0x03be,0x03bf,
    0x03c0,0x03c1,0x03c2,0x03c3,0x03c4,0x03c5,0x03c6,0x03c7,
    0x03c8,0x03c9,0x03ca,0x03cb,0x03cc,0x03cd,0x03ce,0x00ff,
};
static const u16 kCp1254High[128] = {
    0x20ac,0x0081,0x201a,0x0192,0x201e,0x2026,0x2020,0x2021,
    0x02c6,0x2030,0x0160,0x2039,0x0152,0x008d,0x008e,0x008f,
    0x0090,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,
    0x02dc,0x2122,0x0161,0x203a,0x0153,0x009d,0x009e,0x0178,
    0x00a0,0x00a1,0x00a2,0x00a3,0x00a4,0x00a5,0x00a6,0x00a7,
    0x00a8,0x00a9,0x00aa,0x00ab,0x00ac,0x00ad,0x00ae,0x00af,
    0x00b0,0x00b1,0x00b2,0x00b3,0x00b4,0x00b5,0x00b6,0x00b7,
    0x00b8,0x00b9,0x00ba,0x00bb,0x00bc,0x00bd,0x00be,0x00bf,
    0x00c0,0x00c1,0x00c2,0x00c3,0x00c4,0x00c5,0x00c6,0x00c7,
    0x00c8,0x00c9,0x00ca,0x00cb,0x00cc,0x00cd,0x00ce,0x00cf,
    0x011e,0x00d1,0x00d2,0x00d3,0x00d4,0x00d5,0x00d6,0x00d7,
    0x00d8,0x00d9,0x00da,0x00db,0x00dc,0x0130,0x015e,0x00df,
    0x00e0,0x00e1,0x00e2,0x00e3,0x00e4,0x00e5,0x00e6,0x00e7,
    0x00e8,0x00e9,0x00ea,0x00eb,0x00ec,0x00ed,0x00ee,0x00ef,
    0x011f,0x00f1,0x00f2,0x00f3,0x00f4,0x00f5,0x00f6,0x00f7,
    0x00f8,0x00f9,0x00fa,0x00fb,0x00fc,0x0131,0x015f,0x00ff,
};
static const u16 kCp1255High[128] = {
    0x20ac,0x0081,0x201a,0x0192,0x201e,0x2026,0x2020,0x2021,
    0x02c6,0x2030,0x008a,0x2039,0x008c,0x008d,0x008e,0x008f,
    0x0090,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,
    0x02dc,0x2122,0x009a,0x203a,0x009c,0x009d,0x009e,0x009f,
    0x00a0,0x00a1,0x00a2,0x00a3,0x20aa,0x00a5,0x00a6,0x00a7,
    0x00a8,0x00a9,0x00d7,0x00ab,0x00ac,0x00ad,0x00ae,0x00af,
    0x00b0,0x00b1,0x00b2,0x00b3,0x00b4,0x00b5,0x00b6,0x00b7,
    0x00b8,0x00b9,0x00f7,0x00bb,0x00bc,0x00bd,0x00be,0x00bf,
    0x05b0,0x05b1,0x05b2,0x05b3,0x05b4,0x05b5,0x05b6,0x05b7,
    0x05b8,0x05b9,0x00ca,0x05bb,0x05bc,0x05bd,0x05be,0x05bf,
    0x05c0,0x05c1,0x05c2,0x05c3,0x05f0,0x05f1,0x05f2,0x05f3,
    0x05f4,0x00d9,0x00da,0x00db,0x00dc,0x00dd,0x00de,0x00df,
    0x05d0,0x05d1,0x05d2,0x05d3,0x05d4,0x05d5,0x05d6,0x05d7,
    0x05d8,0x05d9,0x05da,0x05db,0x05dc,0x05dd,0x05de,0x05df,
    0x05e0,0x05e1,0x05e2,0x05e3,0x05e4,0x05e5,0x05e6,0x05e7,
    0x05e8,0x05e9,0x05ea,0x00fb,0x00fc,0x200e,0x200f,0x00ff,
};
static const u16 kCp1257High[128] = {
    0x20ac,0x0081,0x201a,0x0083,0x201e,0x2026,0x2020,0x2021,
    0x0088,0x2030,0x008a,0x2039,0x008c,0x00a8,0x02c7,0x00b8,
    0x0090,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,
    0x0098,0x2122,0x009a,0x203a,0x009c,0x00af,0x02db,0x009f,
    0x00a0,0x00a1,0x00a2,0x00a3,0x00a4,0x00a5,0x00a6,0x00a7,
    0x00d8,0x00a9,0x0156,0x00ab,0x00ac,0x00ad,0x00ae,0x00c6,
    0x00b0,0x00b1,0x00b2,0x00b3,0x00b4,0x00b5,0x00b6,0x00b7,
    0x00f8,0x00b9,0x0157,0x00bb,0x00bc,0x00bd,0x00be,0x00e6,
    0x0104,0x012e,0x0100,0x0106,0x00c4,0x00c5,0x0118,0x0112,
    0x010c,0x00c9,0x0179,0x0116,0x0122,0x0136,0x012a,0x013b,
    0x0160,0x0143,0x0145,0x00d3,0x014c,0x00d5,0x00d6,0x00d7,
    0x0172,0x0141,0x015a,0x016a,0x00dc,0x017b,0x017d,0x00df,
    0x0105,0x012f,0x0101,0x0107,0x00e4,0x00e5,0x0119,0x0113,
    0x010d,0x00e9,0x017a,0x0117,0x0123,0x0137,0x012b,0x013c,
    0x0161,0x0144,0x0146,0x00f3,0x014d,0x00f5,0x00f6,0x00f7,
    0x0173,0x0142,0x015b,0x016b,0x00fc,0x017c,0x017e,0x02d9,
};
static const u16 kCp1258High[128] = {
    0x20ac,0x0081,0x201a,0x0192,0x201e,0x2026,0x2020,0x2021,
    0x02c6,0x2030,0x008a,0x2039,0x0152,0x008d,0x008e,0x008f,
    0x0090,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,
    0x02dc,0x2122,0x009a,0x203a,0x0153,0x009d,0x009e,0x0178,
    0x00a0,0x00a1,0x00a2,0x00a3,0x00a4,0x00a5,0x00a6,0x00a7,
    0x00a8,0x00a9,0x00aa,0x00ab,0x00ac,0x00ad,0x00ae,0x00af,
    0x00b0,0x00b1,0x00b2,0x00b3,0x00b4,0x00b5,0x00b6,0x00b7,
    0x00b8,0x00b9,0x00ba,0x00bb,0x00bc,0x00bd,0x00be,0x00bf,
    0x00c0,0x00c1,0x00c2,0x0102,0x00c4,0x00c5,0x00c6,0x00c7,
    0x00c8,0x00c9,0x00ca,0x00cb,0x0300,0x00cd,0x00ce,0x00cf,
    0x0110,0x00d1,0x0309,0x00d3,0x00d4,0x01a0,0x00d6,0x00d7,
    0x00d8,0x00d9,0x00da,0x00db,0x00dc,0x01af,0x0303,0x00df,
    0x00e0,0x00e1,0x00e2,0x0103,0x00e4,0x00e5,0x00e6,0x00e7,
    0x00e8,0x00e9,0x00ea,0x00eb,0x0301,0x00ed,0x00ee,0x00ef,
    0x0111,0x00f1,0x0323,0x00f3,0x00f4,0x01a1,0x00f6,0x00f7,
    0x00f8,0x00f9,0x00fa,0x00fb,0x00fc,0x01b0,0x20ab,0x00ff,
};

const u16* code_page_table(u32 codepage) {
    switch (codepage) {
    case 437:  return kCp437High;
    case 1250: return kCp1250High;
    case 1251: return kCp1251High;
    case 1252: return kCp1252High;
    case 1253: return kCp1253High;
    case 1254: return kCp1254High;
    case 1255: return kCp1255High;
    case 1256: return kCp1256High;
    case 1257: return kCp1257High;
    case 1258: return kCp1258High;
    default: return nullptr;
    }
}

bool valid_cp(u32 cp) { return cp <= 0x10ffffu; }

utf8proc_int32_t as_utf8proc(u32 cp) { return (utf8proc_int32_t)cp; }

utf8proc_category_t category(u32 cp) {
    if (!valid_cp(cp))
        return UTF8PROC_CATEGORY_CN;
    return utf8proc_category(as_utf8proc(cp));
}

// Custom utf8proc mapping that applies the requested simple case mapping
// before normalization, the way FoldString combines case and normalization.
utf8proc_int32_t map_case(utf8proc_int32_t cp, void* data) {
    u32 flags = *(const u32*)data;
    u32 out = (u32)cp;
    if (flags & kLower)
        out = to_lower(out);
    if (flags & kUpper)
        out = to_upper(out);
    return (utf8proc_int32_t)out;
}

// True when the buffer contains an unpaired surrogate. utf8proc rejects such
// input, and so does Windows: both report the string as invalid rather than
// silently replacing the unit.
bool has_unpaired_surrogate(const u16* src, i32 len) {
    for (i32 i = 0; i < len; ++i) {
        u16 c = src[i];
        if (c >= 0xd800 && c <= 0xdbff) {
            if (i + 1 >= len || src[i + 1] < 0xdc00 || src[i + 1] > 0xdfff)
                return true;
            ++i;
        } else if (c >= 0xdc00 && c <= 0xdfff) {
            return true;
        }
    }
    return false;
}

i32 map_normalized(const u16* src, i32 len, u16* dst, i32 cap, u32 flags) {
    if (has_unpaired_surrogate(src, len))
        return -1;
    unsigned options = UTF8PROC_STABLE;
    if (flags & kCompat)
        options |= UTF8PROC_COMPAT;
    options |= (flags & kCompose) ? UTF8PROC_COMPOSE : UTF8PROC_DECOMPOSE;

    i32 utf8_len = utf16_to_utf8(src, len, nullptr, 0);
    char* input = (char*)malloc((usize)utf8_len + 1);
    if (!input)
        return -1;
    utf16_to_utf8(src, len, input, utf8_len + 1);

    utf8proc_uint8_t* output = nullptr;
    u32 custom_flags = flags & (kLower | kUpper);
    utf8proc_ssize_t mapped = utf8proc_map_custom(
        (const utf8proc_uint8_t*)input, (utf8proc_ssize_t)utf8_len, &output,
        options, custom_flags ? map_case : nullptr, &custom_flags);
    free(input);
    if (mapped < 0)
        return -1;

    i32 need = utf8_to_utf16((const char*)output, (i32)mapped, dst, cap);
    utf8proc_free(output);
    return need;
}

} // namespace

i32 units_at(const u16* s, i32 len, i32 i) {
    if (!s || i < 0 || i >= len)
        return 0;
    u16 c = s[i];
    if (c >= 0xd800 && c <= 0xdbff && i + 1 < len) {
        u16 t = s[i + 1];
        if (t >= 0xdc00 && t <= 0xdfff)
            return 2;
    }
    return 1;
}

u32 cp_at(const u16* s, i32 len, i32 i, i32* units) {
    if (!s || i < 0 || i >= len) {
        if (units)
            *units = 0;
        return 0;
    }
    u16 c = s[i];
    if (c >= 0xd800 && c <= 0xdbff && i + 1 < len) {
        u16 t = s[i + 1];
        if (t >= 0xdc00 && t <= 0xdfff) {
            if (units)
                *units = 2;
            return 0x10000u + (((u32)c - 0xd800u) << 10) + ((u32)t - 0xdc00u);
        }
    }
    if (units)
        *units = 1;
    return c;
}

i32 encode(u32 cp, u16* dst) {
    if (cp >= 0x10000u && cp <= 0x10ffffu) {
        cp -= 0x10000u;
        dst[0] = (u16)(0xd800u + (cp >> 10));
        dst[1] = (u16)(0xdc00u + (cp & 0x3ffu));
        return 2;
    }
    dst[0] = (u16)(cp > 0xffffu ? 0xfffd : cp);
    return 1;
}

u32 to_lower(u32 cp) {
    if (cp < 0x80)
        return (cp >= 'A' && cp <= 'Z') ? cp + ('a' - 'A') : cp;
    if (!valid_cp(cp))
        return cp;
    return (u32)utf8proc_tolower(as_utf8proc(cp));
}

u32 to_upper(u32 cp) {
    if (cp < 0x80)
        return (cp >= 'a' && cp <= 'z') ? cp - ('a' - 'A') : cp;
    if (!valid_cp(cp))
        return cp;
    return (u32)utf8proc_toupper(as_utf8proc(cp));
}

bool is_upper(u32 cp) {
    if (cp < 0x80)
        return cp >= 'A' && cp <= 'Z';
    return valid_cp(cp) && utf8proc_isupper(as_utf8proc(cp)) != 0;
}

bool is_lower(u32 cp) {
    if (cp < 0x80)
        return cp >= 'a' && cp <= 'z';
    return valid_cp(cp) && utf8proc_islower(as_utf8proc(cp)) != 0;
}

bool is_alpha(u32 cp) {
    if (cp < 0x80)
        return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z');
    switch (category(cp)) {
    case UTF8PROC_CATEGORY_LU:
    case UTF8PROC_CATEGORY_LL:
    case UTF8PROC_CATEGORY_LT:
    case UTF8PROC_CATEGORY_LM:
    case UTF8PROC_CATEGORY_LO:
        return true;
    default:
        return false;
    }
}

bool is_digit(u32 cp) {
    if (cp < 0x80)
        return cp >= '0' && cp <= '9';
    return category(cp) == UTF8PROC_CATEGORY_ND;
}

bool is_space(u32 cp) {
    // Win32 counts the C whitespace set plus the Unicode space/line/paragraph separators.
    if (cp == ' ' || (cp >= 0x09 && cp <= 0x0d))
        return true;
    if (cp == 0x85 || cp == 0xa0)
        return true;
    utf8proc_category_t cat = category(cp);
    return cat == UTF8PROC_CATEGORY_ZS || cat == UTF8PROC_CATEGORY_ZL ||
           cat == UTF8PROC_CATEGORY_ZP;
}

bool is_punct(u32 cp) {
    if (cp < 0x80)
        return (cp >= '!' && cp <= '/') || (cp >= ':' && cp <= '@') ||
               (cp >= '[' && cp <= '`') || (cp >= '{' && cp <= '~');
    switch (category(cp)) {
    case UTF8PROC_CATEGORY_PC:
    case UTF8PROC_CATEGORY_PD:
    case UTF8PROC_CATEGORY_PS:
    case UTF8PROC_CATEGORY_PE:
    case UTF8PROC_CATEGORY_PI:
    case UTF8PROC_CATEGORY_PF:
    case UTF8PROC_CATEGORY_PO:
        return true;
    default:
        return false;
    }
}

bool is_cntrl(u32 cp) {
    if (cp < 0x20 || cp == 0x7f)
        return true;
    return category(cp) == UTF8PROC_CATEGORY_CC;
}

bool is_xdigit(u32 cp) {
    return (cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'F') ||
           (cp >= 'a' && cp <= 'f');
}

i32 map(const u16* src, i32 len, u16* dst, i32 cap, u32 flags) {
    if (!src || len < 0)
        return -1;
    if (flags & (kCompose | kDecompose | kCompat))
        return map_normalized(src, len, dst, cap, flags);

    i32 out = 0;
    for (i32 i = 0; i < len;) {
        i32 units = 1;
        u32 cp = cp_at(src, len, i, &units);
        i += units;
        if (flags & kLower)
            cp = to_lower(cp);
        if (flags & kUpper)
            cp = to_upper(cp);
        u16 encoded[2];
        i32 n = encode(cp, encoded);
        if (dst && out + n <= cap)
            memcpy(dst + out, encoded, (usize)n * sizeof(u16));
        out += n;
    }
    return out;
}

bool codepage_is_single_byte(u32 codepage) {
    return codepage == 28591 || codepage == 20127 || code_page_table(codepage) != nullptr;
}

u16 codepage_to_wide(u32 codepage, u8 byte) {
    if (byte < 0x80)
        return byte;
    if (codepage == 28591)
        return byte;
    if (codepage == 20127)
        return (u16)(byte & 0x7fu);
    const u16* table = code_page_table(codepage);
    return table ? table[byte - 0x80] : byte;
}

i32 wide_to_codepage(u32 codepage, u16 unit) {
    if (unit < 0x80)
        return unit;
    if (codepage == 28591)
        return unit <= 0xff ? (i32)unit : -1;
    if (codepage == 20127)
        return -1;
    const u16* table = code_page_table(codepage);
    if (!table)
        return -1;
    for (i32 i = 0; i < 128; ++i) {
        if (table[i] == unit)
            return i + 0x80;
    }
    return -1;
}

i32 cp932_to_utf16(const char* src, i32 src_len, u16* dst, i32 cap, bool err_invalid) {
    if (!src || src_len < 0)
        return err_invalid ? -1 : 0;
    i32 out = 0;
    for (i32 i = 0; i < src_len; ++i) {
        u8 b = (u8)src[i];
        u16 w = 0xfffd;
        if (b < 0x80) {
            w = b;
        } else if (b >= 0xa1 && b <= 0xdf) {
            w = (u16)(0xff61u + (b - 0xa1u));
        } else if ((b >= 0x81 && b <= 0x9f) || (b >= 0xe0 && b <= 0xfc)) {
            if (i + 1 >= src_len) {
                if (err_invalid)
                    return -1;
                w = 0xfffd;
            } else {
                u8 t = (u8)src[i + 1];
                u32 lead_idx = (b <= 0x9f) ? (u32)(b - 0x81) : (u32)(b - 0xe0 + 31);
                u32 trail_idx = kCp932TrailCount;
                if (t >= 0x40 && t <= 0x7e)
                    trail_idx = (u32)(t - 0x40);
                else if (t >= 0x80 && t <= 0xfc)
                    trail_idx = (u32)(t - 0x80 + 63);
                if (trail_idx < kCp932TrailCount) {
                    ++i;
                    u16 mapped = kCp932ToUni[lead_idx * kCp932TrailCount + trail_idx];
                    if (mapped) {
                        w = mapped;
                    } else {
                        if (err_invalid)
                            return -1;
                        w = 0xfffd;
                    }
                } else {
                    // Out-of-range trail byte (e.g. NUL or ASCII): do not consume it.
                    if (err_invalid)
                        return -1;
                    w = 0xfffd;
                }
            }
        } else {
            if (err_invalid)
                return -1;
            w = 0xfffd;
        }
        if (dst && out < cap)
            dst[out] = w;
        ++out;
    }
    return out;
}

i32 utf16_to_cp932(const u16* src, i32 src_len, char* dst, i32 cap,
                   const char* def_char, bool* used_def) {
    if (!src || src_len < 0) {
        if (used_def)
            *used_def = false;
        return 0;
    }
    u8 def = def_char ? (u8)*def_char : (u8)'?';
    bool any_def = false;
    i32 out = 0;
    for (i32 i = 0; i < src_len; ++i) {
        u16 u = src[i];
        if (u < 0x80) {
            if (dst && out < cap)
                dst[out] = (char)u;
            ++out;
            continue;
        }
        if (u >= 0xff61 && u <= 0xff9f) {
            if (dst && out < cap)
                dst[out] = (char)(u8)(0xa1u + (u - 0xff61u));
            ++out;
            continue;
        }
        // Binary search kCp932Rev (sorted by uni).
        u32 lo = 0, hi = kCp932RevCount;
        u16 sjis = 0;
        while (lo < hi) {
            u32 mid = lo + (hi - lo) / 2;
            u16 k = kCp932Rev[mid].uni;
            if (k == u) {
                sjis = kCp932Rev[mid].sjis;
                break;
            }
            if (k < u)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (sjis) {
            if (dst && out + 1 < cap) {
                dst[out] = (char)(u8)(sjis >> 8);
                dst[out + 1] = (char)(u8)(sjis & 0xff);
            }
            out += 2;
        } else {
            // Skip low surrogate of a non-BMP pair so one unmappable code point
            // produces one default byte.
            if (u >= 0xd800 && u <= 0xdbff && i + 1 < src_len &&
                src[i + 1] >= 0xdc00 && src[i + 1] <= 0xdfff)
                ++i;
            any_def = true;
            if (dst && out < cap)
                dst[out] = (char)def;
            ++out;
        }
    }
    if (used_def)
        *used_def = any_def;
    return out;
}

static u32 next_utf8_cp(const char** pp) {
    const u8* p = (const u8*)*pp;
    u8 c = *p++;
    u32 cp;
    u32 min_cp = 0;
    int extra = 0;
    if (c < 0x80) cp = c;
    else if (c >= 0xc2 && c <= 0xdf) { cp = c & 0x1f; extra = 1; min_cp = 0x80; }
    else if (c >= 0xe0 && c <= 0xef) { cp = c & 0x0f; extra = 2; min_cp = 0x800; }
    else if (c >= 0xf0 && c <= 0xf4) { cp = c & 0x07; extra = 3; min_cp = 0x10000; }
    else { *pp = (const char*)p; return 0xfffd; }
    for (int k = 0; k < extra; ++k) {
        u8 cc = *p;
        if ((cc & 0xc0) != 0x80) {
            *pp = (const char*)p;
            return 0xfffd;
        }
        ++p;
        cp = (cp << 6) | (cc & 0x3f);
    }
    *pp = (const char*)p;
    if (cp < min_cp || cp > 0x10ffffu || (cp >= 0xd800u && cp <= 0xdfffu))
        return 0xfffd;
    return cp;
}

bool utf8_iequals(const char* a, const char* b) {
    if (!a || !b)
        return a == b;
    while (*a && *b) {
        u32 ca = to_lower(next_utf8_cp(&a));
        u32 cb = to_lower(next_utf8_cp(&b));
        if (ca != cb)
            return false;
    }
    return *a == 0 && *b == 0;
}

namespace {

bool is_mark(u32 cp) {
    switch (category(cp)) {
    case UTF8PROC_CATEGORY_MN:
    case UTF8PROC_CATEGORY_MC:
    case UTF8PROC_CATEGORY_ME:
        return true;
    default:
        return false;
    }
}

bool is_symbol(u32 cp) {
    switch (category(cp)) {
    case UTF8PROC_CATEGORY_SM:
    case UTF8PROC_CATEGORY_SC:
    case UTF8PROC_CATEGORY_SK:
    case UTF8PROC_CATEGORY_SO:
        return true;
    default:
        return false;
    }
}

// NORM_IGNOREWIDTH: halfwidth and fullwidth forms of the same character share
// a weight. Fullwidth ASCII maps by a constant offset and the ideographic space
// folds to an ordinary space; halfwidth katakana is handled in the walker,
// where its compatibility decomposition (into fullwidth kana plus marks) is
// available.
u32 fold_width(u32 cp) {
    if (cp >= 0xff01 && cp <= 0xff5e)
        return cp - 0xfee0;
    if (cp == 0x3000)
        return ' ';
    return cp;
}

// NORM_IGNORESYMBOLS drops symbols; word sort (everything except
// SORT_STRINGSORT) also drops punctuation, which is what Windows does for
// "co-op" vs "coop". SORT_STRINGSORT keeps punctuation as weighted.
bool ignorable(u32 cp, u32 flags) {
    if (is_mark(cp))
        return true;
    if ((is_symbol(cp) || is_punct(cp)) && (flags & kCollateIgnoreSymbols))
        return true;
    if (is_punct(cp) && !(flags & kCollateStringSort))
        return true;
    return false;
}

// NORM_IGNOREKANATYPE: hiragana and katakana sort together. Katakana is the
// unifying form, and the two blocks are offset by 0x60 for the letters.
u32 fold_kana(u32 cp) {
    if (cp >= 0x3041 && cp <= 0x3096)
        return cp + 0x60;
    if (cp >= 0x309d && cp <= 0x309f)
        return cp + 0x60;
    return cp;
}

// Collation key bytes. Weights are encoded as six nibbles in 0x10..0x1f, so
// every weight byte is above the 0x01/0x02 level markers and well above the
// NUL terminator, and lexicographic byte order matches numeric weight order.
struct KeySink {
    u8* dst;
    i32 cap;
    i32 pos;

    void raw(u8 byte) {
        if (dst && pos < cap)
            dst[pos] = byte;
        ++pos;
    }

    void weight(u32 value) {
        for (int shift = 20; shift >= 0; shift -= 4)
            raw((u8)(0x10 | ((value >> shift) & 0x0f)));
    }
};

// Walks a UTF-16 string in canonical order: a starter followed by its combining
// marks, the marks ordered by combining class. Decomposition happens one source
// character at a time into fixed stack buffers, so nothing is allocated no
// matter how long the string is. A cluster with more than kClusterCap marks is
// split into more clusters, which keeps the walk deterministic.
class CollationWalker {
public:
    CollationWalker(const u16* src, i32 len, u32 flags)
        : src_(src), len_(len), flags_(flags) {}

    bool next(u32* cp) {
        if (cluster_pos_ >= cluster_len_ && !load_cluster())
            return false;
        *cp = cluster_[cluster_pos_++];
        return true;
    }

private:
    static constexpr i32 kDecomposeCap = 16;
    static constexpr i32 kClusterCap = 64;

    // Pulls the next source character, decomposed (and width/kana folded) into
    // pending_. Returns false at the end of the string.
    bool fill_pending() {
        pending_len_ = pending_pos_ = 0;
        while (pos_ < len_) {
            i32 units = 1;
            u32 cp = cp_at(src_, len_, pos_, &units);
            pos_ += units;
            i32 n;
            if ((flags_ & kCollateIgnoreWidth) && cp >= 0xff61 && cp <= 0xff9f) {
                // Halfwidth katakana: the compatibility decomposition gives the
                // fullwidth kana, plus a combining mark for voiced forms.
                n = (i32)utf8proc_decompose_char(
                    (utf8proc_int32_t)cp, (utf8proc_int32_t*)pending_, kDecomposeCap,
                    UTF8PROC_COMPAT | UTF8PROC_DECOMPOSE, nullptr);
            } else {
                if (flags_ & kCollateIgnoreWidth)
                    cp = fold_width(cp);
                n = (i32)utf8proc_decompose_char(
                    (utf8proc_int32_t)cp, (utf8proc_int32_t*)pending_, kDecomposeCap,
                    UTF8PROC_DECOMPOSE, nullptr);
            }
            if (n <= 0)
                continue;
            if (n > kDecomposeCap) {
                pending_[0] = cp;
                n = 1;
            }
            if (flags_ & kCollateIgnoreKanaType) {
                for (i32 i = 0; i < n; ++i)
                    pending_[i] = fold_kana(pending_[i]);
            }
            pending_len_ = n;
            pending_pos_ = 0;
            return true;
        }
        return false;
    }

    bool load_cluster() {
        cluster_len_ = cluster_pos_ = 0;
        while (true) {
            if (pending_pos_ >= pending_len_ && !fill_pending())
                break;
            u32 cp = pending_[pending_pos_];
            if (!is_mark(cp) && cluster_len_ > 0)
                break; // the next cluster starts at this character
            if (cluster_len_ >= kClusterCap)
                break;
            cluster_[cluster_len_++] = cp;
            ++pending_pos_;
        }
        if (cluster_len_ == 0)
            return false;
        sort_marks();
        return true;
    }

    // Canonical ordering: a stable sort of the marks by combining class.
    void sort_marks() {
        i32 first = is_mark(cluster_[0]) ? 0 : 1;
        for (i32 i = first + 1; i < cluster_len_; ++i) {
            u32 cp = cluster_[i];
            i32 ccc = combining_class(cp);
            i32 j = i - 1;
            while (j >= first && combining_class(cluster_[j]) > ccc) {
                cluster_[j + 1] = cluster_[j];
                --j;
            }
            cluster_[j + 1] = cp;
        }
    }

    static i32 combining_class(u32 cp) {
        if (!valid_cp(cp))
            return 0;
        return utf8proc_get_property((utf8proc_int32_t)cp)->combining_class;
    }

    const u16* src_;
    i32 len_;
    u32 flags_;
    i32 pos_ = 0;
    u32 pending_[kDecomposeCap] = {};
    i32 pending_len_ = 0;
    i32 pending_pos_ = 0;
    u32 cluster_[kClusterCap] = {};
    i32 cluster_len_ = 0;
    i32 cluster_pos_ = 0;
};

// Next weight of one collation level, skipping what that level does not use.
bool next_weight(CollationWalker& walker, int level, u32 flags, u32* out) {
    u32 cp;
    while (walker.next(&cp)) {
        if (level == 2) {
            if (!is_mark(cp))
                continue;
            *out = cp;
            return true;
        }
        if (ignorable(cp, flags))
            continue;
        *out = level == 1 ? to_lower(cp) : (is_upper(cp) ? 1u : 0u);
        return true;
    }
    return false;
}

i32 compare_level(const u16* a, i32 alen, const u16* b, i32 blen, u32 flags,
                  int level) {
    CollationWalker wa(a, alen, flags);
    CollationWalker wb(b, blen, flags);
    while (true) {
        u32 ca = 0;
        u32 cb = 0;
        bool has_a = next_weight(wa, level, flags, &ca);
        bool has_b = next_weight(wb, level, flags, &cb);
        if (!has_a && !has_b)
            return 0;
        if (!has_a)
            return -1;
        if (!has_b)
            return 1;
        if (ca != cb)
            return ca < cb ? -1 : 1;
    }
}

} // namespace

i32 collation_key(const u16* src, i32 len, u8* dst, i32 cap, u32 flags) {
    if (!src || len < 0)
        return -1;
    KeySink sink{dst, cap, 0};
    bool ignore_case = (flags & kCollateIgnoreCase) != 0;
    bool ignore_space = (flags & kCollateIgnoreNonSpace) != 0;
    u32 cp;

    // Primary: folded characters, marks and ignorable punctuation dropped.
    CollationWalker primary(src, len, flags);
    while (primary.next(&cp)) {
        if (ignorable(cp, flags))
            continue;
        sink.weight(to_lower(cp));
    }
    sink.raw(0x01);

    // Secondary: combining marks, in canonical order.
    if (!ignore_space) {
        CollationWalker marks(src, len, flags);
        while (marks.next(&cp))
            if (is_mark(cp))
                sink.weight(cp);
    }
    sink.raw(0x01);

    // Tertiary: case, lowercase first.
    if (!ignore_case) {
        CollationWalker tertiary(src, len, flags);
        while (tertiary.next(&cp)) {
            if (ignorable(cp, flags))
                continue;
            sink.weight(is_upper(cp) ? 1u : 0u);
        }
    }
    sink.raw(0x02);
    sink.raw(0x00);
    return sink.pos;
}

i32 compare_collated(const u16* a, i32 alen, const u16* b, i32 blen, u32 flags) {
    if (!a || !b || alen < 0 || blen < 0)
        return compare_fold(a, alen, b, blen);
    i32 order = compare_level(a, alen, b, blen, flags, 1);
    if (order == 0 && !(flags & kCollateIgnoreNonSpace))
        order = compare_level(a, alen, b, blen, flags, 2);
    if (order == 0 && !(flags & kCollateIgnoreCase))
        order = compare_level(a, alen, b, blen, flags, 3);
    return order;
}

i32 compare_fold(const u16* a, i32 alen, const u16* b, i32 blen) {
    if (!a || alen < 0)
        alen = 0;
    if (!b || blen < 0)
        blen = 0;
    i32 i = 0;
    i32 j = 0;
    while (i < alen && j < blen) {
        i32 a_units = 1;
        i32 b_units = 1;
        u32 ca = to_lower(cp_at(a, alen, i, &a_units));
        u32 cb = to_lower(cp_at(b, blen, j, &b_units));
        i += a_units;
        j += b_units;
        if (ca != cb)
            return ca < cb ? -1 : 1;
    }
    if (i < alen)
        return 1;
    if (j < blen)
        return -1;
    return 0;
}

} // namespace unicode
