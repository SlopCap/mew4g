#include "win32/shell32.h"
#include "win32/win32.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/teb.h"
#include "module/module.h"
#include "vfs/vfs.h"
#include "bridge/ui_bridge.h"
#include "win32/user32.h"

#include <dirent.h>
#include <errno.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

extern "C" u32 MEW4GAPI GetFileAttributesA(const char*);

constexpr i32 CSIDL_DESKTOP = 0x0000;
constexpr i32 CSIDL_PROGRAMS = 0x0002;
constexpr i32 CSIDL_PERSONAL = 0x0005;
constexpr i32 CSIDL_FAVORITES = 0x0006;
constexpr i32 CSIDL_STARTUP = 0x0007;
constexpr i32 CSIDL_RECENT = 0x0008;
constexpr i32 CSIDL_STARTMENU = 0x000b;
constexpr i32 CSIDL_MYMUSIC = 0x000d;
constexpr i32 CSIDL_MYVIDEO = 0x000e;
constexpr i32 CSIDL_DESKTOPDIRECTORY = 0x0010;
constexpr i32 CSIDL_FONTS = 0x0014;
constexpr i32 CSIDL_TEMPLATES = 0x0015;
constexpr i32 CSIDL_COMMON_STARTMENU = 0x0016;
constexpr i32 CSIDL_COMMON_PROGRAMS = 0x0017;
constexpr i32 CSIDL_COMMON_STARTUP = 0x0018;
constexpr i32 CSIDL_COMMON_DESKTOPDIRECTORY = 0x0019;
constexpr i32 CSIDL_APPDATA = 0x001a;
constexpr i32 CSIDL_LOCAL_APPDATA = 0x001c;
constexpr i32 CSIDL_INTERNET_CACHE = 0x0020;
constexpr i32 CSIDL_COOKIES = 0x0021;
constexpr i32 CSIDL_HISTORY = 0x0022;
constexpr i32 CSIDL_COMMON_APPDATA = 0x0023;
constexpr i32 CSIDL_WINDOWS = 0x0024;
constexpr i32 CSIDL_SYSTEM = 0x0025;
constexpr i32 CSIDL_PROGRAM_FILES = 0x0026;
constexpr i32 CSIDL_MYPICTURES = 0x0027;
constexpr i32 CSIDL_PROFILE = 0x0028;
constexpr i32 CSIDL_SYSTEMX86 = 0x0029;
constexpr i32 CSIDL_PROGRAM_FILESX86 = 0x002a;
constexpr i32 CSIDL_PROGRAM_FILES_COMMON = 0x002b;
constexpr i32 CSIDL_COMMON_DOCUMENTS = 0x002e;
constexpr i32 CSIDL_ADMINTOOLS = 0x0030;
constexpr i32 CSIDL_COMMON_MUSIC = 0x0035;
constexpr i32 CSIDL_COMMON_PICTURES = 0x0036;
constexpr i32 CSIDL_COMMON_VIDEO = 0x0037;
constexpr u32 CSIDL_FLAG_CREATE = 0x8000;
constexpr u32 CSIDL_FLAG_DONT_VERIFY = 0x4000;

constexpr i32 S_OK_ = 0;
constexpr i32 E_INVALIDARG_ = (i32)0x80070057u;
constexpr i32 E_FAIL_ = (i32)0x80004005u;

struct SHELLEXECUTEINFOA {
    u32 cbSize;
    u32 fMask;
    u32 hwnd;
    const char* lpVerb;
    const char* lpFile;
    const char* lpParameters;
    const char* lpDirectory;
    i32 nShow;
    u32 hInstApp;
    void* lpIDList;
    const char* lpClass;
    u32 hkeyClass;
    u32 dwHotKey;
    u32 hIcon;
    u32 hProcess;
};

struct SHELLEXECUTEINFOW {
    u32 cbSize;
    u32 fMask;
    u32 hwnd;
    const u16* lpVerb;
    const u16* lpFile;
    const u16* lpParameters;
    const u16* lpDirectory;
    i32 nShow;
    u32 hInstApp;
    void* lpIDList;
    const u16* lpClass;
    u32 hkeyClass;
    u32 dwHotKey;
    u32 hIcon;
    u32 hProcess;
};

static const char* shell_folder(i32 csidl) {
    csidl &= 0x00ff;
    switch (csidl) {
    case CSIDL_DESKTOP:
    case CSIDL_DESKTOPDIRECTORY: return "C:\\users\\user\\Desktop";
    case CSIDL_PROGRAMS: return "C:\\users\\user\\AppData\\Roaming\\Microsoft\\Windows\\Start Menu\\Programs";
    case CSIDL_PERSONAL: return "C:\\users\\user\\Documents";
    case CSIDL_FAVORITES: return "C:\\users\\user\\Favorites";
    case CSIDL_STARTUP: return "C:\\users\\user\\AppData\\Roaming\\Microsoft\\Windows\\Start Menu\\Programs\\Startup";
    case CSIDL_RECENT: return "C:\\users\\user\\Recent";
    case CSIDL_STARTMENU: return "C:\\users\\user\\AppData\\Roaming\\Microsoft\\Windows\\Start Menu";
    case CSIDL_MYMUSIC: return "C:\\users\\user\\Music";
    case CSIDL_MYVIDEO: return "C:\\users\\user\\Videos";
    case CSIDL_FONTS: return "C:\\Windows\\Fonts";
    case CSIDL_TEMPLATES: return "C:\\users\\user\\Templates";
    case CSIDL_COMMON_STARTMENU: return "C:\\ProgramData\\Microsoft\\Windows\\Start Menu";
    case CSIDL_COMMON_PROGRAMS: return "C:\\ProgramData\\Microsoft\\Windows\\Start Menu\\Programs";
    case CSIDL_COMMON_STARTUP: return "C:\\ProgramData\\Microsoft\\Windows\\Start Menu\\Programs\\Startup";
    case CSIDL_COMMON_DESKTOPDIRECTORY: return "C:\\users\\Public\\Desktop";
    case CSIDL_APPDATA: return "C:\\users\\user\\AppData\\Roaming";
    case CSIDL_LOCAL_APPDATA: return "C:\\users\\user\\AppData\\Local";
    case CSIDL_INTERNET_CACHE: return "C:\\users\\user\\AppData\\Local\\Microsoft\\Windows\\INetCache";
    case CSIDL_COOKIES: return "C:\\users\\user\\AppData\\Roaming\\Microsoft\\Windows\\Cookies";
    case CSIDL_HISTORY: return "C:\\users\\user\\AppData\\Local\\Microsoft\\Windows\\History";
    case CSIDL_COMMON_APPDATA: return "C:\\ProgramData";
    case CSIDL_WINDOWS: return "C:\\Windows";
    case CSIDL_SYSTEM:
    case CSIDL_SYSTEMX86: return "C:\\Windows\\System32";
    case CSIDL_PROGRAM_FILES: return "C:\\Program Files";
    case CSIDL_PROGRAM_FILESX86: return "C:\\Program Files (x86)";
    case CSIDL_MYPICTURES: return "C:\\users\\user\\Pictures";
    case CSIDL_PROFILE: return "C:\\users\\user";
    case CSIDL_PROGRAM_FILES_COMMON: return "C:\\Program Files\\Common Files";
    case CSIDL_COMMON_DOCUMENTS: return "C:\\users\\Public\\Documents";
    case CSIDL_ADMINTOOLS: return "C:\\users\\user\\AppData\\Roaming\\Microsoft\\Windows\\Start Menu\\Programs\\Administrative Tools";
    case CSIDL_COMMON_MUSIC: return "C:\\users\\Public\\Music";
    case CSIDL_COMMON_PICTURES: return "C:\\users\\Public\\Pictures";
    case CSIDL_COMMON_VIDEO: return "C:\\users\\Public\\Videos";
    default: return nullptr;
    }
}

static void shell_copy_ansi(const char* src, char* dst, u32 cap) {
    u32 n = (u32)strlen(src);
    if (n >= cap)
        n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

static void shell_copy_wide(const char* src, u16* dst, u32 cap) {
    utf8_to_utf16(src, -1, dst, (i32)cap);
}

static bool guid_eq(const GUID* a, const GUID* b) {
    return a && b && memcmp(a, b, sizeof(GUID)) == 0;
}

static const char* known_folder(const GUID* id) {
    static const GUID roaming = {0x3EB685DB, 0x65F9, 0x4CF6,
                                 {0xA0, 0x3A, 0xE3, 0xEF, 0x65, 0x72, 0x9F, 0x3D}};
    static const GUID local = {0xF1B32785, 0x6FBA, 0x4FCF,
                               {0x9D, 0x55, 0x7B, 0x8E, 0x7F, 0x15, 0x70, 0x91}};
    static const GUID documents = {0xFDD39AD0, 0x238F, 0x46AF,
                                   {0xAD, 0xB4, 0x6C, 0x85, 0x48, 0x03, 0x69, 0xC7}};
    static const GUID desktop = {0xB4BFCC3A, 0xDB2C, 0x424C,
                                 {0xB0, 0x29, 0x7F, 0xE9, 0x9A, 0x87, 0xC6, 0x41}};
    static const GUID programdata = {0x62AB5D82, 0xFDC1, 0x4DC3,
                                     {0xA9, 0xDD, 0x07, 0x0D, 0x1D, 0x49, 0x5D, 0x97}};
    static const GUID programfiles = {0x905E63B6, 0xC1BF, 0x494E,
                                      {0xB2, 0x9C, 0x65, 0xB7, 0x32, 0xD3, 0xD2, 0x1A}};
    static const GUID programfilesx86 = {0x7C5A40EF, 0xA0FB, 0x4BFC,
                                         {0x87, 0x4A, 0xC0, 0xF2, 0xE0, 0xB9, 0xFA, 0x8E}};
    static const GUID system = {0x1AC14E77, 0x02E7, 0x4E5D,
                                {0xB7, 0x44, 0x2E, 0xB1, 0xAE, 0x51, 0x98, 0xB7}};
    static const GUID windows = {0xF38BF404, 0x1D43, 0x42F2,
                                 {0x93, 0x05, 0x67, 0xDE, 0x0B, 0x28, 0xFC, 0x23}};
    static const GUID profile = {0x5E6C858F, 0x0E22, 0x4760,
                                 {0x9A, 0xFE, 0xEA, 0x33, 0x17, 0xB6, 0x71, 0x73}};
    static const GUID public_dir = {0xDFDF76A2, 0xC82A, 0x4D63,
                                    {0x90, 0x6A, 0x56, 0x44, 0xAC, 0x45, 0x73, 0x85}};
    static const GUID music = {0x4BD8D571, 0x6D19, 0x48D3,
                               {0xBE, 0x97, 0x42, 0x22, 0x20, 0x08, 0x0E, 0x43}};
    static const GUID pictures = {0x33E28130, 0x4E1E, 0x4676,
                                  {0x83, 0x5A, 0x98, 0x39, 0x5C, 0x3B, 0xC3, 0xBB}};
    static const GUID videos = {0x18989B1D, 0x99B5, 0x455B,
                                {0x84, 0x1C, 0xAB, 0x7C, 0x74, 0xE4, 0xDD, 0xFC}};
    static const GUID downloads = {0x374DE290, 0x123F, 0x4565,
                                   {0x91, 0x64, 0x39, 0xC4, 0x92, 0x5E, 0x46, 0x7B}};
    static const GUID templates_dir = {0xA63293E8, 0x664E, 0x48DB,
                                       {0xA0, 0x79, 0xDF, 0x75, 0x9E, 0x05, 0x09, 0xF7}};
    static const GUID favorites = {0x1777F761, 0x68AD, 0x4D8A,
                                   {0x87, 0xBD, 0x30, 0xB7, 0x59, 0xFA, 0x33, 0xDD}};
    static const GUID saved_games = {0x4C5C32FF, 0xBB9D, 0x43B0,
                                     {0xB5, 0xB4, 0x2D, 0x72, 0xE5, 0x4E, 0xAA, 0xA4}};
    static const GUID start_menu = {0x625B53C3, 0xAB48, 0x4EC1,
                                    {0xBA, 0x1F, 0xA1, 0xEF, 0x41, 0x46, 0xFC, 0x19}};
    if (guid_eq(id, &roaming)) return "C:\\users\\user\\AppData\\Roaming";
    if (guid_eq(id, &local)) return "C:\\users\\user\\AppData\\Local";
    if (guid_eq(id, &documents)) return "C:\\users\\user\\Documents";
    if (guid_eq(id, &desktop)) return "C:\\users\\user\\Desktop";
    if (guid_eq(id, &programdata)) return "C:\\ProgramData";
    if (guid_eq(id, &programfiles)) return "C:\\Program Files";
    if (guid_eq(id, &programfilesx86)) return "C:\\Program Files (x86)";
    if (guid_eq(id, &system)) return "C:\\Windows\\System32";
    if (guid_eq(id, &windows)) return "C:\\Windows";
    if (guid_eq(id, &profile)) return "C:\\users\\user";
    if (guid_eq(id, &public_dir)) return "C:\\users\\Public";
    if (guid_eq(id, &music)) return "C:\\users\\user\\Music";
    if (guid_eq(id, &pictures)) return "C:\\users\\user\\Pictures";
    if (guid_eq(id, &videos)) return "C:\\users\\user\\Videos";
    if (guid_eq(id, &downloads)) return "C:\\users\\user\\Downloads";
    if (guid_eq(id, &templates_dir)) return "C:\\users\\user\\Templates";
    if (guid_eq(id, &favorites)) return "C:\\users\\user\\Favorites";
    if (guid_eq(id, &saved_games)) return "C:\\users\\user\\Saved Games";
    if (guid_eq(id, &start_menu)) return "C:\\users\\user\\AppData\\Roaming\\Microsoft\\Windows\\Start Menu";
    return nullptr;
}

// Simplified single-item ITEMIDLIST used by the folder picker and the
// CSIDL-to-PIDL helpers. Item: u16 cb (whole item), NUL-terminated UTF-8
// guest path, padding to a word, then the empty terminating item.
static void* shell_make_pidl(const char* win_path) {
    usize len = strlen(win_path) + 1;
    usize item = 2 + len;
    if (item & 1)
        item++;
    u8* mem = (u8*)calloc(1, item + 2);
    if (!mem)
        return nullptr;
    *(u16*)mem = (u16)item;
    memcpy(mem + 2, win_path, len);
    return mem;
}

static bool shell_pidl_path(const void* pidl, char* out, usize cap) {
    if (!pidl || !out || cap == 0)
        return false;
    const u8* p = (const u8*)pidl;
    u16 cb = *(const u16*)p;
    if (cb < 3)
        return false;
    usize n = 0;
    while (2 + n < cb && p[2 + n])
        n++;
    if (2 + n >= cb || n >= cap)
        return false;
    memcpy(out, p + 2, n);
    out[n] = 0;
    return true;
}

// BROWSEINFOA/W share this 32-bit layout.
struct BrowseInfo32 {
    u32 hwndOwner;
    u32 pidlRoot;
    u32 pszDisplayName;
    u32 lpszTitle;
    u32 ulFlags;
    u32 lpfn;
    u32 lParam;
    i32 iImage;
};
static_assert(sizeof(BrowseInfo32) == 32, "BROWSEINFO32 layout");

static void* shell_browse_for_folder(void* info_ptr, bool wide) {
    BrowseInfo32* info = (BrowseInfo32*)info_ptr;
    if (!info)
        return nullptr;
    char title[256] = {};
    if (info->lpszTitle) {
        if (wide)
            utf16_to_utf8((const u16*)(uptr)info->lpszTitle, -1, title, sizeof(title));
        else
            shell_copy_ansi((const char*)(uptr)info->lpszTitle, title, sizeof(title));
    }

    char root_win[1024] = {};
    if (info->pidlRoot)
        shell_pidl_path((const void*)(uptr)info->pidlRoot, root_win, sizeof(root_win));
    char location[1024] = {};
    if (root_win[0])
        vfs_resolve(root_win, location, sizeof(location), false);
    if (!location[0] && vfs_cwd())
        vfs_resolve(vfs_cwd(), location, sizeof(location), false);

    UiFileDialogRequest req = {};
    req.folder = true;
    req.sdl_window = user32_get_sdl_window(info->hwndOwner);
    req.title = title[0] ? title : nullptr;
    req.default_location = location[0] ? location : nullptr;

    char hosts[1][UI_FILE_DIALOG_PATH] = {};
    i32 filter = -1;
    if (ui_bridge_file_dialog(&req, hosts, 1, &filter) < 1)
        return nullptr;

    char win[1024] = {};
    if (!vfs_guest_path(hosts[0], win, sizeof(win))) {
        LOG_WARN("shell32: selected folder is outside the guest filesystem: %s",
                 hosts[0]);
        return nullptr;
    }
    usize win_len = strlen(win);
    while (win_len > 1 && (win[win_len - 1] == '\\' || win[win_len - 1] == '/')) {
        if (win_len == 3 && win[1] == ':')
            break;
        win[--win_len] = 0;
    }
    if (info->pszDisplayName) {
        const char* slash = strrchr(win, '\\');
        const char* name = slash ? slash + 1 : win;
        if (wide)
            utf8_to_utf16(name, -1, (u16*)(uptr)info->pszDisplayName, 260);
        else
            shell_copy_ansi(name, (char*)(uptr)info->pszDisplayName, 260);
    }
    info->iImage = 0;
    return shell_make_pidl(win);
}

extern "C" i32 MEW4GAPI CoGetMalloc(u32 context, void** out);
extern "C" u32 MEW4GAPI GetModuleFileNameW(u32 hModule, u16* buf, u32 size);

extern "C" {

i32 MEW4GAPI SHGetFolderPathA(u32 hwnd, i32 csidl, u32 token, u32 flags, char* path) {
    (void)hwnd;
    (void)token;
    if (!path)
        return E_INVALIDARG_;
    const char* folder = shell_folder(csidl);
    if (!folder)
        return E_INVALIDARG_;
    bool create = ((u32)csidl & 0x8000u) || (flags & 0x8000u); // CSIDL_FLAG_CREATE
    bool dont_verify = ((u32)csidl & 0x4000u) != 0;            // CSIDL_FLAG_DONT_VERIFY
    if (create)
        vfs_ensure_dir(folder);
    else if (!dont_verify && GetFileAttributesA(folder) == 0xffffffffu)
        return 1; // S_FALSE: the folder does not exist and was not created
    shell_copy_ansi(folder, path, 260);
    return S_OK_;
}

i32 MEW4GAPI SHGetFolderPathW(u32 hwnd, i32 csidl, u32 token, u32 flags, u16* path) {
    if (!path)
        return E_INVALIDARG_;
    char tmp[260];
    i32 rc = SHGetFolderPathA(hwnd, csidl, token, flags, tmp);
    if (rc == S_OK_)
        shell_copy_wide(tmp, path, 260);
    return rc;
}

BOOL MEW4GAPI SHGetSpecialFolderPathA(u32 hwnd, char* path, i32 csidl, BOOL create) {
    i32 eff = csidl | (create ? 0x8000 : 0);
    return SHGetFolderPathA(hwnd, eff, 0, 0, path) == S_OK_ ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI SHGetSpecialFolderPathW(u32 hwnd, u16* path, i32 csidl, BOOL create) {
    i32 eff = csidl | (create ? 0x8000 : 0);
    return SHGetFolderPathW(hwnd, eff, 0, 0, path) == S_OK_ ? TRUE_ : FALSE_;
}

i32 MEW4GAPI SHGetFolderPathAndSubDirA(u32 hwnd, i32 csidl, u32 token, u32 flags,
                                     const char* subdir, char* path) {
    (void)hwnd;
    (void)token;
    if (!path)
        return E_INVALIDARG_;
    const char* folder = shell_folder(csidl);
    if (!folder)
        return E_INVALIDARG_;
    char tmp[512];
    if (subdir && subdir[0])
        snprintf(tmp, sizeof(tmp), "%s\\%s", folder, subdir);
    else
        snprintf(tmp, sizeof(tmp), "%s", folder);
    bool create = ((u32)csidl & 0x8000u) || (flags & 0x8000u); // CSIDL_FLAG_CREATE
    bool dont_verify = ((u32)csidl & 0x4000u) != 0;            // CSIDL_FLAG_DONT_VERIFY
    if (create)
        vfs_ensure_dir(tmp);
    else if (!dont_verify && GetFileAttributesA(tmp) == 0xffffffffu)
        return 1; // S_FALSE
    shell_copy_ansi(tmp, path, 260);
    return S_OK_;
}

i32 MEW4GAPI SHGetFolderPathAndSubDirW(u32 hwnd, i32 csidl, u32 token, u32 flags,
                                     const u16* subdir, u16* path) {
    if (!path)
        return E_INVALIDARG_;
    char sub[256];
    utf16_to_utf8(subdir, -1, sub, sizeof(sub));
    char tmp[260];
    i32 rc = SHGetFolderPathAndSubDirA(hwnd, csidl, token, flags, sub, tmp);
    if (rc == S_OK_)
        shell_copy_wide(tmp, path, 260);
    return rc;
}

i32 MEW4GAPI SHCreateDirectoryExA(u32 hwnd, const char* path, void* sa) {
    (void)hwnd;
    (void)sa;
    if (!path)
        return ERROR_INVALID_PARAMETER;
    return vfs_ensure_dir(path) ? 0 : ERROR_PATH_NOT_FOUND;
}

i32 MEW4GAPI SHCreateDirectoryExW(u32 hwnd, const u16* path, void* sa) {
    char tmp[1024];
    utf16_to_utf8(path, -1, tmp, sizeof(tmp));
    return SHCreateDirectoryExA(hwnd, tmp, sa);
}

i32 MEW4GAPI SHCreateDirectory(u32 hwnd, const u16* path) {
    return SHCreateDirectoryExW(hwnd, path, nullptr);
}

BOOL MEW4GAPI SHGetDiskFreeSpaceExA(const char* dir, u64* free_to_caller, u64* total,
                                  u64* total_free) {
    char host[1024];
    if (!dir || !vfs_resolve(dir, host, sizeof(host), false))
        return FALSE_;
    struct statvfs st;
    if (statvfs(host, &st) != 0)
        return FALSE_;
    u64 block = st.f_frsize ? st.f_frsize : st.f_bsize;
    u64 total_bytes = block * st.f_blocks;
    u64 free_bytes = block * st.f_bfree;
    u64 avail_bytes = block * st.f_bavail;
    if (free_to_caller)
        *free_to_caller = avail_bytes;
    if (total)
        *total = total_bytes;
    if (total_free)
        *total_free = free_bytes;
    return TRUE_;
}

BOOL MEW4GAPI SHGetDiskFreeSpaceExW(const u16* dir, u64* free_to_caller, u64* total,
                                  u64* total_free) {
    char tmp[1024];
    utf16_to_utf8(dir, -1, tmp, sizeof(tmp));
    return SHGetDiskFreeSpaceExA(tmp, free_to_caller, total, total_free);
}

u32 MEW4GAPI ShellExecuteA(u32 hwnd, const char* op, const char* file, const char* params,
                         const char* dir, i32 show) {
    (void)hwnd;
    (void)show;
    LOG_INFO("shell32: ShellExecuteA op='%s' file='%s' params='%s' dir='%s'",
             op ? op : "open", file ? file : "", params ? params : "",
             dir ? dir : "");
    (void)params;
    teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
    return 31; // SE_ERR_NOASSOC
}

u32 MEW4GAPI ShellExecuteW(u32 hwnd, const u16* op, const u16* file, const u16* params,
                         const u16* dir, i32 show) {
    char o[64], f[1024], p[1024], d[1024];
    utf16_to_utf8(op, -1, o, sizeof(o));
    utf16_to_utf8(file, -1, f, sizeof(f));
    utf16_to_utf8(params, -1, p, sizeof(p));
    utf16_to_utf8(dir, -1, d, sizeof(d));
    return ShellExecuteA(hwnd, o, f, p, d, show);
}

BOOL MEW4GAPI ShellExecuteExA(SHELLEXECUTEINFOA* info) {
    if (!info)
        return FALSE_;
    LOG_INFO("shell32: ShellExecuteExA file='%s'", info->lpFile ? info->lpFile : "");
    info->hInstApp = 31; // SE_ERR_NOASSOC
    teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE_;
}

BOOL MEW4GAPI ShellExecuteExW(SHELLEXECUTEINFOW* info) {
    if (!info)
        return FALSE_;
    info->hInstApp = 31; // SE_ERR_NOASSOC
    teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE_;
}

u32 MEW4GAPI SHGetFileInfoA(const char* path, u32 attrs, void* info, u32 size, u32 flags) {
    (void)path;
    (void)attrs;
    (void)info;
    (void)size;
    (void)flags;
    return 0;
}

u32 MEW4GAPI SHGetFileInfoW(const u16* path, u32 attrs, void* info, u32 size, u32 flags) {
    (void)path;
    (void)attrs;
    (void)info;
    (void)size;
    (void)flags;
    return 0;
}

u32 MEW4GAPI ExtractIconA(u32 inst, const char* file, u32 index) {
    (void)inst;
    (void)file;
    (void)index;
    return 0;
}

u32 MEW4GAPI ExtractIconW(u32 inst, const u16* file, u32 index) {
    (void)inst;
    (void)file;
    (void)index;
    return 0;
}

u32 MEW4GAPI ExtractIconExA(const char* file, i32 index, u32* large, u32* small, u32 count) {
    (void)file;
    (void)index;
    if (count > 0) {
        if (large)
            *large = 0;
        if (small)
            *small = 0;
    }
    return 0;
}

u32 MEW4GAPI ExtractIconExW(const u16* file, i32 index, u32* large, u32* small, u32 count) {
    (void)file;
    (void)index;
    if (count > 0) {
        if (large)
            *large = 0;
        if (small)
            *small = 0;
    }
    return 0;
}

u32 MEW4GAPI DragQueryFileA(u32 drop, u32 index, char* file, u32 size) {
    (void)drop;
    (void)index;
    (void)file;
    (void)size;
    return 0;
}

u32 MEW4GAPI DragQueryFileW(u32 drop, u32 index, u16* file, u32 size) {
    (void)drop;
    (void)index;
    (void)file;
    (void)size;
    return 0;
}

void MEW4GAPI DragFinish(u32 drop) {
    (void)drop;
}

void MEW4GAPI DragAcceptFiles(u32 hwnd, BOOL accept) {
    (void)hwnd;
    (void)accept;
}

BOOL MEW4GAPI DragQueryPoint(u32 drop, POINT* pt) {
    (void)drop;
    if (pt) {
        pt->x = 0;
        pt->y = 0;
    }
    return FALSE_;
}

u32 MEW4GAPI SHGetFolderLocation(u32 hwnd, i32 csidl, u32 token, u32 reserved, void** pidl) {
    (void)hwnd;
    (void)token;
    (void)reserved;
    if (!pidl)
        return E_INVALIDARG_;
    const char* folder = shell_folder(csidl);
    if (!folder)
        return E_INVALIDARG_;
    vfs_ensure_dir(folder);
    *pidl = shell_make_pidl(folder);
    return *pidl ? S_OK_ : E_FAIL_;
}

u32 MEW4GAPI SHGetSpecialFolderLocation(u32 hwnd, i32 csidl, void** pidl) {
    (void)hwnd;
    if (!pidl)
        return E_INVALIDARG_;
    const char* folder = shell_folder(csidl);
    if (!folder)
        return E_INVALIDARG_;
    vfs_ensure_dir(folder);
    *pidl = shell_make_pidl(folder);
    return *pidl ? S_OK_ : E_FAIL_;
}

BOOL MEW4GAPI SHGetPathFromIDListA(const void* pidl, char* path) {
    return path && shell_pidl_path(pidl, path, 260) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI SHGetPathFromIDListW(const void* pidl, u16* path) {
    char tmp[1024];
    if (!path || !shell_pidl_path(pidl, tmp, sizeof(tmp)))
        return FALSE_;
    utf8_to_utf16(tmp, -1, path, 260);
    return TRUE_;
}

void* MEW4GAPI SHBrowseForFolderA(void* info) {
    return shell_browse_for_folder(info, false);
}

void* MEW4GAPI SHBrowseForFolderW(void* info) {
    return shell_browse_for_folder(info, true);
}

constexpr u32 FO_MOVE_ = 0x0001;
constexpr u32 FO_COPY_ = 0x0002;
constexpr u32 FO_DELETE_ = 0x0003;
constexpr u32 FO_RENAME_ = 0x0004;
constexpr u16 FOF_MULTIDESTFILES_ = 0x0001;
constexpr u16 FOF_NORECURSION_ = 0x1000;
constexpr i32 DE_SAMEFILE_ = 0x71;
constexpr i32 DE_DESTFILEEXISTS_ = 0x7c;
constexpr i32 DE_GENERALFAILURE_ = 0x7d;

struct __attribute__((packed)) SHFILEOPSTRUCTA32 {
    u32 hwnd;
    u32 func;
    const char* from;
    const char* to;
    u16 flags;
    i32 aborted;
    void* name_mappings;
    const char* progress_title;
};

struct __attribute__((packed)) SHFILEOPSTRUCTW32 {
    u32 hwnd;
    u32 func;
    const u16* from;
    const u16* to;
    u16 flags;
    i32 aborted;
    void* name_mappings;
    const u16* progress_title;
};

static const char* shell_fileop_basename(const char* path) {
    const char* base = path;
    for (const char* p = path; *p; ++p)
        if (*p == '\\' || *p == '/')
            base = p + 1;
    return base;
}

static void shell_fileop_path(const char* in, char* out, usize cap) {
    while (*in == ' ' || *in == '\t') ++in;
    usize n = strlen(in);
    while (n && (in[n - 1] == ' ' || in[n - 1] == '\t')) --n;
    if (n >= 2 && in[0] == '"' && in[n - 1] == '"') {
        ++in;
        n -= 2;
    }
    if (n >= cap) n = cap - 1;
    memcpy(out, in, n);
    out[n] = 0;
    while (n > 3 && (out[n - 1] == '\\' || out[n - 1] == '/'))
        out[--n] = 0;
}

static bool shell_fileop_is_dir(const char* win_path) {
    char host[1024];
    struct stat st;
    return vfs_resolve(win_path, host, sizeof(host), false) &&
           stat(host, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool shell_copy_file_host(const char* src, const char* dst) {
    FILE* in = fopen(src, "rb");
    if (!in)
        return false;
    FILE* out = fopen(dst, "wb");
    if (!out) {
        fclose(in);
        return false;
    }
    char buf[65536];
    bool ok = true;
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            ok = false;
            break;
        }
    }
    if (ferror(in))
        ok = false;
    fclose(in);
    if (fclose(out) != 0)
        ok = false;
    if (!ok)
        remove(dst);
    return ok;
}

static bool shell_copy_tree_host(const char* src, const char* dst, bool recurse) {
    struct stat st;
    if (lstat(src, &st) != 0)
        return false;
    if (!S_ISDIR(st.st_mode))
        return shell_copy_file_host(src, dst);
    if (!recurse)
        return false;
    if (mkdir(dst, 0777) != 0 && errno != EEXIST)
        return false;
    DIR* dir = opendir(src);
    if (!dir)
        return false;
    bool ok = true;
    while (struct dirent* e = readdir(dir)) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        char child_src[2048], child_dst[2048];
        int a = snprintf(child_src, sizeof(child_src), "%s/%s", src, e->d_name);
        int b = snprintf(child_dst, sizeof(child_dst), "%s/%s", dst, e->d_name);
        if (a < 0 || b < 0 || (usize)a >= sizeof(child_src) ||
            (usize)b >= sizeof(child_dst) ||
            !shell_copy_tree_host(child_src, child_dst, recurse)) {
            ok = false;
            break;
        }
    }
    closedir(dir);
    return ok;
}

static bool shell_delete_tree_host(const char* path) {
    struct stat st;
    if (lstat(path, &st) != 0)
        return false;
    if (!S_ISDIR(st.st_mode))
        return unlink(path) == 0;
    DIR* dir = opendir(path);
    if (!dir)
        return false;
    bool ok = true;
    while (struct dirent* e = readdir(dir)) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        char child[2048];
        int n = snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
        if (n < 0 || (usize)n >= sizeof(child) || !shell_delete_tree_host(child)) {
            ok = false;
            break;
        }
    }
    closedir(dir);
    return ok && rmdir(path) == 0;
}

static bool shell_move_host(const char* src, const char* dst, bool recurse) {
    if (rename(src, dst) == 0)
        return true;
    if (errno != EXDEV)
        return false;
    return shell_copy_tree_host(src, dst, recurse) && shell_delete_tree_host(src);
}

static bool shell_make_dest_path(const char* to, bool to_is_dir, const char* src,
                                 char* out, usize cap) {
    if (!to || !*to)
        return false;
    if (!to_is_dir) {
        int n = snprintf(out, cap, "%s", to);
        return n > 0 && (usize)n < cap;
    }
    usize tl = strlen(to);
    const char* sep = (tl && (to[tl - 1] == '\\' || to[tl - 1] == '/')) ? "" : "\\";
    int n = snprintf(out, cap, "%s%s%s", to, sep, shell_fileop_basename(src));
    return n > 0 && (usize)n < cap;
}

static i32 shell_fileop_common(u32 func, const char* from, const char* to, u16 flags) {
    if (!from || (uptr)from <= 0xffffu)
        return DE_GENERALFAILURE_;
    bool recurse = (flags & FOF_NORECURSION_) == 0;
    bool multi_dest = (flags & FOF_MULTIDESTFILES_) != 0;
    int source_count = 0;
    for (const char* p = from; *p; p += strlen(p) + 1)
        ++source_count;
    if (source_count == 0)
        return DE_GENERALFAILURE_;

    if (func == FO_DELETE_) {
        for (const char* p = from; *p; p += strlen(p) + 1) {
            char src[1024], host[1024];
            shell_fileop_path(p, src, sizeof(src));
            if (!vfs_resolve(src, host, sizeof(host), false) ||
                !shell_delete_tree_host(host))
                return DE_GENERALFAILURE_;
        }
        return 0;
    }

    if (!to || (uptr)to <= 0xffffu)
        return DE_GENERALFAILURE_;

    if (func == FO_RENAME_) {
        if (source_count != 1)
            return DE_GENERALFAILURE_;
        char src[1024], dst[1024], src_host[1024], dst_host[1024];
        shell_fileop_path(from, src, sizeof(src));
        shell_fileop_path(to, dst, sizeof(dst));
        if (strcasecmp(src, dst) == 0)
            return DE_SAMEFILE_;
        if (!vfs_resolve(src, src_host, sizeof(src_host), false) ||
            !vfs_resolve(dst, dst_host, sizeof(dst_host), true))
            return DE_GENERALFAILURE_;
        struct stat st;
        if (stat(dst_host, &st) == 0)
            return DE_DESTFILEEXISTS_;
        if (rename(src_host, dst_host) != 0)
            return DE_GENERALFAILURE_;
        return 0;
    }

    if (func != FO_COPY_ && func != FO_MOVE_)
        return DE_GENERALFAILURE_;

    char to_path[1024];
    usize to_raw_len = strlen(to);
    bool to_trailing_sep = to_raw_len &&
                           (to[to_raw_len - 1] == '\\' || to[to_raw_len - 1] == '/');
    shell_fileop_path(to, to_path, sizeof(to_path));
    if (source_count > 1 && !multi_dest)
        vfs_ensure_dir(to_path);
    bool to_is_dir = to_trailing_sep || source_count > 1 || multi_dest ||
                     shell_fileop_is_dir(to_path);

    int dest_index = 0;
    for (const char* p = from; *p; p += strlen(p) + 1, ++dest_index) {
        char src[1024], dst[1024], src_host[1024], dst_host[1024];
        shell_fileop_path(p, src, sizeof(src));
        const char* dest = to_path;
        char dest_buf[1024];
        if (multi_dest) {
            dest = to;
            for (int i = 0; i < dest_index && *dest; ++i)
                dest += strlen(dest) + 1;
            if (!*dest)
                dest = to_path;
            shell_fileop_path(dest, dest_buf, sizeof(dest_buf));
            dest = dest_buf;
        }
        if (!shell_make_dest_path(dest, to_is_dir && !multi_dest, src, dst, sizeof(dst))) {
            snprintf(dst, sizeof(dst), "%s", dest);
        }
        if (strcasecmp(src, dst) == 0)
            return DE_SAMEFILE_;
        if (!vfs_resolve(src, src_host, sizeof(src_host), false))
            return DE_GENERALFAILURE_;
        if (!vfs_resolve(dst, dst_host, sizeof(dst_host), true)) {
            // Copying into a destination directory that does not exist yet:
            // create the final parent and retry once.
            char parent[1024];
            snprintf(parent, sizeof(parent), "%s", dst);
            char* slash = strrchr(parent, '\\');
            char* fslash = strrchr(parent, '/');
            if (fslash && (!slash || fslash > slash)) slash = fslash;
            if (slash) {
                *slash = 0;
                vfs_ensure_dir(parent);
            }
            if (!vfs_resolve(dst, dst_host, sizeof(dst_host), true))
                return DE_GENERALFAILURE_;
        }
        struct stat st;
        if (func == FO_MOVE_ && stat(dst_host, &st) == 0 && !S_ISDIR(st.st_mode))
            return DE_DESTFILEEXISTS_;
        if (func == FO_COPY_) {
            if (!shell_copy_tree_host(src_host, dst_host, recurse))
                return DE_GENERALFAILURE_;
        } else if (!shell_move_host(src_host, dst_host, recurse)) {
            return DE_GENERALFAILURE_;
        }
    }
    return 0;
}

static char* shell_wide_list_to_utf8(const u16* list) {
    if (!list)
        return nullptr;
    constexpr usize kCap = 65536;
    char* out = (char*)malloc(kCap);
    if (!out)
        return nullptr;
    usize used = 0;
    const u16* p = list;
    for (;;) {
        const u16* end = p;
        while (*end) ++end;
        if (end == p) {
            out[used < kCap ? used : kCap - 1] = 0;
            if (used < kCap) ++used;
            break;
        }
        usize need = (usize)(end - p) * 4 + 2;
        if (used + need >= kCap) {
            free(out);
            return nullptr;
        }
        i32 n = utf16_to_utf8(p, (i32)(end - p), out + used, (i32)(kCap - used - 1));
        if (n <= 0) {
            free(out);
            return nullptr;
        }
        used += (usize)n;
        out[used++] = 0;
        p = end + 1;
    }
    return out;
}

i32 MEW4GAPI SHFileOperationA(void* op) {
    if (!op)
        return DE_GENERALFAILURE_;
    SHFILEOPSTRUCTA32* info = (SHFILEOPSTRUCTA32*)op;
    info->aborted = 0;
    i32 hr = shell_fileop_common(info->func, info->from, info->to, info->flags);
    return hr;
}

i32 MEW4GAPI SHFileOperationW(void* op) {
    if (!op)
        return DE_GENERALFAILURE_;
    SHFILEOPSTRUCTW32* info = (SHFILEOPSTRUCTW32*)op;
    info->aborted = 0;
    char* from = shell_wide_list_to_utf8(info->from);
    char* to = shell_wide_list_to_utf8(info->to);
    i32 hr = (from && (!info->to || to))
                 ? shell_fileop_common(info->func, from, to, info->flags)
                 : DE_GENERALFAILURE_;
    free(from);
    free(to);
    return hr;
}

u32 MEW4GAPI SHGetKnownFolderIDList(const GUID* id, u32 flags, u32 token, void** pidl) {
    (void)flags;
    (void)token;
    if (!pidl)
        return E_INVALIDARG_;
    *pidl = nullptr;
    const char* folder = known_folder(id);
    if (!folder)
        return E_FAIL_;
    vfs_ensure_dir(folder);
    *pidl = shell_make_pidl(folder);
    return *pidl ? S_OK_ : E_FAIL_;
}

u32 MEW4GAPI SHGetKnownFolderPath(const GUID* id, u32 flags, u32 token, u16** path) {
    (void)flags;
    (void)token;
    if (!path)
        return E_INVALIDARG_;
    *path = nullptr;
    const char* folder = known_folder(id);
    if (!folder)
        return E_FAIL_;
    vfs_ensure_dir(folder);
    i32 need = utf8_to_utf16(folder, -1, nullptr, 0) + 1;
    u16* out = (u16*)malloc((usize)need * 2);
    if (!out)
        return E_FAIL_;
    utf8_to_utf16(folder, -1, out, need);
    *path = out;
    return S_OK_;
}

BOOL MEW4GAPI Shell_NotifyIconW(u32 message, void* data) {
    (void)data;
    switch (message) {
    case 0: // NIM_ADD
    case 1: // NIM_MODIFY
    case 2: // NIM_DELETE
    case 3: // NIM_SETFOCUS
    case 4: // NIM_SETVERSION
        return TRUE_;
    default:
        return FALSE_;
    }
}

BOOL MEW4GAPI Shell_NotifyIconA(u32 message, void* data) {
    return Shell_NotifyIconW(message, data);
}

void MEW4GAPI SHChangeNotify(i32 event, u32 flags, const void* item1, const void* item2) {
    (void)event;
    (void)flags;
    (void)item1;
    (void)item2;
}

void MEW4GAPI SHGetSettings(void* settings, u32 mask) {
    (void)settings;
    (void)mask;
}

u32 MEW4GAPI SHAppBarMessage(u32 msg, void* data) {
    (void)msg;
    (void)data;
    return 0;
}

i32 MEW4GAPI SHGetMalloc(void** ppMalloc) {
    return CoGetMalloc(1, ppMalloc);
}

void MEW4GAPI ILFree(void* pidl) {
    free(pidl);
}

static i32 shell_parse_display_name(const u16* name, void** ppidl, u32 sfgao_in, u32* psfgao_out) {
    if (ppidl)
        *ppidl = nullptr;
    if (psfgao_out)
        *psfgao_out = 0;
    if (!name || !name[0] || !ppidl)
        return (i32)E_INVALIDARG_;

    char win_path[1024];
    if (utf16_to_utf8(name, -1, win_path, (i32)sizeof(win_path)) <= 0)
        return (i32)E_INVALIDARG_;

    char host[2048];
    struct stat st;
    if (!vfs_resolve(win_path, host, sizeof(host), false) || stat(host, &st) != 0)
        return (i32)0x80070002u; // HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)

    void* pidl = shell_make_pidl(win_path);
    if (!pidl)
        return (i32)0x8007000Eu; // E_OUTOFMEMORY

    if (psfgao_out) {
        u32 attrs = 0x40000000u /* SFGAO_FILESYSTEM */ |
                    0x00000001u /* SFGAO_CANCOPY */ |
                    0x00000002u /* SFGAO_CANMOVE */ |
                    0x00000010u /* SFGAO_CANRENAME */ |
                    0x00000020u /* SFGAO_CANDELETE */;
        if (S_ISDIR(st.st_mode))
            attrs |= 0x20000000u /* SFGAO_FOLDER */ | 0x10000000u /* SFGAO_FILESYSANCESTOR */;
        else if (S_ISREG(st.st_mode))
            attrs |= 0x00400000u /* SFGAO_STREAM */;
        if ((st.st_mode & 0222) == 0)
            attrs |= 0x00040000u /* SFGAO_READONLY */;
        *psfgao_out = attrs & sfgao_in;
    }

    *ppidl = pidl;
    return (i32)S_OK_;
}

i32 MEW4GAPI SHParseDisplayName(const u16* name, void* pbc, void** ppidl,
                                u32 sfgao_in, u32* psfgao_out) {
    (void)pbc;
    return shell_parse_display_name(name, ppidl, sfgao_in, psfgao_out);
}

i32 MEW4GAPI SHILCreateFromPath(const u16* path, void** pidl, u32* attrs) {
    return shell_parse_display_name(path, pidl, attrs ? *attrs : 0u, attrs);
}

u16** MEW4GAPI CommandLineToArgvW(const u16* cmdline, i32* argc) {
    if (!cmdline || !argc)
        return nullptr;
    if (cmdline[0] == 0) {
        u16 exe[1024];
        u32 n = GetModuleFileNameW(0, exe, (u32)ARRAY_SIZE(exe));
        if (n >= ARRAY_SIZE(exe))
            n = (u32)ARRAY_SIZE(exe) - 1;
        exe[n] = 0;
        usize bytes = 2 * sizeof(u16*) + (usize)(n + 1) * sizeof(u16);
        u16** argv = (u16**)malloc(bytes);
        if (!argv)
            return nullptr;
        u16* s = (u16*)(argv + 2);
        memcpy(s, exe, (usize)(n + 1) * sizeof(u16));
        argv[0] = s;
        argv[1] = nullptr;
        *argc = 1;
        return argv;
    }
    i32 len = 0;
    while (cmdline[len])
        len++;
    // Upper bound: at most (len + 1) arguments + NULL, and at most (len + 1) UTF-16 code units.
    usize bytes = (usize)(len + 2) * sizeof(u16*) + (usize)(len + 1) * sizeof(u16);
    u16** argv = (u16**)malloc(bytes);
    if (!argv)
        return nullptr;
    u16* out = (u16*)(argv + (len + 2));
    i32 count = 0;
    i32 i = 0;
    // argv[0] is the program name: Windows applies a separate rule (no
    // backslash escaping), so a quoted path ending in a backslash does not
    // swallow the following arguments.
    while (i < len && (cmdline[i] == ' ' || cmdline[i] == '\t'))
        i++;
    if (i < len) {
        argv[count++] = out;
        if (cmdline[i] == '"') {
            i++;
            while (i < len && cmdline[i] != '"')
                *out++ = cmdline[i++];
            if (i < len)
                i++;
        } else {
            while (i < len && cmdline[i] != ' ' && cmdline[i] != '\t')
                *out++ = cmdline[i++];
        }
        *out++ = 0;
    }
    while (i < len) {
        while (i < len && (cmdline[i] == ' ' || cmdline[i] == '\t'))
            i++;
        if (i >= len)
            break;
        argv[count++] = out;
        bool in_quotes = false;
        while (i < len) {
            if (!in_quotes && (cmdline[i] == ' ' || cmdline[i] == '\t'))
                break;
            i32 bs = 0;
            while (i < len && cmdline[i] == '\\') {
                bs++;
                i++;
            }
            if (i < len && cmdline[i] == '"') {
                for (i32 b = 0; b < bs / 2; b++)
                    *out++ = '\\';
                if (bs & 1) {
                    *out++ = '"';
                    i++;
                } else if (in_quotes && i + 1 < len && cmdline[i + 1] == '"') {
                    *out++ = '"';
                    i += 2;
                } else {
                    in_quotes = !in_quotes;
                    i++;
                }
            } else {
                for (i32 b = 0; b < bs; b++)
                    *out++ = '\\';
                if (bs == 0 && i < len)
                    *out++ = cmdline[i++];
            }
        }
        *out++ = 0;
    }
    argv[count] = nullptr;
    *argc = count;
    return argv;
}

} // extern "C"

static const ModuleExport g_shell_exports[] = {
    {"SHGetFolderPathA", 0, (void*)(uptr)&SHGetFolderPathA, nullptr},
    {"SHGetFolderPathW", 0, (void*)(uptr)&SHGetFolderPathW, nullptr},
    {"SHGetSpecialFolderPathA", 0, (void*)(uptr)&SHGetSpecialFolderPathA, nullptr},
    {"SHGetSpecialFolderPathW", 0, (void*)(uptr)&SHGetSpecialFolderPathW, nullptr},
    {"SHGetFolderPathAndSubDirA", 0, (void*)(uptr)&SHGetFolderPathAndSubDirA, nullptr},
    {"SHGetFolderPathAndSubDirW", 0, (void*)(uptr)&SHGetFolderPathAndSubDirW, nullptr},
    {"SHCreateDirectoryExA", 0, (void*)(uptr)&SHCreateDirectoryExA, nullptr},
    {"SHCreateDirectoryExW", 0, (void*)(uptr)&SHCreateDirectoryExW, nullptr},
    {"SHCreateDirectory", 0, (void*)(uptr)&SHCreateDirectory, nullptr},
    {"SHGetDiskFreeSpaceExA", 0, (void*)(uptr)&SHGetDiskFreeSpaceExA, nullptr},
    {"SHGetDiskFreeSpaceExW", 0, (void*)(uptr)&SHGetDiskFreeSpaceExW, nullptr},
    {"ShellExecuteA", 0, (void*)(uptr)&ShellExecuteA, nullptr},
    {"ShellExecuteW", 0, (void*)(uptr)&ShellExecuteW, nullptr},
    {"ShellExecuteExA", 0, (void*)(uptr)&ShellExecuteExA, nullptr},
    {"ShellExecuteExW", 0, (void*)(uptr)&ShellExecuteExW, nullptr},
    {"SHGetFileInfoA", 0, (void*)(uptr)&SHGetFileInfoA, nullptr},
    {"SHGetFileInfoW", 0, (void*)(uptr)&SHGetFileInfoW, nullptr},
    {"ExtractIconA", 0, (void*)(uptr)&ExtractIconA, nullptr},
    {"ExtractIconW", 0, (void*)(uptr)&ExtractIconW, nullptr},
    {"ExtractIconExA", 0, (void*)(uptr)&ExtractIconExA, nullptr},
    {"ExtractIconExW", 0, (void*)(uptr)&ExtractIconExW, nullptr},
    {"DragQueryFileA", 0, (void*)(uptr)&DragQueryFileA, nullptr},
    {"DragQueryFileW", 0, (void*)(uptr)&DragQueryFileW, nullptr},
    {"DragFinish", 0, (void*)(uptr)&DragFinish, nullptr},
    {"DragAcceptFiles", 0, (void*)(uptr)&DragAcceptFiles, nullptr},
    {"DragQueryPoint", 0, (void*)(uptr)&DragQueryPoint, nullptr},
    {"SHGetFolderLocation", 0, (void*)(uptr)&SHGetFolderLocation, nullptr},
    {"SHGetSpecialFolderLocation", 0, (void*)(uptr)&SHGetSpecialFolderLocation, nullptr},
    {"SHGetPathFromIDListA", 0, (void*)(uptr)&SHGetPathFromIDListA, nullptr},
    {"SHGetPathFromIDListW", 0, (void*)(uptr)&SHGetPathFromIDListW, nullptr},
    {"SHBrowseForFolderA", 0, (void*)(uptr)&SHBrowseForFolderA, nullptr},
    {"SHBrowseForFolderW", 0, (void*)(uptr)&SHBrowseForFolderW, nullptr},
    {"SHFileOperationA", 0, (void*)(uptr)&SHFileOperationA, nullptr},
    {"SHFileOperationW", 0, (void*)(uptr)&SHFileOperationW, nullptr},
    {"SHGetKnownFolderIDList", 0, (void*)(uptr)&SHGetKnownFolderIDList, nullptr},
    {"SHGetKnownFolderPath", 0, (void*)(uptr)&SHGetKnownFolderPath, nullptr},
    {"Shell_NotifyIconA", 0, (void*)(uptr)&Shell_NotifyIconA, nullptr},
    {"Shell_NotifyIconW", 0, (void*)(uptr)&Shell_NotifyIconW, nullptr},
    {"SHChangeNotify", 0, (void*)(uptr)&SHChangeNotify, nullptr},
    {"SHGetSettings", 0, (void*)(uptr)&SHGetSettings, nullptr},
    {"SHAppBarMessage", 0, (void*)(uptr)&SHAppBarMessage, nullptr},
    {"SHGetMalloc", 0, (void*)(uptr)&SHGetMalloc, nullptr},
    {"ILFree", 0, (void*)(uptr)&ILFree, nullptr},
    {"SHParseDisplayName", 0, (void*)(uptr)&SHParseDisplayName, nullptr},
    {"SHILCreateFromPath", 0, (void*)(uptr)&SHILCreateFromPath, nullptr},
    {"CommandLineToArgvW", 0, (void*)(uptr)&CommandLineToArgvW, nullptr},
};

void shell32_init(void) {
    Module* m = module_find("shell32.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < (u32)ARRAY_SIZE(g_shell_exports); i++)
        installed += module_add_export(m, g_shell_exports[i].name,
                                       g_shell_exports[i].fn);
    // shell32 ordinals are fixed so Win9x/NT binaries that import them by
    // ordinal keep working; confirmed in the XP SP2, 8.1 and 10 tables.
    static const ModuleOrdinal ordinals[] = {
        {2, "SHChangeNotifyRegister"},
        {4, "SHChangeNotifyDeregister"},
        {28, "SHILCreateFromPath"},
        {74, "SHCreateStdEnumFmtEtc"},
        {155, "ILFree"},
        {165, "SHCreateDirectory"},
    };
    module_install_ordinals(m, ordinals, (u32)ARRAY_SIZE(ordinals));
    LOG_DEBUG("shell32: installed %u exports", installed);
}
