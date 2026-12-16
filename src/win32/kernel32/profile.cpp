#include "win32/kernel32/profile.h"
#include "win32/win32.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/sync.h"
#include "core/teb.h"
#include "module/module.h"
#include "vfs/vfs.h"

#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>
#include <ctype.h>
#include <strings.h>

struct IniDoc {
    char** lines;
    usize count;
    usize cap;
    bool wide;
};

static void free_doc(IniDoc* doc) {
    if (!doc)
        return;
    for (usize i = 0; i < doc->count; i++)
        free(doc->lines[i]);
    free(doc->lines);
    memset(doc, 0, sizeof(*doc));
}

static void add_line(IniDoc* doc, const char* text) {
    if (doc->count == doc->cap) {
        usize ncap = doc->cap ? doc->cap * 2 : 16;
        char** nl = (char**)realloc(doc->lines, ncap * sizeof(char*));
        if (!nl)
            return;
        doc->lines = nl;
        doc->cap = ncap;
    }
    doc->lines[doc->count++] = strdup(text ? text : "");
}

static bool split_lines(IniDoc* doc, const char* text) {
    const char* p = text;
    while (*p) {
        const char* start = p;
        while (*p && *p != '\n')
            p++;
        usize len = (usize)(p - start);
        if (len && start[len - 1] == '\r')
            len--;
        char* line = (char*)malloc(len + 1);
        if (!line)
            return false;
        memcpy(line, start, len);
        line[len] = 0;
        if (doc->count == doc->cap) {
            usize ncap = doc->cap ? doc->cap * 2 : 16;
            char** nl = (char**)realloc(doc->lines, ncap * sizeof(char*));
            if (!nl) {
                free(line);
                return false;
            }
            doc->lines = nl;
            doc->cap = ncap;
        }
        doc->lines[doc->count++] = line;
        if (*p == '\n')
            p++;
    }
    return true;
}

static char* read_host(const char* host, usize* size) {
    int fd = open(host, O_RDONLY);
    if (fd < 0) {
        *size = 0;
        return nullptr;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 0) {
        close(fd);
        return nullptr;
    }
    usize n = (usize)st.st_size;
    char* data = (char*)malloc(n + 1);
    if (!data) {
        close(fd);
        return nullptr;
    }
    usize off = 0;
    while (off < n) {
        ssize_t r = read(fd, data + off, n - off);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            free(data);
            close(fd);
            return nullptr;
        }
        if (r == 0)
            break;
        off += (usize)r;
    }
    close(fd);
    data[off] = 0;
    *size = off;
    return data;
}

static bool write_host(const char* host, const char* data, usize size) {
    int fd = open(host, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return false;
    usize off = 0;
    while (off < size) {
        ssize_t w = write(fd, data + off, size - off);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            return false;
        }
        off += (usize)w;
    }
    close(fd);
    return true;
}

static bool resolve_ini(const char* guest, char* host, usize cap, bool for_write) {
    if (!guest || !*guest)
        return false;
    bool has_path = strchr(guest, ':') || strchr(guest, '\\') || strchr(guest, '/');
    if (!has_path) {
        char win_path[1024];
        snprintf(win_path, sizeof(win_path), "C:\\Windows\\%s", guest);
        if (vfs_resolve(win_path, host, cap, for_write)) {
            if (for_write || access(host, R_OK) == 0)
                return true;
        }
    }
    return vfs_resolve(guest, host, cap, for_write);
}

static bool ensure_parent(const char* guest) {
    char dir[1024];
    usize n = strlen(guest);
    if (n >= sizeof(dir))
        return false;
    memcpy(dir, guest, n + 1);
    char* slash = strrchr(dir, '\\');
    char* slash2 = strrchr(dir, '/');
    if (slash2 > slash)
        slash = slash2;
    if (!slash)
        return true;
    if (slash == dir + 2 && dir[1] == ':')
        slash[1] = 0;
    else
        *slash = 0;
    if (!dir[0])
        return true;
    return vfs_ensure_dir(dir);
}

static mew4g_mutex_t g_profile_lock = MEW4G_MUTEX_INITIALIZER;

static bool read_doc_locked(const char* guest, IniDoc* doc, char* host, usize host_cap) {
    memset(doc, 0, sizeof(*doc));
    if (!resolve_ini(guest, host, host_cap, false))
        return false;
    usize size = 0;
    char* raw = read_host(host, &size);
    if (!raw) {
        // A missing file is treated as an empty document.
        return true;
    }
    if (size >= 2 && (u8)raw[0] == 0xff && (u8)raw[1] == 0xfe) {
        doc->wide = true;
        i32 chars = (i32)((size - 2) / 2);
        i32 need = utf16_to_utf8((const u16*)(raw + 2), chars, nullptr, 0);
        char* text = (char*)malloc((usize)need + 1);
        if (!text) {
            free(raw);
            return false;
        }
        utf16_to_utf8((const u16*)(raw + 2), chars, text, need + 1);
        bool ok = split_lines(doc, text);
        free(text);
        free(raw);
        return ok;
    }
    bool ok = split_lines(doc, raw);
    free(raw);
    return ok;
}

static bool read_doc(const char* guest, IniDoc* doc, char* host, usize host_cap) {
    mew4g_mutex_lock(&g_profile_lock);
    bool ok = read_doc_locked(guest, doc, host, host_cap);
    mew4g_mutex_unlock(&g_profile_lock);
    return ok;
}

static bool write_doc(const char* guest, IniDoc* doc, const char* host) {
    (void)host;
    char path[1024];
    if (!ensure_parent(guest))
        return false;
    if (!resolve_ini(guest, path, sizeof(path), true))
        return false;
    usize total = 0;
    for (usize i = 0; i < doc->count; i++)
        total += strlen(doc->lines[i]) + 1;
    if (total == 0)
        total = 1;
    char* text = (char*)malloc(total + 1);
    if (!text)
        return false;
    usize pos = 0;
    for (usize i = 0; i < doc->count; i++) {
        usize len = strlen(doc->lines[i]);
        memcpy(text + pos, doc->lines[i], len);
        pos += len;
        text[pos++] = '\n';
    }
    bool ok;
    if (doc->wide) {
        i32 need = utf8_to_utf16(text, (i32)pos, nullptr, 0);
        u16* wide = (u16*)malloc(((usize)need + 2) * 2);
        if (!wide) {
            free(text);
            return false;
        }
        wide[0] = 0xfeff;
        utf8_to_utf16(text, (i32)pos, wide + 1, need + 1);
        ok = write_host(path, (const char*)wide, ((usize)need + 1) * 2);
        free(wide);
    } else {
        ok = write_host(path, text, pos);
    }
    free(text);
    return ok;
}

static char* trim(char* s) {
    while (*s && isspace((u8)*s))
        s++;
    usize n = strlen(s);
    while (n && isspace((u8)s[n - 1]))
        s[--n] = 0;
    return s;
}

static bool is_section_line(const char* line, const char* section) {
    char buf[512];
    strncpy(buf, line, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    char* t = trim(buf);
    if (t[0] != '[')
        return false;
    char* end = strchr(t, ']');
    if (!end)
        return false;
    *end = 0;
    return strcasecmp(t + 1, section) == 0;
}

static bool is_key_line(const char* line, const char* key, char* value_out, usize value_cap,
                        usize* value_len) {
    char buf[2048];
    strncpy(buf, line, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    char* t = trim(buf);
    if (!*t || t[0] == ';')
        return false;
    char* eq = strchr(t, '=');
    if (!eq)
        return false;
    *eq = 0;
    char* k = trim(t);
    if (strcasecmp(k, key) != 0)
        return false;
    char* v = trim(eq + 1);
    usize vlen = strlen(v);
    if (value_out && value_cap) {
        usize c = vlen < value_cap - 1 ? vlen : value_cap - 1;
        memcpy(value_out, v, c);
        value_out[c] = 0;
        if (value_len)
            *value_len = c;
    } else if (value_len) {
        *value_len = vlen;
    }
    return true;
}

static bool find_section(IniDoc* doc, const char* section, usize* header, usize* next) {
    for (usize i = 0; i < doc->count; i++) {
        if (is_section_line(doc->lines[i], section)) {
            *header = i;
            usize j = i + 1;
            while (j < doc->count) {
                char buf[512];
                strncpy(buf, doc->lines[j], sizeof(buf) - 1);
                buf[sizeof(buf) - 1] = 0;
                char* t = trim(buf);
                if (t[0] == '[')
                    break;
                j++;
            }
            *next = j;
            return true;
        }
    }
    return false;
}

static bool find_key(IniDoc* doc, const char* section, const char* key, usize* line,
                     char* value_out, usize value_cap, usize* value_len) {
    usize header = 0, next = 0;
    if (!find_section(doc, section, &header, &next))
        return false;
    for (usize i = header + 1; i < next; i++) {
        if (is_key_line(doc->lines[i], key, value_out, value_cap, value_len)) {
            *line = i;
            return true;
        }
    }
    return false;
}

static void remove_line(IniDoc* doc, usize index) {
    if (index >= doc->count)
        return;
    free(doc->lines[index]);
    for (usize i = index; i + 1 < doc->count; i++)
        doc->lines[i] = doc->lines[i + 1];
    doc->count--;
}

static void insert_line(IniDoc* doc, usize index, const char* text) {
    if (doc->count == doc->cap) {
        usize ncap = doc->cap ? doc->cap * 2 : 16;
        char** nl = (char**)realloc(doc->lines, ncap * sizeof(char*));
        if (!nl)
            return;
        doc->lines = nl;
        doc->cap = ncap;
    }
    if (index > doc->count)
        index = doc->count;
    for (usize i = doc->count; i > index; i--)
        doc->lines[i] = doc->lines[i - 1];
    doc->lines[index] = strdup(text ? text : "");
    doc->count++;
}

static u32 copy_string(const char* src, char* out, u32 size) {
    if (!out || size == 0)
        return 0;
    usize len = strlen(src);
    // Windows strips trailing spaces from profile defaults, but not tabs or
    // other whitespace, and does not strip leading spaces.
    while (len && src[len - 1] == ' ')
        --len;
    u32 n = (u32)(len < size - 1 ? len : size - 1);
    memcpy(out, src, n);
    out[n] = 0;
    return n;
}

enum class ProfileList { Sections, Keys, Pairs };

// Write one item into a double-NUL-terminated result, reserving both
// terminators on truncation. pos counts each item's terminating NUL.
template <typename Char>
static bool profile_list_add(Char* out, u32 size, u32* pos, const char* text) {
    u16 wide[2048];
    u32 len;
    if (sizeof(Char) == 1) {
        len = (u32)strlen(text);
    } else {
        len = (u32)utf8_to_utf16(text, -1, wide, (i32)ARRAY_SIZE(wide));
    }
    u32 remaining = size - *pos;
    bool fits = len + 1 < remaining;
    u32 copy = fits ? len : (remaining >= 2 ? remaining - 2 : 0);
    for (u32 i = 0; i < copy; ++i)
        out[*pos + i] = sizeof(Char) == 1 ? (Char)(u8)text[i] : (Char)wide[i];
    *pos += copy;
    if (!fits) {
        if (size >= 2) { out[size - 2] = 0; out[size - 1] = 0; }
        else if (size) out[0] = 0;
        return false;
    }
    out[(*pos)++] = 0;
    return true;
}

template <typename Char>
static u32 profile_list(IniDoc* doc, const char* section, Char* out, u32 size,
                        ProfileList kind) {
    if (!out || !size) return 0;
    out[0] = 0;
    if (size > 1) out[1] = 0;
    usize start = 0, end = doc->count;
    if (kind != ProfileList::Sections) {
        if (!section || !find_section(doc, section, &start, &end)) return 0;
        ++start;
    }
    u32 pos = 0;
    for (usize i = start; i < end; ++i) {
        char line[2048];
        strncpy(line, doc->lines[i], sizeof(line) - 1);
        line[sizeof(line) - 1] = 0;
        char* text = trim(line);
        if (kind == ProfileList::Sections) {
            if (*text != '[') continue;
            char* close = strchr(++text, ']');
            if (!close) continue;
            *close = 0;
        } else {
            if (!*text || *text == ';') continue;
            char* eq = strchr(text, '=');
            if (!eq) continue;
            if (kind == ProfileList::Keys) { *eq = 0; text = trim(text); }
        }
        if (!profile_list_add(out, size, &pos, text)) return size >= 2 ? size - 2 : 0;
    }
    if (pos < size) out[pos] = 0;
    return pos;
}

static bool set_value(IniDoc* doc, const char* section, const char* key, const char* value) {
    if (!section || !*section)
        return false;
    if (!key) {
        usize header = 0, next = 0;
        if (!find_section(doc, section, &header, &next))
            return true;
        while (next > header)
            remove_line(doc, --next);
        return true;
    }
    usize line = 0;
    usize old_len = 0;
    if (find_key(doc, section, key, &line, nullptr, 0, &old_len)) {
        if (!value) {
            remove_line(doc, line);
            return true;
        }
        usize need = strlen(key) + strlen(value) + 2;
        char* newline = (char*)malloc(need);
        if (!newline)
            return false;
        snprintf(newline, need, "%s=%s", key, value);
        free(doc->lines[line]);
        doc->lines[line] = newline;
        return true;
    }
    if (!value)
        return true;
    usize header = 0, next = 0;
    if (!find_section(doc, section, &header, &next)) {
        char hdr[512];
        snprintf(hdr, sizeof(hdr), "[%s]", section);
        add_line(doc, hdr);
        char* newline = (char*)malloc(strlen(key) + strlen(value) + 2);
        if (!newline)
            return false;
        sprintf(newline, "%s=%s", key, value);
        add_line(doc, newline);
        free(newline);
        return true;
    }
    char* newline = (char*)malloc(strlen(key) + strlen(value) + 2);
    if (!newline)
        return false;
    sprintf(newline, "%s=%s", key, value);
    insert_line(doc, next, newline);
    free(newline);
    return true;
}

static void win_ini(char* out, usize cap) {
    snprintf(out, cap, "C:\\Windows\\win.ini");
}

extern "C" {

u32 MEW4GAPI GetPrivateProfileStringA(const char* section, const char* key,
                                    const char* def, char* out, u32 size,
                                    const char* file) {
    if (!out || size == 0)
        return 0;
    if (!file)
        file = "C:\\Windows\\win.ini";
    IniDoc doc;
    char host[1024];
    if (!read_doc(file, &doc, host, sizeof(host))) {
        if (!section || !key) {
            out[0] = 0; if (size > 1) out[1] = 0; return 0;
        }
        return copy_string(def ? def : "", out, size);
    }
    if (!section || !key) {
        u32 n = profile_list(&doc, section, out, size,
                             section ? ProfileList::Keys : ProfileList::Sections);
        free_doc(&doc);
        return n;
    }
    usize line = 0, vlen = 0;
    char value_buf[2048];
    u32 n;
    if (find_key(&doc, section, key, &line, value_buf, sizeof(value_buf), &vlen)) {
        const char* value = value_buf;
        if (vlen >= 2 && (value[0] == '\'' || value[0] == '"') &&
            value[vlen - 1] == value[0]) {
            ++value;
            vlen -= 2;
        }
        n = (u32)(vlen < size - 1 ? vlen : size - 1);
        memcpy(out, value, n);
        out[n] = 0;
    } else {
        n = copy_string(def ? def : "", out, size);
    }
    free_doc(&doc);
    return n;
}

u32 MEW4GAPI GetPrivateProfileStringW(const u16* section, const u16* key, const u16* def,
                                    u16* out, u32 size, const u16* file) {
    char s[512] = {}, k[512] = {}, d[1024] = {}, f[1024] = {};
    utf16_to_utf8(section, -1, s, sizeof(s));
    utf16_to_utf8(key, -1, k, sizeof(k));
    utf16_to_utf8(def, -1, d, sizeof(d));
    utf16_to_utf8(file, -1, f, sizeof(f));
    if (!out || size == 0) return 0;
    if (!section || !key) {
        IniDoc doc;
        char host[1024];
        if (!read_doc(file ? f : "C:\\Windows\\win.ini", &doc, host, sizeof(host))) {
            out[0] = 0; if (size > 1) out[1] = 0; return 0;
        }
        u32 n = profile_list(&doc, section ? s : nullptr, out, size,
                             section ? ProfileList::Keys : ProfileList::Sections);
        free_doc(&doc);
        return n;
    }
    char tmp[8192];
    u32 n = GetPrivateProfileStringA(s, k, def ? d : nullptr, tmp, sizeof(tmp), file ? f : nullptr);
    i32 need = utf8_to_utf16(tmp, (i32)n, out, (i32)size);
    if ((u32)need >= size) out[size - 1] = 0;
    return (u32)need < size ? (u32)need : size - 1;
}

u32 MEW4GAPI GetPrivateProfileIntA(const char* section, const char* key, i32 def,
                                  const char* file) {
    if (!section || !key)
        return (u32)def;
    char buf[128];
    if (!GetPrivateProfileStringA(section, key, "", buf, sizeof(buf), file))
        return (u32)def;
    // Windows parses profile integers as decimal (leading 0 is NOT octal),
    // except 0x/0X hex prefixes which Windows does accept.
    const char* p = buf;
    while (*p == ' ' || *p == '\t')
        p++;
    int base = (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) ? 16 : 10;
    char* end = nullptr;
    unsigned long v = strtoul(p, &end, base);
    if (end == p)
        return 0;
    return (u32)v;
}

u32 MEW4GAPI GetPrivateProfileIntW(const u16* section, const u16* key, i32 def,
                                   const u16* file) {
    char s[512], k[512], f[1024];
    utf16_to_utf8(section, -1, s, sizeof(s));
    utf16_to_utf8(key, -1, k, sizeof(k));
    utf16_to_utf8(file, -1, f, sizeof(f));
    return GetPrivateProfileIntA(section ? s : nullptr, key ? k : nullptr, def,
                                 file ? f : nullptr);
}

u32 MEW4GAPI GetPrivateProfileSectionNamesA(char* out, u32 size, const char* file) {
    if (!out || size == 0)
        return 0;
    if (!file)
        file = "C:\\Windows\\win.ini";
    IniDoc doc;
    char host[1024];
    if (!read_doc(file, &doc, host, sizeof(host))) {
        out[0] = 0; if (size > 1) out[1] = 0; return 0;
    }
    u32 n = profile_list(&doc, nullptr, out, size, ProfileList::Sections);
    free_doc(&doc);
    return n;
}

u32 MEW4GAPI GetPrivateProfileSectionNamesW(u16* out, u32 size, const u16* file) {
    if (!out || !size) return 0;
    char f[1024] = {};
    utf16_to_utf8(file, -1, f, sizeof(f));
    IniDoc doc;
    char host[1024];
    if (!read_doc(file ? f : "C:\\Windows\\win.ini", &doc, host, sizeof(host))) {
        out[0] = 0; if (size > 1) out[1] = 0; return 0;
    }
    u32 n = profile_list(&doc, nullptr, out, size, ProfileList::Sections);
    free_doc(&doc);
    return n;
}

u32 MEW4GAPI GetPrivateProfileSectionA(const char* section, char* out, u32 size,
                                      const char* file) {
    if (!out || !size) return 0;
    if (!file)
        file = "C:\\Windows\\win.ini";
    IniDoc doc;
    char host[1024];
    if (!read_doc(file, &doc, host, sizeof(host))) {
        out[0] = 0; if (size > 1) out[1] = 0; return 0;
    }
    u32 n = profile_list(&doc, section, out, size, ProfileList::Pairs);
    free_doc(&doc);
    return n;
}

u32 MEW4GAPI GetPrivateProfileSectionW(const u16* section, u16* out, u32 size,
                                      const u16* file) {
    if (!out || !size) return 0;
    char s[512] = {}, f[1024] = {};
    utf16_to_utf8(section, -1, s, sizeof(s));
    utf16_to_utf8(file, -1, f, sizeof(f));
    IniDoc doc;
    char host[1024];
    if (!read_doc(file ? f : "C:\\Windows\\win.ini", &doc, host, sizeof(host))) {
        out[0] = 0; if (size > 1) out[1] = 0; return 0;
    }
    u32 n = profile_list(&doc, section ? s : nullptr, out, size, ProfileList::Pairs);
    free_doc(&doc);
    return n;
}

BOOL MEW4GAPI WritePrivateProfileStringA(const char* section, const char* key,
                                       const char* value, const char* file) {
    if (!section && !key && !value)
        return TRUE_;
    if (!section)
        return FALSE_;
    if (!file) {
        // A NULL file name means Win.ini, like the read APIs already assume.
        char win[1024];
        win_ini(win, sizeof(win));
        return WritePrivateProfileStringA(section, key, value, win);
    }
    // Serialize the read-modify-write so two guest threads cannot lose each
    // other's keys or leave a partially rewritten file.
    mew4g_mutex_lock(&g_profile_lock);
    IniDoc doc;
    char host[1024];
    bool ok = read_doc_locked(file, &doc, host, sizeof(host));
    if (ok)
        ok = set_value(&doc, section, key, value);
    if (ok)
        ok = write_doc(file, &doc, host);
    free_doc(&doc);
    mew4g_mutex_unlock(&g_profile_lock);
    return ok ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI WritePrivateProfileStringW(const u16* section, const u16* key,
                                       const u16* value, const u16* file) {
    char s[512], k[512], v[1024], f[1024];
    utf16_to_utf8(section, -1, s, sizeof(s));
    utf16_to_utf8(key, -1, k, sizeof(k));
    utf16_to_utf8(value, -1, v, sizeof(v));
    utf16_to_utf8(file, -1, f, sizeof(f));
    return WritePrivateProfileStringA(section ? s : nullptr, key ? k : nullptr,
                                      value ? v : nullptr, file ? f : nullptr);
}

u32 MEW4GAPI GetProfileStringA(const char* section, const char* key, const char* def,
                             char* out, u32 size) {
    char file[1024];
    win_ini(file, sizeof(file));
    return GetPrivateProfileStringA(section, key, def, out, size, file);
}

u32 MEW4GAPI GetProfileStringW(const u16* section, const u16* key, const u16* def,
                             u16* out, u32 size) {
    char file[1024];
    win_ini(file, sizeof(file));
    u16 wfile[1024];
    utf8_to_utf16(file, -1, wfile, 1024);
    return GetPrivateProfileStringW(section, key, def, out, size, wfile);
}

u32 MEW4GAPI GetProfileIntA(const char* section, const char* key, i32 def) {
    char file[1024];
    win_ini(file, sizeof(file));
    return GetPrivateProfileIntA(section, key, def, file);
}

u32 MEW4GAPI GetProfileIntW(const u16* section, const u16* key, i32 def) {
    char file[1024];
    win_ini(file, sizeof(file));
    char s[512], k[512];
    utf16_to_utf8(section, -1, s, sizeof(s));
    utf16_to_utf8(key, -1, k, sizeof(k));
    return GetPrivateProfileIntA(s, k, def, file);
}

BOOL MEW4GAPI WriteProfileStringA(const char* section, const char* key, const char* value) {
    char file[1024];
    win_ini(file, sizeof(file));
    return WritePrivateProfileStringA(section, key, value, file);
}

BOOL MEW4GAPI WriteProfileStringW(const u16* section, const u16* key, const u16* value) {
    char file[1024];
    win_ini(file, sizeof(file));
    u16 wfile[1024];
    utf8_to_utf16(file, -1, wfile, 1024);
    return WritePrivateProfileStringW(section, key, value, wfile);
}

} // extern "C"

static const ModuleExport g_profile_exports[] = {
    {"GetPrivateProfileStringA", 0, (void*)(uptr)&GetPrivateProfileStringA, nullptr},
    {"GetPrivateProfileStringW", 0, (void*)(uptr)&GetPrivateProfileStringW, nullptr},
    {"GetPrivateProfileIntA", 0, (void*)(uptr)&GetPrivateProfileIntA, nullptr},
    {"GetPrivateProfileIntW", 0, (void*)(uptr)&GetPrivateProfileIntW, nullptr},
    {"GetPrivateProfileSectionA", 0, (void*)(uptr)&GetPrivateProfileSectionA, nullptr},
    {"GetPrivateProfileSectionW", 0, (void*)(uptr)&GetPrivateProfileSectionW, nullptr},
    {"GetPrivateProfileSectionNamesA", 0, (void*)(uptr)&GetPrivateProfileSectionNamesA, nullptr},
    {"GetPrivateProfileSectionNamesW", 0, (void*)(uptr)&GetPrivateProfileSectionNamesW, nullptr},
    {"WritePrivateProfileStringA", 0, (void*)(uptr)&WritePrivateProfileStringA, nullptr},
    {"WritePrivateProfileStringW", 0, (void*)(uptr)&WritePrivateProfileStringW, nullptr},
    {"GetProfileStringA", 0, (void*)(uptr)&GetProfileStringA, nullptr},
    {"GetProfileStringW", 0, (void*)(uptr)&GetProfileStringW, nullptr},
    {"GetProfileIntA", 0, (void*)(uptr)&GetProfileIntA, nullptr},
    {"GetProfileIntW", 0, (void*)(uptr)&GetProfileIntW, nullptr},
    {"WriteProfileStringA", 0, (void*)(uptr)&WriteProfileStringA, nullptr},
    {"WriteProfileStringW", 0, (void*)(uptr)&WriteProfileStringW, nullptr},
};

void profile_init(void) {
    Module* m = module_find("kernel32.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < ARRAY_SIZE(g_profile_exports); i++) {
        if (module_set_export_fn(m, g_profile_exports[i].name,
                                 g_profile_exports[i].fn))
            installed++;
        else if (module_add_export(m, g_profile_exports[i].name,
                                   g_profile_exports[i].fn))
            installed++;
    }
    LOG_DEBUG("kernel32: installed %u profile/INI exports", installed);
}
