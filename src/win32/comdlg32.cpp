#include "core/common.h"
#include "core/log.h"
#include "core/strings.h"
#include "module/module.h"
#include "bridge/ui_bridge.h"
#include "vfs/vfs.h"
#include "win32/user32.h"
#include "win32/win32.h"

namespace {

// 32-bit OPENFILENAMEA/W layout. Both variants share it; only the string
// fields differ in width.
struct OpenFileName32 {
    u32 lStructSize;
    u32 hwndOwner;
    u32 hInstance;
    u32 lpstrFilter;
    u32 lpstrCustomFilter;
    u32 nMaxCustFilter;
    u32 nFilterIndex;
    u32 lpstrFile;
    u32 nMaxFile;
    u32 lpstrFileTitle;
    u32 nMaxFileTitle;
    u32 lpstrInitialDir;
    u32 lpstrTitle;
    u32 Flags;
    u16 nFileOffset;
    u16 nFileExtension;
    u32 lpstrDefExt;
    u32 lCustData;
    u32 lpfnHook;
    u32 lpTemplateName;
    u32 pvReserved;
    u32 dwReserved;
    u32 FlagsEx;
};
static_assert(sizeof(OpenFileName32) == 88, "OPENFILENAME32 layout");

constexpr u32 kMaxDialogFilters = 16;
constexpr u32 CDERR_STRUCTSIZE_ = 0x0001;
constexpr u32 OFN_ALLOWMULTISELECT_ = 0x00000200;

// CommDlgExtendedError() result of the most recent dialog call. 0 means the
// user cancelled (or the last call succeeded), like Windows.
static u32 g_last_error = 0;

struct DialogArgs {
    u32 flags;
    char initial[1024];
    bool initial_is_dir;
    char title[256];
    char def_ext[32];
    char filter_names[kMaxDialogFilters][128];
    char filter_patterns[kMaxDialogFilters][256];
    i32 filter_count;
    bool allow_many;
};

void copy_ascii(const char* src, char* out, usize cap) {
    out[0] = 0;
    if (!src || cap == 0)
        return;
    usize n = strlen(src);
    if (n >= cap)
        n = cap - 1;
    memcpy(out, src, n);
    out[n] = 0;
}

void copy_wide(u32 ptr, char* out, usize cap) {
    out[0] = 0;
    if (!ptr || cap == 0)
        return;
    utf16_to_utf8((const u16*)(uptr)ptr, -1, out, (i32)cap);
}

bool path_is_absolute(const char* path) {
    if (!path || !path[0])
        return false;
    if (path[0] == '\\' || path[0] == '/')
        return true;
    return ((path[0] >= 'A' && path[0] <= 'Z') ||
            (path[0] >= 'a' && path[0] <= 'z')) &&
           path[1] == ':';
}

void set_initial(DialogArgs* args, const char* dir, const char* file) {
    args->initial[0] = 0;
    args->initial_is_dir = false;
    if (file && file[0]) {
        if (dir && dir[0] && !path_is_absolute(file))
            snprintf(args->initial, sizeof(args->initial), "%s\\%s", dir, file);
        else
            snprintf(args->initial, sizeof(args->initial), "%s", file);
    } else if (dir && dir[0]) {
        snprintf(args->initial, sizeof(args->initial), "%s", dir);
        args->initial_is_dir = true;
    }
}

// Windows filters are "*.txt;*.log"; the native dialog wants the same
// semicolon-separated list, except that "*.*" means "all files" in Windows
// while the dialog API spells that as a single "*".
void normalize_filter_pattern(const char* in, char* out, usize cap) {
    if (!in || cap == 0) {
        if (cap)
            out[0] = 0;
        return;
    }
    usize w = 0;
    const char* p = in;
    while (*p && w + 1 < cap) {
        const char* semi = strchr(p, ';');
        usize len = semi ? (usize)(semi - p) : strlen(p);
        if (len == 3 && !strncmp(p, "*.*", 3)) {
            out[w++] = '*';
        } else {
            for (usize i = 0; i < len && w + 1 < cap; i++)
                out[w++] = p[i];
        }
        if (!semi)
            break;
        out[w++] = ';';
        p = semi + 1;
    }
    out[w] = 0;
    if (!w)
        snprintf(out, cap, "*");
}

i32 parse_filter_a(u32 ptr, DialogArgs* args) {
    if (!ptr)
        return 0;
    const char* p = (const char*)(uptr)ptr;
    i32 n = 0;
    while (n < (i32)kMaxDialogFilters && p[0]) {
        const char* name = p;
        p += strlen(p) + 1;
        if (!p[0])
            break;
        const char* pattern = p;
        p += strlen(p) + 1;
        copy_ascii(name, args->filter_names[n], sizeof(args->filter_names[n]));
        normalize_filter_pattern(pattern, args->filter_patterns[n],
                                 sizeof(args->filter_patterns[n]));
        n++;
    }
    return n;
}

i32 parse_filter_w(u32 ptr, DialogArgs* args) {
    if (!ptr)
        return 0;
    const u16* p = (const u16*)(uptr)ptr;
    i32 n = 0;
    while (n < (i32)kMaxDialogFilters && p[0]) {
        const u16* name = p;
        while (*p)
            p++;
        p++;
        if (!*p)
            break;
        const u16* pattern = p;
        while (*p)
            p++;
        p++;
        char name_utf8[1024];
        char pattern_utf8[1024];
        utf16_to_utf8(name, -1, name_utf8, sizeof(name_utf8));
        utf16_to_utf8(pattern, -1, pattern_utf8, sizeof(pattern_utf8));
        copy_ascii(name_utf8, args->filter_names[n], sizeof(args->filter_names[n]));
        normalize_filter_pattern(pattern_utf8, args->filter_patterns[n],
                                 sizeof(args->filter_patterns[n]));
        n++;
    }
    return n;
}

void fill_args_a(const OpenFileName32* ofn, DialogArgs* args) {
    memset(args, 0, sizeof(*args));
    args->flags = ofn->Flags;
    args->allow_many = (ofn->Flags & OFN_ALLOWMULTISELECT_) != 0;
    char dir[1024] = {};
    char file[1024] = {};
    if (ofn->lpstrInitialDir)
        copy_ascii((const char*)(uptr)ofn->lpstrInitialDir, dir, sizeof(dir));
    if (ofn->lpstrFile)
        copy_ascii((const char*)(uptr)ofn->lpstrFile, file, sizeof(file));
    set_initial(args, dir, file);
    if (ofn->lpstrTitle)
        copy_ascii((const char*)(uptr)ofn->lpstrTitle, args->title, sizeof(args->title));
    if (ofn->lpstrDefExt)
        copy_ascii((const char*)(uptr)ofn->lpstrDefExt, args->def_ext, sizeof(args->def_ext));
    args->filter_count = parse_filter_a(ofn->lpstrFilter, args);
}

void fill_args_w(const OpenFileName32* ofn, DialogArgs* args) {
    memset(args, 0, sizeof(*args));
    args->flags = ofn->Flags;
    args->allow_many = (ofn->Flags & OFN_ALLOWMULTISELECT_) != 0;
    char dir[1024] = {};
    char file[1024] = {};
    copy_wide(ofn->lpstrInitialDir, dir, sizeof(dir));
    copy_wide(ofn->lpstrFile, file, sizeof(file));
    set_initial(args, dir, file);
    copy_wide(ofn->lpstrTitle, args->title, sizeof(args->title));
    copy_wide(ofn->lpstrDefExt, args->def_ext, sizeof(args->def_ext));
    args->filter_count = parse_filter_w(ofn->lpstrFilter, args);
}

void write_buffer(bool wide, u32 ptr, u32 max_chars, const char* text) {
    if (!ptr || !max_chars)
        return;
    if (wide)
        utf8_to_utf16(text, -1, (u16*)(uptr)ptr, (i32)max_chars);
    else
        snprintf((char*)(uptr)ptr, max_chars, "%s", text);
}

BOOL finish_dialog(OpenFileName32* ofn, bool wide, bool save, const DialogArgs* args,
                   const char* host, i32 filter) {
    char win[1024];
    if (!vfs_guest_path(host, win, sizeof(win))) {
        // A path outside the mounted trees cannot be opened by the guest's
        // Win32 file APIs; report a cancel rather than hand back something
        // that would fail in a more confusing way.
        LOG_WARN("comdlg32: selected file is outside the guest filesystem: %s", host);
        return FALSE_;
    }
    if (save && args->def_ext[0]) {
        const char* slash = strrchr(win, '\\');
        const char* name = slash ? slash + 1 : win;
        if (!strchr(name, '.')) {
            usize n = strlen(win);
            const char* ext = args->def_ext;
            if (ext[0] == '.')
                ext++;
            if (ext[0] && n + strlen(ext) + 2 < sizeof(win))
                snprintf(win + n, sizeof(win) - n, ".%s", ext);
        }
    }

    const char* slash = strrchr(win, '\\');
    const char* name = slash ? slash + 1 : win;
    const char* dot = strrchr(name, '.');
    usize file_off_bytes = (usize)(name - win);
    usize ext_off_bytes = (dot && dot[1]) ? (usize)((dot - win) + 1) : 0;
    if (wide) {
        ofn->nFileOffset = (u16)utf8_to_utf16(win, (i32)file_off_bytes, nullptr, 0);
        ofn->nFileExtension = ext_off_bytes
                                  ? (u16)utf8_to_utf16(win, (i32)ext_off_bytes, nullptr, 0)
                                  : 0;
    } else {
        ofn->nFileOffset = (u16)file_off_bytes;
        ofn->nFileExtension = (u16)ext_off_bytes;
    }
    write_buffer(wide, ofn->lpstrFile, ofn->nMaxFile, win);
    if (ofn->lpstrFileTitle)
        write_buffer(wide, ofn->lpstrFileTitle, ofn->nMaxFileTitle, name);
    // The dialog API reports the chosen filter, 0-based; the Windows field is
    // 1-based.
    if (filter >= 0)
        ofn->nFilterIndex = (u32)filter + 1;
    return TRUE_;
}

// Multi-selection buffer: the directory once, then every selected file name,
// each NUL-terminated, followed by one extra NUL (Explorer-style OPENFILENAME).
BOOL finish_multi_dialog(OpenFileName32* ofn, bool wide, const DialogArgs* args,
                         char hosts[][UI_FILE_DIALOG_PATH], i32 count, i32 filter) {
    char win[UI_FILE_DIALOG_MAX_PATHS][1024];
    if (count > UI_FILE_DIALOG_MAX_PATHS)
        count = UI_FILE_DIALOG_MAX_PATHS;
    for (i32 i = 0; i < count; i++) {
        if (!vfs_guest_path(hosts[i], win[i], sizeof(win[i]))) {
            LOG_WARN("comdlg32: selected file is outside the guest filesystem: %s",
                     hosts[i]);
            return FALSE_;
        }
    }

    // All entries have to share one directory for the Windows buffer format.
    char dir[1024];
    snprintf(dir, sizeof(dir), "%s", win[0]);
    char* slash = strrchr(dir, '\\');
    if (!slash)
        return finish_dialog(ofn, wide, false, args, hosts[0], filter);
    *slash = 0;
    usize dir_len = strlen(dir);
    for (i32 i = 1; i < count; i++) {
        if (strncmp(win[i], dir, dir_len) != 0 || win[i][dir_len] != '\\')
            return finish_dialog(ofn, wide, false, args, hosts[0], filter);
    }

    usize dir_units = wide ? (usize)utf8_to_utf16(dir, -1, nullptr, 0) : dir_len;
    usize needed = dir_units + 2; // directory + NUL + final NUL
    for (i32 i = 0; i < count; i++) {
        const char* name = win[i] + dir_len + 1;
        needed += (wide ? (usize)utf8_to_utf16(name, -1, nullptr, 0) : strlen(name)) + 1;
    }
    if (!ofn->lpstrFile || needed > ofn->nMaxFile)
        return finish_dialog(ofn, wide, false, args, hosts[0], filter);

    const usize cap = ofn->nMaxFile;
    usize pos = 0;
    if (wide) {
        u16* buf = (u16*)(uptr)ofn->lpstrFile;
        pos += (usize)utf8_to_utf16(dir, -1, buf, (i32)cap);
        pos++;
        for (i32 i = 0; i < count; i++) {
            const char* name = win[i] + dir_len + 1;
            pos += (usize)utf8_to_utf16(name, -1, buf + pos, (i32)(cap - pos));
            pos++;
        }
        buf[pos] = 0;
    } else {
        char* buf = (char*)(uptr)ofn->lpstrFile;
        memcpy(buf, dir, dir_len + 1);
        pos = dir_len + 1;
        for (i32 i = 0; i < count; i++) {
            const char* name = win[i] + dir_len + 1;
            usize n = strlen(name);
            memcpy(buf + pos, name, n + 1);
            pos += n + 1;
        }
        buf[pos] = 0;
    }

    const char* first_name = win[0] + dir_len + 1;
    const char* dot = strrchr(first_name, '.');
    if (wide) {
        ofn->nFileOffset = (u16)(dir_units + 1);
        ofn->nFileExtension =
            (dot && dot[1])
                ? (u16)(dir_units + 1 +
                        (usize)utf8_to_utf16(first_name, (i32)((dot - first_name) + 1), nullptr, 0))
                : 0;
    } else {
        ofn->nFileOffset = (u16)(dir_len + 1);
        ofn->nFileExtension = (dot && dot[1])
                                  ? (u16)(dir_len + 1 + (usize)((dot - first_name) + 1))
                                  : 0;
    }
    if (ofn->lpstrFileTitle)
        write_buffer(wide, ofn->lpstrFileTitle, ofn->nMaxFileTitle, first_name);
    if (filter >= 0)
        ofn->nFilterIndex = (u32)filter + 1;
    return TRUE_;
}

BOOL open_file_name(void* param, bool wide, bool save) {
    g_last_error = 0;
    OpenFileName32* ofn = (OpenFileName32*)param;
    constexpr u32 kOpenFileNameSizeV400 = 76; // OPENFILENAME_SIZE_VERSION_400
    if (!ofn || ofn->lStructSize < kOpenFileNameSizeV400) {
        g_last_error = CDERR_STRUCTSIZE_;
        return FALSE_;
    }

    DialogArgs args;
    if (wide)
        fill_args_w(ofn, &args);
    else
        fill_args_a(ofn, &args);

    char location[1024] = {};
    if (args.initial[0] && vfs_resolve(args.initial, location, sizeof(location), save)) {
        if (args.initial_is_dir) {
            usize n = strlen(location);
            if (n + 1 < sizeof(location) && n && location[n - 1] != '/')
                snprintf(location + n, sizeof(location) - n, "/");
        }
    }
    if (!location[0] && vfs_cwd())
        vfs_resolve(vfs_cwd(), location, sizeof(location), save);

    const char* names[kMaxDialogFilters] = {};
    const char* patterns[kMaxDialogFilters] = {};
    for (i32 i = 0; i < args.filter_count && i < (i32)kMaxDialogFilters; i++) {
        names[i] = args.filter_names[i];
        patterns[i] = args.filter_patterns[i];
    }

    UiFileDialogRequest req = {};
    req.save = save;
    req.allow_many = args.allow_many && !save;
    req.sdl_window = user32_get_sdl_window(ofn->hwndOwner);
    req.title = args.title[0] ? args.title : nullptr;
    req.default_location = location[0] ? location : nullptr;
    req.filter_names = names;
    req.filter_patterns = patterns;
    req.filter_count = args.filter_count;

    char hosts[UI_FILE_DIALOG_MAX_PATHS][UI_FILE_DIALOG_PATH] = {};
    i32 filter = -1;
    i32 count = ui_bridge_file_dialog(&req, hosts, UI_FILE_DIALOG_MAX_PATHS, &filter);
    if (count <= 0)
        return FALSE_;
    if (count == 1 || !args.allow_many)
        return finish_dialog(ofn, wide, save, &args, hosts[0], filter);
    return finish_multi_dialog(ofn, wide, &args, hosts, count, filter);
}

i32 MEW4GAPI GetOpenFileNameA(void* ofn) {
    return open_file_name(ofn, false, false);
}

i32 MEW4GAPI GetOpenFileNameW(void* ofn) {
    return open_file_name(ofn, true, false);
}

i32 MEW4GAPI GetSaveFileNameA(void* ofn) {
    return open_file_name(ofn, false, true);
}

i32 MEW4GAPI GetSaveFileNameW(void* ofn) {
    return open_file_name(ofn, true, true);
}

// Common dialogs without a native counterpart here (colour, font, printer,
// find/replace). Report "the user cancelled" instead of failing the import.
i32 MEW4GAPI dialog_stub(void* arg) {
    (void)arg;
    g_last_error = 0;
    return 0;
}

u32 MEW4GAPI CommDlgExtendedError(void) {
    return g_last_error;
}

} // namespace

static const ModuleExport g_comdlg32_exports[] = {
    {"ChooseColorW", 0, (void*)&dialog_stub, nullptr},
    {"PrintDlgW", 0, (void*)&dialog_stub, nullptr},
    {"FindTextW", 0, (void*)&dialog_stub, nullptr},
    {"ReplaceTextW", 0, (void*)&dialog_stub, nullptr},
    {"GetOpenFileNameA", 0, (void*)&GetOpenFileNameA, nullptr},
    {"GetOpenFileNameW", 0, (void*)&GetOpenFileNameW, nullptr},
    {"GetSaveFileNameA", 0, (void*)&GetSaveFileNameA, nullptr},
    {"GetSaveFileNameW", 0, (void*)&GetSaveFileNameW, nullptr},
    {"ChooseFontW", 0, (void*)&dialog_stub, nullptr},
    {"PageSetupDlgW", 0, (void*)&dialog_stub, nullptr},
    {"CommDlgExtendedError", 0, (void*)&CommDlgExtendedError, nullptr},
};

void comdlg32_init(void) {
    module_register_builtin("comdlg32.dll", g_comdlg32_exports,
                            (u32)ARRAY_SIZE(g_comdlg32_exports), 0, nullptr);
}
