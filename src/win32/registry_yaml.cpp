// YAML persistence for the in-memory registry tree (see win32/registry.h).
//
// This TU is compiled with -fexceptions/-frtti (unlike the rest of the
// runtime) because mini-yaml reports errors by throwing. Nothing throws
// across the boundary: both entry points catch everything and return bool.

#include "win32/registry.h"

#include "core/log.h"
#include "core/strings.h"
#include "yaml/Yaml.hpp"

#include <cstdio>
#include <cstring>
#include <unistd.h>
#include <string>
#include <vector>

namespace {

const char* kHiveNames[5] = {
    "HKEY_CLASSES_ROOT",
    "HKEY_CURRENT_USER",
    "HKEY_LOCAL_MACHINE",
    "HKEY_USERS",
    "HKEY_CURRENT_CONFIG",
};

constexpr u32 REG_NONE_ = 0;
constexpr u32 REG_SZ_ = 1;
constexpr u32 REG_EXPAND_SZ_ = 2;
constexpr u32 REG_BINARY_ = 3;
constexpr u32 REG_DWORD_ = 4;
constexpr u32 REG_DWORD_BE_ = 5;
constexpr u32 REG_LINK_ = 6;
constexpr u32 REG_MULTI_SZ_ = 7;
constexpr u32 REG_QWORD_ = 11;

const char* type_name(u32 type) {
    switch (type) {
    case REG_SZ_: return "REG_SZ";
    case REG_EXPAND_SZ_: return "REG_EXPAND_SZ";
    case REG_BINARY_: return "REG_BINARY";
    case REG_DWORD_: return "REG_DWORD";
    case REG_DWORD_BE_: return "REG_DWORD_BIG_ENDIAN";
    case REG_LINK_: return "REG_LINK";
    case REG_MULTI_SZ_: return "REG_MULTI_SZ";
    case REG_QWORD_: return "REG_QWORD";
    case REG_NONE_: return "REG_NONE";
    default: return nullptr;
    }
}

bool type_parse(const std::string& s, u32* out) {
    if (s == "REG_SZ") { *out = REG_SZ_; return true; }
    if (s == "REG_EXPAND_SZ") { *out = REG_EXPAND_SZ_; return true; }
    if (s == "REG_BINARY") { *out = REG_BINARY_; return true; }
    if (s == "REG_DWORD") { *out = REG_DWORD_; return true; }
    if (s == "REG_DWORD_BIG_ENDIAN") { *out = REG_DWORD_BE_; return true; }
    if (s == "REG_LINK") { *out = REG_LINK_; return true; }
    if (s == "REG_MULTI_SZ") { *out = REG_MULTI_SZ_; return true; }
    if (s == "REG_QWORD") { *out = REG_QWORD_; return true; }
    if (s == "REG_NONE") { *out = REG_NONE_; return true; }
    unsigned n = 0;
    if (sscanf(s.c_str(), "UNKNOWN_%u", &n) == 1) { *out = n; return true; }
    return false;
}

void hex_encode(const u8* data, u32 size, std::string& out) {
    static const char kDigits[] = "0123456789ABCDEF";
    out.clear();
    out.reserve((size_t)size * 2);
    for (u32 i = 0; i < size; i++) {
        out.push_back(kDigits[data[i] >> 4]);
        out.push_back(kDigits[data[i] & 15]);
    }
}

bool hex_decode(const std::string& s, std::vector<u8>& out) {
    out.clear();
    if (s.size() % 2 != 0)
        return false;
    out.reserve(s.size() / 2);
    auto digit = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < s.size(); i += 2) {
        int hi = digit(s[i]);
        int lo = digit(s[i + 1]);
        if (hi < 0 || lo < 0)
            return false;
        out.push_back((u8)((hi << 4) | lo));
    }
    return true;
}

// Scalars mini-yaml round-trips exactly: printable ASCII excluding quotes and
// `~` (32..125 without `'`/`"`), no leading/trailing whitespace, no trailing
// backslash (would escape the closing quote and fail validation).
bool yaml_scalar_safe(const std::string& s) {
    if (s.empty())
        return true;
    char f = s.front(), b = s.back();
    if (f == ' ' || f == '\t' || b == '\\' || b == ' ' || b == '\t')
        return false;
    for (char c : s) {
        unsigned char uc = (unsigned char)c;
        if (uc < 32 || uc >= 126 || c == '"' || c == '\'')
            return false;
    }
    return true;
}

std::string wide_to_utf8(const u16* w, i32 wn) {
    std::string s;
    if (wn <= 0)
        return s;
    i32 need = utf16_to_utf8(w, wn, nullptr, 0);
    if (need <= 0)
        return s;
    s.resize((size_t)need + 1);
    utf16_to_utf8(w, wn, &s[0], need + 1);
    s.resize((size_t)need);
    return s;
}

// Wide length in units, dropping one trailing NUL like the Win32 readers do.
i32 wide_len(const RegValue* v) {
    i32 n = (i32)(v->size / 2);
    if (n > 0 && ((const u16*)v->data)[n - 1] == 0)
        n--;
    return n;
}

void wide_from_utf8(const std::string& s, std::vector<u8>& out) {
    i32 n = utf8_to_utf16(s.c_str(), (i32)s.size(), nullptr, 0);
    out.resize(((size_t)n + 1) * 2);
    utf8_to_utf16(s.c_str(), (i32)s.size(), (u16*)out.data(), n + 1);
}

void full_key_path(const RegKey* k, std::string& out) {
    const char* parts[128];
    u32 n = 0;
    for (const RegKey* p = k; p && p->parent && n < 128; p = p->parent)
        parts[n++] = p->name;
    out.clear();
    for (u32 i = n; i > 0; i--) {
        if (!out.empty())
            out.push_back('\\');
        out += parts[i - 1] ? parts[i - 1] : "";
    }
    if (out.empty())
        out = ".";
}

// mini-yaml writes scalar values verbatim (no escaping) and only strips the
// outer quotes on read, so `"` and a trailing `\` inside a value would fail
// the whole parse. Anything that cannot round-trip as a plain scalar is
// hex-encoded (UTF-8 bytes) behind an `@hex:` marker instead. Names that
// literally start with `@hex:` are encoded too, so decoding is unambiguous.
std::string encode_plain(const std::string& s) {
    bool need_hex = !yaml_scalar_safe(s) || s.compare(0, 5, "@hex:") == 0;
    if (!need_hex)
        return s;
    std::string hex;
    hex_encode((const u8*)s.data(), (u32)s.size(), hex);
    return "@hex:" + hex;
}

std::string decode_plain(const std::string& s) {
    if (s.compare(0, 5, "@hex:") == 0) {
        std::vector<u8> bytes;
        if (hex_decode(s.substr(5), bytes) && !bytes.empty())
            return std::string((const char*)bytes.data(), bytes.size());
    }
    return s;
}

// A value with an empty (default) name uses `(Default)` (regedit's display
// name, unquoted so the parser never treats it as a quoted key). A real
// value literally named `(Default)` is hex-encoded instead.
std::string encode_value_name(const char* name) {
    std::string s = name ? name : "";
    if (s.empty())
        return "(Default)";
    if (s == "(Default)" || s.compare(0, 5, "@hex:") == 0 || !yaml_scalar_safe(s)) {
        std::string hex;
        hex_encode((const u8*)s.data(), (u32)s.size(), hex);
        return "@hex:" + hex;
    }
    return s;
}

std::string decode_value_name(const std::string& s) {
    if (s == "(Default)")
        return std::string();
    return decode_plain(s);
}

void emit_value(Yaml::Node& dst, const char* name, const RegValue* v) {
    Yaml::Node& vn = dst[encode_value_name(name)];
    const char* tn = type_name(v->type);
    if (tn) {
        vn["type"] = tn;
    } else {
        char buf[32];
        snprintf(buf, sizeof(buf), "UNKNOWN_%u", v->type);
        vn["type"] = buf;
    }
    switch (v->type) {
    case REG_SZ_:
    case REG_EXPAND_SZ_:
    case REG_LINK_: {
        // Text encoding adds a terminator on load; retain malformed, empty,
        // unterminated, or embedded-NUL buffers byte-for-byte instead.
        const u16* w = (const u16*)v->data;
        u32 units = v->size / 2;
        bool text = v->size >= 2 && !(v->size & 1) && w[units - 1] == 0;
        for (u32 i = 0; text && i + 1 < units; i++)
            if (!w[i]) text = false;
        if (!text) {
            if (v->size) {
                std::string hex;
                hex_encode(v->data, v->size, hex);
                vn["data_hex"] = hex;
            } else {
                vn["empty_raw"] = "1";
            }
            break;
        }
        std::string s = wide_to_utf8(w, wide_len(v));
        // No `data` node for empty strings: mini-yaml cannot parse an empty
        // plain scalar (`data: ` + newline) in nested maps, so absence means
        // empty. The loader treats a missing node as "".
        if (s.empty())
            break;
        if (yaml_scalar_safe(s)) {
            vn["data"] = s;
        } else {
            std::string hex;
            hex_encode(v->data, v->size, hex);
            vn["data_hex"] = hex;
        }
        break;
    }
    case REG_MULTI_SZ_: {
        // Split the double-NUL-terminated wide buffer into strings.
        std::vector<std::string> items;
        const u16* w = (const u16*)v->data;
        i32 total = (i32)(v->size / 2);
        i32 i = 0;
        bool ok = true;
        while (i < total) {
            i32 start = i;
            while (i < total && w[i])
                i++;
            if (i >= total)
                break; // unterminated tail: stop, covered by data_hex
            if (i == start && i + 1 == total)
                break; // terminating second NUL of well-formed REG_MULTI_SZ
            std::string s = wide_to_utf8(w + start, i - start);
            // Empty items would be dropped by the parser (`- ` + newline
            // reads back as nothing), so they force the hex encoding too.
            if (s.empty() || !yaml_scalar_safe(s))
                ok = false;
            items.push_back(s);
            i++;
        }
        if (v->size == 0) {
            vn["empty_raw"] = "1";
            break;
        }
        // A well-formed MULTI_SZ ends in a double NUL; anything else is kept
        // verbatim as hex so the exact bytes round-trip.
        if ((v->size & 1) || total < 2 || w[total - 1] != 0 || w[total - 2] != 0)
            ok = false;
        if (ok && !items.empty()) {
            Yaml::Node& seq = vn["data"];
            for (const std::string& s : items)
                seq.PushBack() = s;
        } else if (ok && items.empty()) {
            vn["data_hex"] = "00000000";
        } else {
            std::string hex;
            hex_encode(v->data, v->size, hex);
            vn["data_hex"] = hex;
        }
        break;
    }
    case REG_DWORD_: {
        if (v->size != 4) {
            if (v->size) {
                std::string hex;
                hex_encode(v->data, v->size, hex);
                vn["data_hex"] = hex;
            } else {
                vn["empty_raw"] = "1";
            }
            break;
        }
        u32 n = 0;
        memcpy(&n, v->data, 4);
        char buf[32];
        snprintf(buf, sizeof(buf), "%u", n);
        vn["data"] = buf;
        break;
    }
    case REG_QWORD_: {
        if (v->size != 8) {
            if (v->size) {
                std::string hex;
                hex_encode(v->data, v->size, hex);
                vn["data_hex"] = hex;
            } else {
                vn["empty_raw"] = "1";
            }
            break;
        }
        u64 n = 0;
        memcpy(&n, v->data, 8);
        char buf[32];
        snprintf(buf, sizeof(buf), "%llu", (unsigned long long)n);
        vn["data"] = buf;
        break;
    }
    default: {
        if (v->size) {
            std::string hex;
            hex_encode(v->data, v->size, hex);
            vn["data_hex"] = hex;
        }
        break;
    }
    }
}

void emit_key(Yaml::Node& entries, const RegKey* k) {
    if (k->values || !k->first_child) {
        Yaml::Node& e = entries.PushBack();
        std::string path;
        full_key_path(k, path);
        e["key"] = path == "." ? "@hex:2E" : encode_plain(path);
        if (k->values) {
            Yaml::Node& values = e["values"];
            for (const RegValue* v = k->values; v; v = v->next)
                emit_value(values, v->name, v);
        }
    }
    for (const RegKey* c = k->first_child; c; c = c->next_sibling)
        emit_key(entries, c);
}

bool apply_value(RegKey* root, const std::string& name, Yaml::Node& vn) {
    Yaml::Node type_node = vn["type"];
    if (type_node.IsNone())
        return false;
    u32 type = 0;
    if (!type_parse(type_node.As<std::string>(), &type))
        return false;
    Yaml::Node hex_node = vn["data_hex"];
    std::vector<u8> bytes;
    if (!vn["empty_raw"].IsNone())
        return reg_set_value(root, name.c_str(), type, nullptr, 0) != nullptr;
    if (!hex_node.IsNone()) {
        if (!hex_decode(hex_node.As<std::string>(), bytes))
            return false;
        return reg_set_value(root, name.c_str(), type, bytes.empty() ? nullptr : bytes.data(),
                             (u32)bytes.size()) != nullptr;
    }
    switch (type) {
    case REG_SZ_:
    case REG_EXPAND_SZ_:
    case REG_LINK_: {
        Yaml::Node d = vn["data"];
        std::string s = d.IsNone() ? std::string() : d.As<std::string>();
        wide_from_utf8(s, bytes);
        return reg_set_value(root, name.c_str(), type, bytes.data(), (u32)bytes.size()) != nullptr;
    }
    case REG_MULTI_SZ_: {
        Yaml::Node d = vn["data"];
        if (!d.IsSequence()) {
            // No list means an empty value (the saver omits `data` then).
            return reg_set_value(root, name.c_str(), type, nullptr, 0) != nullptr;
        }
        bytes.clear();
        for (auto it = d.Begin(); it != d.End(); it++) {
            std::string s = (*it).second.As<std::string>();
            std::vector<u8> w;
            wide_from_utf8(s, w);
            // wide_from_utf8 includes the NUL; drop it, then add separator.
            if (w.size() >= 2)
                w.resize(w.size() - 2);
            bytes.insert(bytes.end(), w.begin(), w.end());
            bytes.push_back(0);
            bytes.push_back(0);
        }
        bytes.push_back(0);
        bytes.push_back(0);
        return reg_set_value(root, name.c_str(), type, bytes.empty() ? nullptr : bytes.data(),
                             (u32)bytes.size()) != nullptr;
    }
    case REG_DWORD_: {
        Yaml::Node d = vn["data"];
        u32 n = d.IsNone() ? 0 : (u32)strtoul(d.As<std::string>().c_str(), nullptr, 0);
        return reg_set_value(root, name.c_str(), type, &n, 4) != nullptr;
    }
    case REG_QWORD_: {
        Yaml::Node d = vn["data"];
        u64 n = d.IsNone() ? 0 : (u64)strtoull(d.As<std::string>().c_str(), nullptr, 0);
        return reg_set_value(root, name.c_str(), type, &n, 8) != nullptr;
    }
    default: {
        return reg_set_value(root, name.c_str(), type, nullptr, 0) != nullptr;
    }
    }
}

bool load_inner(const char* path) {
    Yaml::Node root;
    Yaml::Parse(root, path);
    if (!root.IsMap())
        return false;
    for (u32 h = 0; h < 5; h++) {
        Yaml::Node hive = root[kHiveNames[h]];
        if (!hive.IsSequence())
            continue;
        RegKey* base = g_registry_roots[h];
        if (!base)
            continue;
        for (auto it = hive.Begin(); it != hive.End(); it++) {
            Yaml::Node& entry = (*it).second;
            if (!entry.IsMap())
                continue;
            Yaml::Node key_node = entry["key"];
            if (key_node.IsNone())
                continue;
            std::string encoded = key_node.As<std::string>();
            std::string sub = encoded == "." ? std::string() : decode_plain(encoded);
            RegKey* k = reg_walk(base, sub.c_str(), true);
            if (!k)
                continue;
            Yaml::Node values = entry["values"];
            if (!values.IsMap())
                continue;
            for (auto vit = values.Begin(); vit != values.End(); vit++) {
                std::string vname = (*vit).first;
                Yaml::Node& vn = (*vit).second;
                if (!vn.IsMap())
                    continue;
                vname = decode_value_name(vname);
                if (!apply_value(k, vname, vn))
                    LOG_WARN("registry: skipping bad value '%s' in '%s'", vname.c_str(),
                             sub.c_str());
            }
        }
    }
    return true;
}

void save_inner(const char* path, Yaml::Node& root) {
    for (u32 h = 0; h < 5; h++) {
        if (!g_registry_roots[h])
            continue;
        bool any = g_registry_roots[h]->first_child || g_registry_roots[h]->values;
        if (!any)
            continue;
        Yaml::Node& entries = root[kHiveNames[h]];
        for (RegKey* c = g_registry_roots[h]->first_child; c; c = c->next_sibling)
            emit_key(entries, c);
        if (g_registry_roots[h]->values) {
            Yaml::Node& e = entries.PushBack();
            e["key"] = ".";
            Yaml::Node& values = e["values"];
            for (RegValue* v = g_registry_roots[h]->values; v; v = v->next)
                emit_value(values, v->name, v);
        }
    }
    Yaml::SerializeConfig cfg;
    cfg.SpaceIndentation = 2;
    cfg.ScalarMaxLength = 0; // keep long strings on one line
    std::string contents;
    Yaml::Serialize(root, contents, cfg);
    FILE* f = fopen(path, "wb");
    if (!f)
        throw Yaml::OperationException("cannot open registry temporary file");
    bool ok = fwrite(contents.data(), 1, contents.size(), f) == contents.size();
    if (fflush(f) != 0)
        ok = false;
    if (ok && fsync(fileno(f)) != 0)
        ok = false;
    if (fclose(f) != 0)
        ok = false;
    if (!ok)
        throw Yaml::OperationException("cannot write registry temporary file");
}

} // namespace

bool registry_yaml_save(const char* path) {
    try {
        // Write to a temp file and rename so a crash mid-write never leaves a
        // truncated registry behind (saves happen on every guest mutation).
        std::string tmp = std::string(path) + ".tmp";
        Yaml::Node root;
        save_inner(tmp.c_str(), root);
        if (rename(tmp.c_str(), path) != 0) {
            remove(tmp.c_str());
            return false;
        }
        return true;
    } catch (const Yaml::Exception& e) {
        std::string tmp = std::string(path) + ".tmp";
        remove(tmp.c_str());
        LOG_WARN("registry: yaml save failed: %s", e.Message());
        return false;
    } catch (...) {
        std::string tmp = std::string(path) + ".tmp";
        remove(tmp.c_str());
        LOG_WARN("registry: yaml save failed (unknown error)");
        return false;
    }
}

bool registry_yaml_load(const char* path) {
    try {
        return load_inner(path);
    } catch (const Yaml::Exception& e) {
        LOG_WARN("registry: yaml load failed: %s", e.Message());
        return false;
    } catch (...) {
        LOG_WARN("registry: yaml load failed (unknown error)");
        return false;
    }
}
