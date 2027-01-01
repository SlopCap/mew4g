#pragma once

#include "core/common.h"

using BOOL = i32;
using BYTE = u8;
using WORD = u16;
using DWORD = u32;
using UINT = u32;
using LONG = i32;
using ULONG = u32;
using LPVOID = void*;
using LPCVOID = const void*;
using LPCSTR = const char*;
using LPSTR = char*;
using LPCWSTR = const u16*;
using LPWSTR = u16*;
using LPDWORD = u32*;
using HMODULE = u32;
using HANDLE = u32;
using FARPROC = void*;
using SIZE_T = u32;
using ULONG_PTR = u32;

constexpr BOOL TRUE_ = 1;
constexpr BOOL FALSE_ = 0;

constexpr u32 INFINITE = 0xffffffffu;
constexpr u32 WAIT_OBJECT_0 = 0;
constexpr u32 WAIT_TIMEOUT = 258;
constexpr u32 WAIT_FAILED = 0xffffffffu;

constexpr u32 STD_INPUT_HANDLE = 0xfffffff6u;
constexpr u32 STD_OUTPUT_HANDLE = 0xfffffff5u;
constexpr u32 STD_ERROR_HANDLE = 0xfffffff4u;

constexpr u32 ERROR_SUCCESS = 0;
constexpr u32 ERROR_INVALID_FUNCTION = 1;
constexpr u32 ERROR_FILE_NOT_FOUND = 2;
constexpr u32 ERROR_PATH_NOT_FOUND = 3;
constexpr u32 ERROR_ACCESS_DENIED = 5;
constexpr u32 ERROR_INVALID_HANDLE = 6;
constexpr u32 ERROR_NOT_ENOUGH_MEMORY = 8;
constexpr u32 ERROR_INVALID_PARAMETER = 87;
constexpr u32 ERROR_DIR_NOT_EMPTY = 145;
constexpr u32 ERROR_NOT_OWNER = 288;
constexpr u32 ERROR_CALL_NOT_IMPLEMENTED = 120;
constexpr u32 ERROR_INSUFFICIENT_BUFFER = 122;
constexpr u32 ERROR_HANDLE_EOF = 38;
constexpr u32 ERROR_INVALID_WINDOW_HANDLE = 1400;
constexpr u32 ERROR_INVALID_THREAD_ID = 1444;
constexpr u32 ERROR_BUSY = 170;
constexpr u32 ERROR_MOD_NOT_FOUND = 126;
constexpr u32 ERROR_PROC_NOT_FOUND = 127;
constexpr u32 ERROR_INVALID_NAME = 123;
constexpr u32 ERROR_SEM_TIMEOUT = 121;
constexpr u32 ERROR_BROKEN_PIPE = 109;
constexpr u32 ERROR_PIPE_BUSY = 231;
constexpr u32 ERROR_NO_DATA = 232;
constexpr u32 ERROR_PIPE_NOT_CONNECTED = 233;
constexpr u32 ERROR_PIPE_CONNECTED = 535;
constexpr u32 ERROR_TOO_MANY_OPEN_FILES = 4;
constexpr u32 ERROR_OPERATION_ABORTED = 995;
constexpr u32 ERROR_IO_PENDING = 997;

constexpr u32 MEM_COMMIT = 0x1000;
constexpr u32 MEM_RESERVE = 0x2000;
constexpr u32 MEM_DECOMMIT = 0x4000;
constexpr u32 MEM_RELEASE = 0x8000;
constexpr u32 MEM_FREE = 0x10000;
constexpr u32 MEM_PRIVATE = 0x20000;
constexpr u32 MEM_RESET = 0x80000;

struct MEMORY_BASIC_INFORMATION {
    void* BaseAddress;
    void* AllocationBase;
    u32 AllocationProtect;
    u32 RegionSize;
    u32 State;
    u32 Protect;
    u32 Type;
};

constexpr u32 PAGE_NOACCESS = 0x01;
constexpr u32 PAGE_READONLY = 0x02;
constexpr u32 PAGE_READWRITE = 0x04;
constexpr u32 PAGE_WRITECOPY = 0x08;
constexpr u32 PAGE_EXECUTE = 0x10;
constexpr u32 PAGE_EXECUTE_READ = 0x20;
constexpr u32 PAGE_EXECUTE_READWRITE = 0x40;
constexpr u32 PAGE_EXECUTE_WRITECOPY = 0x80;
constexpr u32 PAGE_GUARD = 0x100;

constexpr u32 CP_ACP = 0;
constexpr u32 CP_UTF8 = 65001;

constexpr u32 GET_MODULE_HANDLE_EX_FLAG_PIN = 0x00000001;
constexpr u32 GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT = 0x00000002;
constexpr u32 GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS = 0x00000004;

constexpr u32 DLL_PROCESS_ATTACH = 1;
constexpr u32 DLL_THREAD_ATTACH = 2;
constexpr u32 DLL_THREAD_DETACH = 3;
constexpr u32 DLL_PROCESS_DETACH = 0;

constexpr u32 HEAP_NO_SERIALIZE = 0x00000001;
constexpr u32 HEAP_ZERO_MEMORY = 0x00000008;
constexpr u32 HEAP_REALLOC_IN_PLACE_ONLY = 0x00000010;

struct GUID {
    u32 Data1;
    u16 Data2;
    u16 Data3;
    u8 Data4[8];
};

struct FILETIME {
    u32 dwLowDateTime;
    u32 dwHighDateTime;
};

struct SYSTEM_INFO {
    union {
        u32 dwOemId;
        struct {
            u16 wProcessorArchitecture;
            u16 wReserved;
        };
    };
    u32 dwPageSize;
    void* lpMinimumApplicationAddress;
    void* lpMaximumApplicationAddress;
    u32 dwActiveProcessorMask;
    u32 dwNumberOfProcessors;
    u32 dwProcessorType;
    u32 dwAllocationGranularity;
    u16 wProcessorLevel;
    u16 wProcessorRevision;
};

// x86 GROUP_AFFINITY: 32-bit KAFFINITY, group number and three reserved words.
struct GROUP_AFFINITY {
    u32 Mask;
    u16 Group;
    u16 Reserved[3];
};
static_assert(sizeof(GROUP_AFFINITY) == 12, "GROUP_AFFINITY size");

int prot_from_win32(u32 protect);
u32 win32_from_prot(int prot);

struct POINT {
    i32 x;
    i32 y;
};

struct RECT {
    i32 left;
    i32 top;
    i32 right;
    i32 bottom;
};

struct WINDOWPLACEMENT {
    u32 length;
    u32 flags;
    u32 showCmd;
    POINT ptMinPosition;
    POINT ptMaxPosition;
    RECT rcNormalPosition;
};

struct MSG {
    u32 hwnd;
    u32 message;
    u32 wParam;
    u32 lParam;
    u32 time;
    POINT pt;
};

struct WNDCLASSA {
    u32 style;
    void* lpfnWndProc;
    i32 cbClsExtra;
    i32 cbWndExtra;
    u32 hInstance;
    u32 hIcon;
    u32 hCursor;
    u32 hbrBackground;
    const char* lpszMenuName;
    const char* lpszClassName;
};

struct WNDCLASSW {
    u32 style;
    void* lpfnWndProc;
    i32 cbClsExtra;
    i32 cbWndExtra;
    u32 hInstance;
    u32 hIcon;
    u32 hCursor;
    u32 hbrBackground;
    const u16* lpszMenuName;
    const u16* lpszClassName;
};

struct WNDCLASSEXA {
    u32 cbSize;
    u32 style;
    void* lpfnWndProc;
    i32 cbClsExtra;
    i32 cbWndExtra;
    u32 hInstance;
    u32 hIcon;
    u32 hCursor;
    u32 hbrBackground;
    const char* lpszMenuName;
    const char* lpszClassName;
    u32 hIconSm;
};

struct WNDCLASSEXW {
    u32 cbSize;
    u32 style;
    void* lpfnWndProc;
    i32 cbClsExtra;
    i32 cbWndExtra;
    u32 hInstance;
    u32 hIcon;
    u32 hCursor;
    u32 hbrBackground;
    const u16* lpszMenuName;
    const u16* lpszClassName;
    u32 hIconSm;
};

constexpr u32 WM_NULL = 0x0000;
constexpr u32 WM_CREATE = 0x0001;
constexpr u32 WM_DESTROY = 0x0002;
constexpr u32 WM_MOVE = 0x0003;
constexpr u32 WM_NCDESTROY = 0x0082;
constexpr u32 WM_SIZE = 0x0005;
constexpr u32 WM_ACTIVATE = 0x0006;
constexpr u32 WM_ACTIVATEAPP = 0x001c;
constexpr u32 WM_SETFOCUS = 0x0007;
constexpr u32 WM_KILLFOCUS = 0x0008;
constexpr u32 WM_ENABLE = 0x000a;
constexpr u32 WM_SETTEXT = 0x000c;
constexpr u32 WM_GETTEXT = 0x000d;
constexpr u32 WM_GETTEXTLENGTH = 0x000e;
constexpr u32 WM_PAINT = 0x000f;
constexpr u32 WM_CLOSE = 0x0010;
constexpr u32 WM_QUIT = 0x0012;
constexpr u32 WM_ERASEBKGND = 0x0014;
constexpr u32 WM_SHOWWINDOW = 0x0018;
constexpr u32 WM_SETCURSOR = 0x0020;
constexpr u32 HTCLIENT = 1;
constexpr u32 WM_KEYDOWN = 0x0100;
constexpr u32 WM_KEYUP = 0x0101;
constexpr u32 WM_CHAR = 0x0102;
constexpr u32 WM_DEADCHAR = 0x0103;
constexpr u32 WM_SYSCHAR = 0x0106;
constexpr u32 WM_SYSDEADCHAR = 0x0107;
constexpr u32 WM_SYSKEYDOWN = 0x0104;
constexpr u32 WM_SYSKEYUP = 0x0105;
constexpr u32 WM_INPUT = 0x00ff;
constexpr u32 WM_TIMER = 0x0113;
constexpr u32 WM_MOUSEMOVE = 0x0200;
constexpr u32 WM_LBUTTONDOWN = 0x0201;
constexpr u32 WM_MBUTTONDOWN = 0x0207;
constexpr u32 WM_MBUTTONUP = 0x0208;
constexpr u32 WM_XBUTTONDOWN = 0x020b;
constexpr u32 WM_XBUTTONUP = 0x020c;
constexpr u32 WM_MOUSEHWHEEL = 0x020e;
constexpr u32 WM_MOUSELEAVE = 0x02a3;
constexpr u32 WM_LBUTTONUP = 0x0202;
constexpr u32 WM_RBUTTONDOWN = 0x0204;
constexpr u32 WM_RBUTTONUP = 0x0205;
constexpr u32 WM_MOUSEWHEEL = 0x020a;
constexpr u32 WM_CAPTURECHANGED = 0x0215;
constexpr u32 WM_WINDOWPOSCHANGING = 0x0046;
constexpr u32 WM_WINDOWPOSCHANGED = 0x0047;
constexpr u32 WM_USER = 0x0400;

constexpr u32 WS_OVERLAPPED = 0x00000000;
constexpr u32 WS_POPUP = 0x80000000;
constexpr u32 WS_CHILD = 0x40000000;
constexpr u32 WS_MINIMIZE = 0x20000000;
constexpr u32 WS_VISIBLE = 0x10000000;
constexpr u32 WS_DISABLED = 0x08000000;
constexpr u32 WS_CLIPSIBLINGS = 0x04000000;
constexpr u32 WS_CLIPCHILDREN = 0x02000000;
constexpr u32 WS_MAXIMIZE = 0x01000000;
constexpr u32 WS_CAPTION = 0x00c00000;
constexpr u32 WS_BORDER = 0x00800000;
constexpr u32 WS_DLGFRAME = 0x00400000;
constexpr u32 WS_VSCROLL = 0x00200000;
constexpr u32 WS_HSCROLL = 0x00100000;
constexpr u32 WS_SYSMENU = 0x00080000;
constexpr u32 WS_THICKFRAME = 0x00040000;
constexpr u32 WS_OVERLAPPEDWINDOW = 0x00cf0000;

constexpr u32 SW_HIDE = 0;
constexpr u32 SW_SHOWNORMAL = 1;
constexpr u32 SW_SHOWMINIMIZED = 2;
constexpr u32 SW_SHOWMAXIMIZED = 3;
constexpr u32 SW_SHOWNOACTIVATE = 4;
constexpr u32 SW_SHOW = 5;
constexpr u32 SW_MINIMIZE = 6;
constexpr u32 SW_SHOWMINNOACTIVE = 7;
constexpr u32 SW_SHOWNA = 8;
constexpr u32 SW_RESTORE = 9;
constexpr u32 SW_DEFAULT = 10;
constexpr u32 SW_FORCEMINIMIZE = 11;

constexpr u32 PM_NOREMOVE = 0;
constexpr u32 PM_REMOVE = 1;

constexpr i32 SM_CXSCREEN = 0;
constexpr i32 SM_CYSCREEN = 1;

struct SIZE {
    i32 cx;
    i32 cy;
};

struct PAINTSTRUCT {
    u32 hdc;
    BOOL fErase;
    RECT rcPaint;
    BOOL fRestore;
    BOOL fIncUpdate;
    u8 rgbReserved[32];
};

struct TEXTMETRICA {
    i32 tmHeight;
    i32 tmAscent;
    i32 tmDescent;
    i32 tmInternalLeading;
    i32 tmExternalLeading;
    i32 tmAveCharWidth;
    i32 tmMaxCharWidth;
    i32 tmWeight;
    i32 tmOverhang;
    i32 tmDigitizedAspectX;
    i32 tmDigitizedAspectY;
    u8 tmFirstChar;
    u8 tmLastChar;
    u8 tmDefaultChar;
    u8 tmBreakChar;
    u8 tmItalic;
    u8 tmUnderlined;
    u8 tmStruckOut;
    u8 tmPitchAndFamily;
    u8 tmCharSet;
};

constexpr u32 ETO_GRAYED = 1;
constexpr u32 ETO_OPAQUE = 2;
constexpr u32 ETO_CLIPPED = 4;
constexpr u32 ETO_GLYPH_INDEX = 16;
constexpr u32 ETO_IGNORELANGUAGE = 0x1000;

constexpr u32 TA_NOUPDATECP = 0;
constexpr u32 TA_UPDATECP = 1;
constexpr u32 TA_LEFT = 0;
constexpr u32 TA_RIGHT = 2;
constexpr u32 TA_CENTER = 6;
constexpr u32 TA_TOP = 0;
constexpr u32 TA_BASELINE = 24;
constexpr u32 TA_BOTTOM = 8;

constexpr u32 TRANSPARENT = 1;
constexpr u32 OPAQUE = 2;

constexpr i32 DEFAULT_CHARSET = 1;
constexpr i32 ANSI_CHARSET = 0;
constexpr u32 FW_DONTCARE = 0;
constexpr u32 FW_NORMAL = 400;
constexpr u32 FW_BOLD = 700;

constexpr u32 DEFAULT_GUI_FONT = 17;
constexpr u32 WHITE_BRUSH = 0;
constexpr u32 BLACK_BRUSH = 4;
constexpr u32 NULL_BRUSH = 5;
constexpr u32 BLACK_PEN = 7;
constexpr u32 NULL_PEN = 8;

constexpr u32 SRCCOPY = 0x00CC0020;
constexpr u32 SRCPAINT = 0x00EE0086;
constexpr u32 SRCAND = 0x008800C6;
constexpr u32 SRCINVERT = 0x00660046;
constexpr u32 BLACKNESS = 0x00000042;
constexpr u32 WHITENESS = 0x00FF0062;

inline u32 RGB(u8 r, u8 g, u8 b) {
    return (u32)r | ((u32)g << 8) | ((u32)b << 16);
}

struct CRITICAL_SECTION {
    u32 DebugInfo;
    i32 LockCount;
    i32 RecursionCount;
    u32 OwningThread;
    u32 LockSemaphore;
    u32 SpinCount;
};

using LPTHREAD_START_ROUTINE = u32(MEW4GAPI*)(void*);

constexpr u32 CREATE_SUSPENDED = 0x00000004;
constexpr u32 STACK_SIZE_PARAM_IS_A_RESERVATION = 0x00010000;
constexpr u32 THREAD_PRIORITY_NORMAL = 0;
constexpr u32 WAIT_ABANDONED = 0x80;
constexpr u32 WAIT_ABANDONED_0 = 0x80;

struct SYSTEMTIME {
    u16 wYear;
    u16 wMonth;
    u16 wDayOfWeek;
    u16 wDay;
    u16 wHour;
    u16 wMinute;
    u16 wSecond;
    u16 wMilliseconds;
};

struct TIME_ZONE_INFORMATION {
    i32 Bias;
    u16 StandardName[32];
    SYSTEMTIME StandardDate;
    i32 StandardBias;
    u16 DaylightName[32];
    SYSTEMTIME DaylightDate;
    i32 DaylightBias;
};

struct WIN32_FIND_DATAA {
    u32 dwFileAttributes;
    FILETIME ftCreationTime;
    FILETIME ftLastAccessTime;
    FILETIME ftLastWriteTime;
    u32 nFileSizeHigh;
    u32 nFileSizeLow;
    u32 dwReserved0;
    u32 dwReserved1;
    char cFileName[260];
    char cAlternateFileName[14];
};

struct WIN32_FIND_DATAW {
    u32 dwFileAttributes;
    FILETIME ftCreationTime;
    FILETIME ftLastAccessTime;
    FILETIME ftLastWriteTime;
    u32 nFileSizeHigh;
    u32 nFileSizeLow;
    u32 dwReserved0;
    u32 dwReserved1;
    u16 cFileName[260];
    u16 cAlternateFileName[14];
};

struct LOGFONTA {
    i32 lfHeight;
    i32 lfWidth;
    i32 lfEscapement;
    i32 lfOrientation;
    i32 lfWeight;
    u8 lfItalic;
    u8 lfUnderline;
    u8 lfStrikeOut;
    u8 lfCharSet;
    u8 lfOutPrecision;
    u8 lfClipPrecision;
    u8 lfQuality;
    u8 lfPitchAndFamily;
    char lfFaceName[32];
};

struct LOGFONTW {
    i32 lfHeight;
    i32 lfWidth;
    i32 lfEscapement;
    i32 lfOrientation;
    i32 lfWeight;
    u8 lfItalic;
    u8 lfUnderline;
    u8 lfStrikeOut;
    u8 lfCharSet;
    u8 lfOutPrecision;
    u8 lfClipPrecision;
    u8 lfQuality;
    u8 lfPitchAndFamily;
    u16 lfFaceName[32];
};

struct GLYPHMETRICS {
    u32 gmBlackBoxX;
    u32 gmBlackBoxY;
    POINT gmptGlyphOrigin;
    i16 gmCellIncX;
    i16 gmCellIncY;
};

struct MAT2 {
    i16 eM11[2];
    i16 eM12[2];
    i16 eM21[2];
    i16 eM22[2];
};

constexpr u32 GGO_METRICS = 0;
constexpr u32 GGO_BITMAP = 1;
constexpr u32 GGO_NATIVE = 2;
constexpr u32 GGO_GRAY2_BITMAP = 4;
constexpr u32 GGO_GRAY4_BITMAP = 5;
constexpr u32 GGO_GRAY8_BITMAP = 6;
constexpr u32 GGO_GLYPH_INDEX = 128;
constexpr u32 GGI_MARK_NONEXISTING_GLYPHS = 1;

constexpr u32 DT_TOP = 0x0000;
constexpr u32 DT_LEFT = 0x0000;
constexpr u32 DT_CENTER = 0x0001;
constexpr u32 DT_RIGHT = 0x0002;
constexpr u32 DT_VCENTER = 0x0004;
constexpr u32 DT_BOTTOM = 0x0008;
constexpr u32 DT_WORDBREAK = 0x0010;
constexpr u32 DT_SINGLELINE = 0x0020;
constexpr u32 DT_EXPANDTABS = 0x0040;
constexpr u32 DT_NOCLIP = 0x0100;
constexpr u32 DT_CALCRECT = 0x0400;
constexpr u32 DT_NOPREFIX = 0x0800;
constexpr u32 DT_END_ELLIPSIS = 0x8000;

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

struct BITMAP {
    u32 bmType;
    i32 bmWidth;
    i32 bmHeight;
    u32 bmWidthBytes;
    u16 bmPlanes;
    u16 bmBitsPixel;
    void* bmBits;
};

constexpr u32 BI_RGB = 0;
constexpr u32 BI_BITFIELDS = 3;
constexpr u32 DIB_RGB_COLORS = 0;
constexpr u32 DIB_PAL_COLORS = 1;

struct WIN32_FILE_ATTRIBUTE_DATA {
    u32 dwFileAttributes;
    FILETIME ftCreationTime;
    FILETIME ftLastAccessTime;
    FILETIME ftLastWriteTime;
    u32 nFileSizeHigh;
    u32 nFileSizeLow;
};

struct BY_HANDLE_FILE_INFORMATION {
    u32 dwFileAttributes;
    FILETIME ftCreationTime;
    FILETIME ftLastAccessTime;
    FILETIME ftLastWriteTime;
    u32 dwVolumeSerialNumber;
    u32 nFileSizeHigh;
    u32 nFileSizeLow;
    u32 nNumberOfLinks;
    u32 nFileIndexHigh;
    u32 nFileIndexLow;
};

struct STARTUPINFOA {
    u32 cb;
    char* lpReserved;
    char* lpDesktop;
    char* lpTitle;
    u32 dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute;
    u32 dwFlags;
    u16 wShowWindow;
    u16 wReserved2;
    u8* lpReserved2;
    u32 hStdInput, hStdOutput, hStdError;
};

struct STARTUPINFOW {
    u32 cb;
    u16* lpReserved;
    u16* lpDesktop;
    u16* lpTitle;
    u32 dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute;
    u32 dwFlags;
    u16 wShowWindow;
    u16 wReserved2;
    u8* lpReserved2;
    u32 hStdInput, hStdOutput, hStdError;
};

struct OSVERSIONINFOA {
    u32 dwOSVersionInfoSize;
    u32 dwMajorVersion;
    u32 dwMinorVersion;
    u32 dwBuildNumber;
    u32 dwPlatformId;
    char szCSDVersion[128];
};

struct OSVERSIONINFOW {
    u32 dwOSVersionInfoSize;
    u32 dwMajorVersion;
    u32 dwMinorVersion;
    u32 dwBuildNumber;
    u32 dwPlatformId;
    u16 szCSDVersion[128];
};

struct OSVERSIONINFOEXA {
    u32 dwOSVersionInfoSize;
    u32 dwMajorVersion;
    u32 dwMinorVersion;
    u32 dwBuildNumber;
    u32 dwPlatformId;
    char szCSDVersion[128];
    u16 wServicePackMajor;
    u16 wServicePackMinor;
    u16 wSuiteMask;
    u8 wProductType;
    u8 wReserved;
};

struct OSVERSIONINFOEXW {
    u32 dwOSVersionInfoSize;
    u32 dwMajorVersion;
    u32 dwMinorVersion;
    u32 dwBuildNumber;
    u32 dwPlatformId;
    u16 szCSDVersion[128];
    u16 wServicePackMajor;
    u16 wServicePackMinor;
    u16 wSuiteMask;
    u8 wProductType;
    u8 wReserved;
};

constexpr u32 VER_PLATFORM_WIN32_NT = 2;
constexpr u32 DRIVE_UNKNOWN = 0;
constexpr u32 DRIVE_NO_ROOT_DIR = 1;
// mew4g exposes one fixed C: volume; GetVolumeInformation and
// GetFileInformationByHandle must report the same serial for it.
constexpr u32 VOLUME_SERIAL_NUMBER = 0x12345678u;
constexpr u32 DRIVE_REMOVABLE = 2;
constexpr u32 DRIVE_FIXED = 3;
constexpr u32 DRIVE_REMOTE = 4;
constexpr u32 DRIVE_CDROM = 5;
constexpr u32 DRIVE_RAMDISK = 6;

struct LOGBRUSH {
    u32 lbStyle;
    u32 lbColor;
    u32 lbHatch;
};

constexpr u32 PS_SOLID = 0;
constexpr u32 PS_DASH = 1;
constexpr u32 PS_DOT = 2;
constexpr u32 PS_NULL = 5;
constexpr u32 BS_SOLID = 0;
constexpr u32 BS_NULL = 1;

struct MODULEINFO {
    void* lpBaseOfDll;
    u32 SizeOfImage;
    void* EntryPoint;
};

struct PROCESS_MEMORY_COUNTERS {
    u32 cb;
    u32 PageFaultCount;
    u32 PeakWorkingSetSize;
    u32 WorkingSetSize;
    u32 QuotaPeakPagedPoolUsage;
    u32 QuotaPagedPoolUsage;
    u32 QuotaPeakNonPagedPoolUsage;
    u32 QuotaNonPagedPoolUsage;
    u32 PagefileUsage;
    u32 PeakPagefileUsage;
    u32 PrivateUsage;
};

struct CPINFO {
    u32 MaxCharSize;
    u8 DefaultChar[2];
    u8 LeadByte[12];
};

struct CPINFOEXA {
    u32 MaxCharSize;
    u8 DefaultChar[2];
    u8 LeadByte[12];
    u16 UnicodeDefaultChar;
    u32 CodePage;
    char CodePageName[260];
};

struct CPINFOEXW {
    u32 MaxCharSize;
    u8 DefaultChar[2];
    u8 LeadByte[12];
    u16 UnicodeDefaultChar;
    u32 CodePage;
    u16 CodePageName[260];
};

struct LASTINPUTINFO {
    u32 cbSize;
    u32 dwTime;
};
