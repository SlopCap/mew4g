// version.dll: VS_VERSIONINFO queries.
//
// Rayman Origins imports GetFileVersionInfoSizeW/GetFileVersionInfoW/
// VerQueryValueW from VERSION.dll; the module did not exist, so the executable
// could not be loaded at all.
//
// mew4g does not carry a full version-resource reader for every module. The
// block below is a well-formed VS_VERSIONINFO tree with a plausible
// VS_FIXEDFILEINFO (1.0.0.0, VOS_NT_WINDOWS32, VFT_APP), the standard
// 0409/04B0 translation and the usual StringFileInfo keys. VerQueryValue then
// parses the block it just handed to the caller, so both "\\" and the
// VarFileInfo/StringFileInfo paths work.

#include "win32/win32.h"
#include "core/log.h"
#include "core/teb.h"
#include "core/strings.h"
#include "module/module.h"
#include "vfs/vfs.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

constexpr u32 kFixedSignature = 0xFEEF04BD;
constexpr u16 kLang = 0x0409;
constexpr u16 kCodePage = 0x04B0;

struct VersionBlock {
    u8* data;
    u32 size;
    u32 cap;
};

static void vb_align4(VersionBlock* vb) {
    while (vb->size & 3)
        vb->data[vb->size++] = 0;
}

static void vb_u16(VersionBlock* vb, u16 value) {
    memcpy(vb->data + vb->size, &value, sizeof(value));
    vb->size += sizeof(value);
}

static void vb_u32(VersionBlock* vb, u32 value) {
    memcpy(vb->data + vb->size, &value, sizeof(value));
    vb->size += sizeof(value);
}

static void vb_wstr(VersionBlock* vb, const char* text) {
    u16 wide[256];
    i32 n = utf8_to_utf16(text, -1, wide, (i32)ARRAY_SIZE(wide));
    if (n < 0)
        n = 0;
    memcpy(vb->data + vb->size, wide, (usize)(n + 1) * sizeof(u16));
    vb->size += (u32)(n + 1) * sizeof(u16);
}

// Writes one child node and returns the offset of its wLength field.
static u32 begin_node(VersionBlock* vb, const char* key, u16 type, u16 value_len) {
    u32 at = vb->size;
    vb_u16(vb, 0);        // wLength, patched by end_node
    vb_u16(vb, value_len); // wValueLength (bytes for binary, words for text)
    vb_u16(vb, type);
    vb_wstr(vb, key);
    vb_align4(vb);
    return at;
}

static void end_node(VersionBlock* vb, u32 at) {
    u16 len = (u16)(vb->size - at);
    memcpy(vb->data + at, &len, sizeof(len));
}

static u32 build_version_block(u8* out, u32 cap, const char* filename) {
    (void)filename;
    const char* const keys[][2] = {
        {"CompanyName", "Ubisoft"},
        {"FileDescription", "Rayman Origins"},
        {"FileVersion", "1.0.0.0"},
        {"InternalName", "RaymanOrigins"},
        {"LegalCopyright", "Ubisoft"},
        {"OriginalFilename", "Rayman Origins.exe"},
        {"ProductName", "Rayman Origins"},
        {"ProductVersion", "1.0.0.0"},
    };
    VersionBlock vb = {out, 0, cap};

    u32 root = begin_node(&vb, "VS_VERSION_INFO", 0, 13 * sizeof(u32));
    // VS_FIXEDFILEINFO
    vb_u32(&vb, kFixedSignature);
    vb_u32(&vb, 0x00010000); // dwStrucVersion
    vb_u32(&vb, 0x00010000); // dwFileVersionMS = 1.0
    vb_u32(&vb, 0x00000000); // dwFileVersionLS = 0.0
    vb_u32(&vb, 0x00010000); // dwProductVersionMS
    vb_u32(&vb, 0x00000000); // dwProductVersionLS
    vb_u32(&vb, 0x3F);       // dwFileFlagsMask
    vb_u32(&vb, 0x00);       // dwFileFlags
    vb_u32(&vb, 0x40004);    // dwFileOS = VOS_NT_WINDOWS32
    vb_u32(&vb, 0x01);       // dwFileType = VFT_APP
    vb_u32(&vb, 0x00);       // dwFileSubtype
    vb_u32(&vb, 0x00);       // dwFileDateMS
    vb_u32(&vb, 0x00);       // dwFileDateLS
    vb_align4(&vb);

    // StringFileInfo / 040904B0 / entries
    u32 sfi = begin_node(&vb, "StringFileInfo", 1, 0);
    u32 table = begin_node(&vb, "040904B0", 1, 0);
    for (u32 i = 0; i < ARRAY_SIZE(keys); i++) {
        u32 str = begin_node(&vb, keys[i][0], 1, 0);
        u32 value_at = vb.size;
        vb_wstr(&vb, keys[i][1]);
        u16 words = (u16)((vb.size - value_at) / sizeof(u16));
        memcpy(vb.data + str + 2, &words, sizeof(words));
        vb_align4(&vb);
        end_node(&vb, str);
    }
    end_node(&vb, table);
    end_node(&vb, sfi);

    // VarFileInfo / Translation
    u32 vfi = begin_node(&vb, "VarFileInfo", 1, 0);
    u32 trans = begin_node(&vb, "Translation", 0, sizeof(u32));
    vb_u16(&vb, kLang);
    vb_u16(&vb, kCodePage);
    vb_align4(&vb);
    end_node(&vb, trans);
    end_node(&vb, vfi);

    end_node(&vb, root);
    return vb.size;
}

static const char* path_basename(const char* path) {
    const char* s1 = strrchr(path, '\\');
    const char* s2 = strrchr(path, '/');
    const char* s = s1 > s2 ? s1 : s2;
    return s ? s + 1 : path;
}

static bool extract_pe_rt_version(const u8* img, usize img_size, bool mapped,
                                  u8* out, u32 out_cap, u32* out_size) {
    if (!img || img_size < 0x40)
        return false;
    u16 mz = 0;
    memcpy(&mz, img, 2);
    if (mz != 0x5A4D)
        return false;
    u32 lfanew = 0;
    memcpy(&lfanew, img + 0x3C, 4);
    if (lfanew > img_size || img_size - lfanew < 24)
        return false;
    u32 pe_sig = 0;
    memcpy(&pe_sig, img + lfanew, 4);
    if (pe_sig != 0x00004550)
        return false;
    u16 num_sec = 0, opt_size = 0;
    memcpy(&num_sec, img + lfanew + 6, 2);
    memcpy(&opt_size, img + lfanew + 20, 2);
    usize opt_off = (usize)lfanew + 24;
    if (opt_off + opt_size > img_size || opt_size < 120)
        return false;
    u16 magic = 0;
    memcpy(&magic, img + opt_off, 2);
    usize dd_off = 0;
    if (magic == 0x010B && opt_size >= 96 + 3 * 8)
        dd_off = opt_off + 96 + 2 * 8;
    else if (magic == 0x020B && opt_size >= 112 + 3 * 8)
        dd_off = opt_off + 112 + 2 * 8;
    else
        return false;
    u32 rsrc_rva = 0, rsrc_sz = 0;
    memcpy(&rsrc_rva, img + dd_off, 4);
    memcpy(&rsrc_sz, img + dd_off + 4, 4);
    if (!rsrc_rva || rsrc_sz < 16)
        return false;
    usize sec_off = opt_off + opt_size;
    if (!mapped && (sec_off + (usize)num_sec * 40 > img_size))
        return false;

    auto rva_to_ptr = [&](u32 rva, u32 need) -> const u8* {
        if (mapped) {
            if ((usize)rva > img_size || (usize)need > img_size - rva)
                return nullptr;
            return img + rva;
        }
        for (u16 i = 0; i < num_sec; i++) {
            const u8* sh = img + sec_off + (usize)i * 40;
            u32 va = 0, raw_sz = 0, raw_ptr = 0;
            memcpy(&va, sh + 12, 4);
            memcpy(&raw_sz, sh + 16, 4);
            memcpy(&raw_ptr, sh + 20, 4);
            if (rva >= va && (u64)(rva - va) + need <= raw_sz) {
                usize off = (usize)raw_ptr + (rva - va);
                if (off <= img_size && (usize)need <= img_size - off)
                    return img + off;
            }
        }
        return nullptr;
    };

    const u8* dir1 = rva_to_ptr(rsrc_rva, 16);
    if (!dir1)
        return false;
    u16 named1 = 0, id1 = 0;
    memcpy(&named1, dir1 + 12, 2);
    memcpy(&id1, dir1 + 14, 2);
    u32 total1 = (u32)named1 + (u32)id1;
    const u8* ent1 = rva_to_ptr(rsrc_rva + 16, total1 * 8);
    if (!ent1)
        return false;
    u32 dir2_off = 0;
    bool found = false;
    for (u32 i = named1; i < total1; i++) {
        u32 name_id = 0, off = 0;
        memcpy(&name_id, ent1 + i * 8, 4);
        memcpy(&off, ent1 + i * 8 + 4, 4);
        if (name_id == 16 && (off & 0x80000000u)) {
            dir2_off = off & 0x7FFFFFFFu;
            found = true;
            break;
        }
    }
    if (!found)
        return false;
    const u8* dir2 = rva_to_ptr(rsrc_rva + dir2_off, 16);
    if (!dir2)
        return false;
    u16 named2 = 0, id2 = 0;
    memcpy(&named2, dir2 + 12, 2);
    memcpy(&id2, dir2 + 14, 2);
    if ((u32)named2 + (u32)id2 == 0)
        return false;
    const u8* ent2 = rva_to_ptr(rsrc_rva + dir2_off + 16, 8);
    if (!ent2)
        return false;
    u32 off2 = 0;
    memcpy(&off2, ent2 + 4, 4);
    if (!(off2 & 0x80000000u))
        return false;
    u32 dir3_off = off2 & 0x7FFFFFFFu;
    const u8* dir3 = rva_to_ptr(rsrc_rva + dir3_off, 16);
    if (!dir3)
        return false;
    u16 named3 = 0, id3 = 0;
    memcpy(&named3, dir3 + 12, 2);
    memcpy(&id3, dir3 + 14, 2);
    if ((u32)named3 + (u32)id3 == 0)
        return false;
    const u8* ent3 = rva_to_ptr(rsrc_rva + dir3_off + 16, 8);
    if (!ent3)
        return false;
    u32 data_ent_off = 0;
    memcpy(&data_ent_off, ent3 + 4, 4);
    if (data_ent_off & 0x80000000u)
        return false;
    const u8* data_ent = rva_to_ptr(rsrc_rva + data_ent_off, 16);
    if (!data_ent)
        return false;
    u32 data_rva = 0, data_sz = 0;
    memcpy(&data_rva, data_ent, 4);
    memcpy(&data_sz, data_ent + 4, 4);
    if (data_sz < 6 || data_sz > 65536)
        return false;
    const u8* ver_ptr = rva_to_ptr(data_rva, data_sz);
    if (!ver_ptr)
        return false;
    *out_size = data_sz;
    if (out && out_cap >= data_sz)
        memcpy(out, ver_ptr, data_sz);
    return true;
}

static bool load_version_block(const char* file, u8* out, u32 out_cap, u32* out_size) {
    if (!file || !file[0])
        return false;
    const char* base = path_basename(file);
    Module* m = module_find(base);
    if (m && m->base && m->size) {
        if (extract_pe_rt_version((const u8*)(uptr)m->base, m->size, true,
                                  out, out_cap, out_size))
            return true;
    }
    char host[1024];
    bool exists_on_disk = false;
    if (vfs_resolve(file, host, sizeof(host), false) && access(host, R_OK) == 0) {
        exists_on_disk = true;
        int fd = open(host, O_RDONLY);
        if (fd >= 0) {
            struct stat st;
            if (fstat(fd, &st) == 0 && st.st_size > 0 && st.st_size <= 64 * 1024 * 1024) {
                usize sz = (usize)st.st_size;
                u8* buf = (u8*)malloc(sz);
                if (buf) {
                    usize got = 0;
                    while (got < sz) {
                        ssize_t r = read(fd, buf + got, sz - got);
                        if (r <= 0)
                            break;
                        got += (usize)r;
                    }
                    bool ok = extract_pe_rt_version(buf, got, false, out, out_cap, out_size);
                    free(buf);
                    if (ok) {
                        close(fd);
                        return true;
                    }
                }
            }
            close(fd);
        }
    }
    if (!exists_on_disk)
        return false;
    u8 tmp[4096];
    u32 sz = build_version_block(tmp, sizeof(tmp), base);
    *out_size = sz;
    if (out && out_cap >= sz)
        memcpy(out, tmp, sz);
    return true;
}

// --- VS_VERSIONINFO parsing ------------------------------------------------

struct Node {
    const u8* base;
    const u8* value;
    const u8* end;
    u16 value_len;
    u16 type;
    u32 key_chars;
};

static i32 node_key_cmp(const Node* n, const char* key) {
    u16 wide[256];
    i32 len = utf8_to_utf16(key, -1, wide, (i32)ARRAY_SIZE(wide));
    if (len < 0)
        return 1;
    const u16* node_key = (const u16*)(n->base + 6);
    if ((u32)len != n->key_chars)
        return 1;
    for (i32 i = 0; i < len; i++) {
        u16 a = node_key[i], b = wide[i];
        if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
        if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
        if (a != b)
            return a < b ? -1 : 1;
    }
    return 0;
}

static bool read_node(const u8* base, const u8* limit, Node* n) {
    if (base + 6 > limit)
        return false;
    u16 len = 0, value_len = 0, type = 0;
    memcpy(&len, base, 2);
    memcpy(&value_len, base + 2, 2);
    memcpy(&type, base + 4, 2);
    if (len < 6 || base + len > limit)
        return false;
    n->base = base;
    n->value_len = value_len;
    n->type = type;
    n->end = base + len;
    const u16* key = (const u16*)(base + 6);
    usize max_chars = (usize)((n->end - (const u8*)key) / sizeof(u16));
    u32 chars = 0;
    while (chars < max_chars && key[chars])
        chars++;
    if (chars == max_chars)
        return false;
    n->key_chars = chars;
    usize value_off = (6 + (usize)(chars + 1) * sizeof(u16) + 3) & ~(usize)3;
    if (value_off > len)
        return false;
    n->value = base + value_off;
    usize value_bytes = type ? (usize)value_len * sizeof(u16) : value_len;
    return value_bytes <= (usize)(n->end - n->value);
}

static bool find_child(const Node* parent, const char* key, Node* out) {
    const u8* p = parent->value;
    // For the root node the value is the fixed info; children follow it.
    if (parent->type == 0 && parent->value_len)
        p = parent->value + ((parent->value_len + 3) & ~3u);
    else if (parent->type == 0)
        p = parent->value;
    else
        p = parent->value + (((u32)parent->value_len * 2 + 3) & ~3u);
    while (p + 6 <= parent->end) {
        Node child;
        if (!read_node(p, parent->end, &child))
            break;
        if (node_key_cmp(&child, key) == 0) {
            *out = child;
            return true;
        }
        p = (const u8*)(((uptr)child.end + 3) & ~(uptr)3);
    }
    return false;
}

static bool split_next(const char*& path, char* out, usize cap) {
    while (*path == '\\')
        path++;
    if (!*path)
        return false;
    usize n = 0;
    while (path[n] && path[n] != '\\' && n + 1 < cap) {
        out[n] = path[n];
        n++;
    }
    out[n] = 0;
    path += n;
    return n != 0;
}

} // namespace

extern "C" {

u32 MEW4GAPI GetFileVersionInfoSizeA(const char* file, u32* handle) {
    if (handle)
        *handle = 0;
    if (!file || !file[0]) {
        teb_set_last_error(ERROR_FILE_NOT_FOUND);
        return 0;
    }
    u32 size = 0;
    if (!load_version_block(file, nullptr, 0, &size)) {
        teb_set_last_error(ERROR_FILE_NOT_FOUND);
        return 0;
    }
    return size;
}

u32 MEW4GAPI GetFileVersionInfoSizeW(const u16* file, u32* handle) {
    if (handle)
        *handle = 0;
    if (!file || !file[0]) {
        teb_set_last_error(ERROR_FILE_NOT_FOUND);
        return 0;
    }
    char path[1024];
    utf16_to_utf8(file, -1, path, sizeof(path));
    return GetFileVersionInfoSizeA(path, handle);
}

BOOL MEW4GAPI GetFileVersionInfoA(const char* file, u32 handle, u32 len, void* data) {
    (void)handle;
    if (!file || !file[0]) {
        teb_set_last_error(ERROR_FILE_NOT_FOUND);
        return FALSE_;
    }
    if (!data || len == 0) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE_;
    }
    u32 size = 0;
    // Resource extraction accepts version blocks up to 64 KiB.
    u8* tmp = (u8*)malloc(65536);
    if (!tmp) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE_;
    }
    if (!load_version_block(file, tmp, 65536, &size)) {
        free(tmp);
        teb_set_last_error(ERROR_FILE_NOT_FOUND);
        return FALSE_;
    }
    u32 copy = len < size ? len : size;
    memcpy(data, tmp, copy);
    free(tmp);
    if (copy >= 2) {
        u16 wlen = 0;
        memcpy(&wlen, data, 2);
        if (wlen > copy) {
            u16 clamped = (u16)copy;
            memcpy(data, &clamped, 2);
        }
    }
    return TRUE_;
}

BOOL MEW4GAPI GetFileVersionInfoW(const u16* file, u32 handle, u32 len, void* data) {
    if (!file || !file[0]) {
        teb_set_last_error(ERROR_FILE_NOT_FOUND);
        return FALSE_;
    }
    char path[1024];
    utf16_to_utf8(file, -1, path, sizeof(path));
    return GetFileVersionInfoA(path, handle, len, data);
}

u32 MEW4GAPI GetFileVersionInfoSizeExW(u32 flags, const u16* file, u32* handle) {
    (void)flags;
    return GetFileVersionInfoSizeW(file, handle);
}

u32 MEW4GAPI GetFileVersionInfoSizeExA(u32 flags, const char* file, u32* handle) {
    (void)flags;
    return GetFileVersionInfoSizeA(file, handle);
}

BOOL MEW4GAPI GetFileVersionInfoExW(u32 flags, const u16* file, u32 handle, u32 len,
                                    void* data) {
    (void)flags;
    return GetFileVersionInfoW(file, handle, len, data);
}

BOOL MEW4GAPI GetFileVersionInfoExA(u32 flags, const char* file, u32 handle, u32 len,
                                    void* data) {
    (void)flags;
    return GetFileVersionInfoA(file, handle, len, data);
}

BOOL MEW4GAPI VerQueryValueW(const void* block, const u16* sub_block, void** value,
                            u32* len) {
    if (!block || !sub_block || !value || !len)
        return FALSE_;
    char path[512];
    utf16_to_utf8(sub_block, -1, path, sizeof(path));
    *value = nullptr;
    *len = 0;

    Node root;
    const u8* base = (const u8*)block;
    u16 root_len = 0;
    memcpy(&root_len, base, 2);
    if (root_len < 6)
        return FALSE_;
    if (!read_node(base, base + root_len, &root))
        return FALSE_;

    const char* p = path;
    if (!*p || (*p == '\\' && p[1] == 0)) {
        *value = (void*)root.value;
        *len = root.value_len;
        return TRUE_;
    }

    char part[64];
    if (!split_next(p, part, sizeof(part)))
        return FALSE_;

    if (!strcasecmp(part, "VarFileInfo")) {
        Node vfi;
        if (!find_child(&root, "VarFileInfo", &vfi))
            return FALSE_;
        if (!split_next(p, part, sizeof(part)))
            return FALSE_;
        Node child;
        if (!find_child(&vfi, part, &child))
            return FALSE_;
        *value = (void*)child.value;
        *len = child.value_len;
        return TRUE_;
    }

    if (!strcasecmp(part, "StringFileInfo")) {
        Node sfi;
        if (!find_child(&root, "StringFileInfo", &sfi))
            return FALSE_;
        char table_name[64];
        if (!split_next(p, table_name, sizeof(table_name)))
            return FALSE_;
        Node table;
        if (!find_child(&sfi, table_name, &table))
            return FALSE_;
        if (!split_next(p, part, sizeof(part)))
            return FALSE_;
        Node entry;
        if (!find_child(&table, part, &entry))
            return FALSE_;
        *value = (void*)entry.value;
        *len = entry.value_len;
        if (*len == 0) {
            // Defensive: some blocks leave wValueLength at zero for strings.
            // Only report a terminator that is actually inside the block so
            // callers cannot read past its end.
            const u16* s = (const u16*)entry.value;
            u32 n = 0;
            bool terminated = false;
            while ((const u8*)(s + n) < entry.end) {
                if (!s[n]) {
                    terminated = true;
                    break;
                }
                n++;
            }
            *len = n + (terminated ? 1 : 0);
        }
        return TRUE_;
    }

    return FALSE_;
}

BOOL MEW4GAPI VerQueryValueA(const void* block, const char* sub_block, void** value,
                            u32* len) {
    if (!block || !sub_block || !value || !len)
        return FALSE_;
    u16 sub[512];
    utf8_to_utf16(sub_block, -1, sub, (i32)ARRAY_SIZE(sub));
    void* v = nullptr;
    u32 n = 0;
    if (!VerQueryValueW(block, sub, &v, &n))
        return FALSE_;
    // Root and VarFileInfo values are binary and pass through unchanged.
    const char* s = sub_block;
    while (*s == '\\')
        s++;
    if (strncasecmp(s, "StringFileInfo", 14) != 0 || (s[14] != '\\' && s[14] != 0)) {
        *value = v;
        *len = n;
        return TRUE_;
    }
    static __thread char ansi_ring[8][1024];
    static __thread u32 ansi_idx = 0;
    char* ansi = ansi_ring[ansi_idx++ & 7u];
    // Bound conversion to the string length reported by VerQueryValueW so an
    // unterminated StringFileInfo entry cannot be read past its block end.
    i32 src_units = (i32)n;
    const u16* w = (const u16*)v;
    while (src_units > 0 && w[src_units - 1] == 0)
        src_units--;
    i32 written = utf16_to_utf8(w, src_units, ansi, 1023);
    if (written < 0)
        written = 0;
    if (written > 1023)
        written = 1023;
    ansi[written] = 0;
    *value = ansi;
    *len = (u32)written + 1;
    return TRUE_;
}

u32 MEW4GAPI VerLanguageNameW(u32 lang, u16* buf, u32 size) {
    (void)lang;
    if (!buf || size == 0)
        return 0;
    const char* name = "English";
    u32 len = 7;
    utf8_to_utf16(name, -1, buf, (i32)size);
    return (size - 1 < len) ? (size - 1) : len;
}

u32 MEW4GAPI VerLanguageNameA(u32 lang, char* buf, u32 size) {
    (void)lang;
    if (!buf || size == 0)
        return 0;
    const char* name = "English";
    u32 len = 7;
    u32 copy = (size - 1 < len) ? (size - 1) : len;
    memcpy(buf, name, copy);
    buf[copy] = 0;
    return copy;
}

} // extern "C"

static const ModuleExport g_version_exports[] = {
    {"GetFileVersionInfoSizeW", 0, (void*)(uptr)&GetFileVersionInfoSizeW, nullptr},
    {"GetFileVersionInfoSizeA", 0, (void*)(uptr)&GetFileVersionInfoSizeA, nullptr},
    {"GetFileVersionInfoW", 0, (void*)(uptr)&GetFileVersionInfoW, nullptr},
    {"GetFileVersionInfoA", 0, (void*)(uptr)&GetFileVersionInfoA, nullptr},
    {"GetFileVersionInfoSizeExW", 0, (void*)(uptr)&GetFileVersionInfoSizeExW, nullptr},
    {"GetFileVersionInfoSizeExA", 0, (void*)(uptr)&GetFileVersionInfoSizeExA, nullptr},
    {"GetFileVersionInfoExW", 0, (void*)(uptr)&GetFileVersionInfoExW, nullptr},
    {"GetFileVersionInfoExA", 0, (void*)(uptr)&GetFileVersionInfoExA, nullptr},
    {"VerQueryValueW", 0, (void*)(uptr)&VerQueryValueW, nullptr},
    {"VerQueryValueA", 0, (void*)(uptr)&VerQueryValueA, nullptr},
    {"VerLanguageNameW", 0, (void*)(uptr)&VerLanguageNameW, nullptr},
    {"VerLanguageNameA", 0, (void*)(uptr)&VerLanguageNameA, nullptr},
};

void version_init(void) {
    module_register_builtin("version.dll", g_version_exports,
                            (u32)ARRAY_SIZE(g_version_exports), 0, nullptr);
}
