// Crypt32 helpers used by GOG Galaxy at load time. Galaxy decodes its embedded
// certificate material with CryptStringToBinaryA and creates certificate chain
// engine/store objects before deciding whether the Galaxy client is available.
// Certificate parsing itself is out of scope: the chain lookups report "no
// certificate", which is a normal offline state.

#include "win32/crypt32_extras.h"

#include "core/common.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/teb.h"
#include "win32/win32.h"
#include "module/module.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

extern "C" BOOL MEW4GAPI CryptBinaryToStringA(const u8* data, u32 data_len, u32 flags,
                                              char* out, u32* out_len);
extern "C" BOOL MEW4GAPI CryptBinaryToStringW(const u8* data, u32 data_len, u32 flags,
                                              u16* out, u32* out_len);

namespace {

constexpr u32 kCryptStringBase64 = 0x00000001;
constexpr u32 kCryptStringBinary = 0x00000002;
constexpr u32 kCryptStringHex = 0x00000004;
constexpr u32 kCryptStringHexAscii = 0x00000005;
constexpr u32 kCryptStringHexAny = 0x00000008;
constexpr u32 kCryptStringHexRaw = 0x0000000c;
constexpr u32 kErrorMoreData = 234;

int b64_value(char c) {
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '+')
        return 62;
    if (c == '/')
        return 63;
    return -1;
}

i32 hex_value(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

// Decodes into out (when non-null) and returns the byte count or -1.
i32 decode_string(const char* in, u32 len, u32 flags, u8* out) {
    if (flags == kCryptStringBinary) {
        if (out)
            memcpy(out, in, len);
        return (i32)len;
    }
    if ((flags & 0xffff) == kCryptStringHex ||
        (flags & 0xffff) == kCryptStringHexRaw ||
        (flags & 0xffff) == kCryptStringHexAscii ||
        (flags & 0xffff) == kCryptStringHexAny) {
        u32 pos = 0;
        i32 hi = -1;
        for (u32 i = 0; i < len; i++) {
            i32 v = hex_value(in[i]);
            if (v < 0) {
                if (isspace((unsigned char)in[i]))
                    continue;
                return -1;
            }
            if (hi < 0) {
                hi = v;
            } else {
                if (out)
                    out[pos] = (u8)((hi << 4) | v);
                pos++;
                hi = -1;
            }
        }
        if (hi >= 0)
            return -1; // odd number of hex digits
        return (i32)pos;
    }

    // Base64 (header, request and plain variants all share the alphabet).
    // Strip PEM -----BEGIN ...----- / -----END ...----- framing if present.
    const char* start = in;
    const char* end = in + len;
    const char* begin_hdr = nullptr;
    for (const char* p = start; p + 11 <= end; p++) {
        if (memcmp(p, "-----BEGIN ", 11) == 0) {
            begin_hdr = p;
            break;
        }
    }
    if (begin_hdr) {
        const char* p = begin_hdr + 11;
        while (p + 5 <= end && memcmp(p, "-----", 5) != 0)
            p++;
        if (p + 5 <= end)
            start = p + 5;
        for (const char* q = start; q + 9 <= end; q++) {
            if (memcmp(q, "-----END ", 9) == 0) {
                end = q;
                break;
            }
        }
    }
    u32 acc = 0;
    int bits = 0;
    u32 pos = 0;
    for (const char* p = start; p < end; p++) {
        char c = *p;
        if (c == '=')
            break;
        int v = b64_value(c);
        if (v < 0) {
            if (isspace((unsigned char)c))
                continue;
            return -1;
        }
        acc = (acc << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (out)
                out[pos] = (u8)((acc >> bits) & 0xff);
            pos++;
        }
    }
    return (i32)pos;
}

BOOL MEW4GAPI CryptStringToBinaryA(const char* str, u32 str_len, u32 flags,
                                   u8* out, u32* out_len, u32* skip, u32* used_flags) {
    if (!str || !out_len)
        return FALSE_;
    if (str_len == 0 || str_len == 0xffffffffu)
        str_len = (u32)strlen(str);
    i32 need = decode_string(str, str_len, flags, nullptr);
    if (need < 0) {
        teb_set_last_error(13); // ERROR_INVALID_DATA
        return FALSE_;
    }
    if (!out) {
        *out_len = (u32)need;
        if (skip)
            *skip = 0;
        if (used_flags)
            *used_flags = flags;
        return TRUE_;
    }
    if (*out_len < (u32)need) {
        *out_len = (u32)need;
        teb_set_last_error(kErrorMoreData);
        return FALSE_;
    }
    decode_string(str, str_len, flags, out);
    *out_len = (u32)need;
    if (skip)
        *skip = 0;
    if (used_flags)
        *used_flags = flags;
    return TRUE_;
}

BOOL MEW4GAPI CryptStringToBinaryW(const u16* str, u32 str_len, u32 flags,
                                   u8* out, u32* out_len, u32* skip, u32* used_flags) {
    if (!str)
        return FALSE_;
    // Decode the whole string: a fixed 8192-character staging buffer made
    // longer PEM chains fail with ERROR_MORE_DATA on Windows.
    u32 count = 0;
    if (str_len == 0 || str_len == 0xffffffffu) {
        while (str[count])
            count++;
    } else {
        count = str_len;
    }
    char* tmp = (char*)malloc((usize)count + 1);
    if (!tmp) {
        teb_set_last_error(8); // ERROR_NOT_ENOUGH_MEMORY
        return FALSE_;
    }
    for (u32 i = 0; i < count; i++)
        tmp[i] = str[i] < 0x80 ? (char)str[i] : '?';
    tmp[count] = 0;
    BOOL ok = CryptStringToBinaryA(tmp, count, flags, out, out_len, skip, used_flags);
    free(tmp);
    return ok;
}

BOOL MEW4GAPI CertCreateCertificateChainEngine(void* config, void** engine) {
    (void)config;
    if (!engine)
        return FALSE_;
    *engine = calloc(1, 16);
    return *engine ? TRUE_ : FALSE_;
}

void MEW4GAPI CertFreeCertificateChainEngine(void* engine) {
    // HCCE_CURRENT_USER (0x0) and HCCE_LOCAL_MACHINE (0x1) are predefined
    // pseudo-handles that must not be freed.
    if (!engine || (uptr)engine == 1u)
        return;
    free(engine);
}

void* MEW4GAPI CertOpenStore(const char* provider, u32 encoding, u32 prov,
                             u32 flags, const void* para) {
    (void)provider;
    (void)encoding;
    (void)prov;
    (void)flags;
    (void)para;
    return calloc(1, 16);
}

BOOL MEW4GAPI CertCloseStore(void* store, u32 flags) {
    (void)flags;
    free(store);
    return TRUE_;
}

BOOL MEW4GAPI CertFreeCertificateContext(void* ctx) {
    free(ctx);
    return TRUE_;
}

BOOL MEW4GAPI CertFreeCertificateChain(void* chain) {
    free(chain);
    return TRUE_;
}

void* MEW4GAPI CertFindCertificateInStore(void* store, u32 encoding, u32 flags,
                                          u32 find_type, const void* find_para,
                                          void* prev) {
    (void)store;
    (void)encoding;
    (void)flags;
    (void)find_type;
    (void)find_para;
    (void)prev;
    return nullptr;
}

BOOL MEW4GAPI CertAddCertificateContextToStore(void* store, void* ctx,
                                               u32 add_type, void** out) {
    (void)store;
    (void)ctx;
    (void)add_type;
    (void)out;
    return FALSE_;
}

BOOL MEW4GAPI CertGetCertificateChain(void* engine, void* ctx, void* time,
                                      void* additional, void* para, u32 flags,
                                      void* reserved, void** chain) {
    (void)engine;
    (void)ctx;
    (void)time;
    (void)additional;
    (void)para;
    (void)flags;
    (void)reserved;
    if (chain)
        *chain = nullptr;
    return FALSE_;
}

u32 MEW4GAPI CertGetNameStringA(void* ctx, u32 type, u32 flags, void* para,
                                char* out, u32 out_len) {
    (void)ctx;
    (void)type;
    (void)flags;
    (void)para;
    if (out && out_len)
        out[0] = 0;
    return 1;
}

u32 MEW4GAPI CertGetNameStringW(void* ctx, u32 type, u32 flags, void* para,
                                u16* out, u32 out_len) {
    (void)ctx;
    (void)type;
    (void)flags;
    (void)para;
    if (out && out_len)
        out[0] = 0;
    return 1;
}

void* MEW4GAPI CertFindExtension(const char* oid, u32 ext_count, const void* exts) {
    (void)oid;
    (void)ext_count;
    (void)exts;
    return nullptr;
}

void* MEW4GAPI CertEnumCertificatesInStore(void* store, const void* prev_ctx) {
    (void)store;
    (void)prev_ctx;
    teb_set_last_error(0x80092004u); // CRYPT_E_NOT_FOUND
    return nullptr;
}

BOOL MEW4GAPI CryptQueryObject(u32 object_type, const void* object,
                               u32 expected, u32 flags, u32* encoding,
                               u32* content_type, u32* format,
                               void** store, void** msg, void** ctx) {
    (void)object_type;
    (void)object;
    (void)expected;
    (void)flags;
    if (encoding)
        *encoding = 0;
    if (content_type)
        *content_type = 0;
    if (format)
        *format = 0;
    if (store)
        *store = nullptr;
    if (msg)
        *msg = nullptr;
    if (ctx)
        *ctx = nullptr;
    return FALSE_;
}

struct DataBlob_ {
    u32 cbData;
    u8* pbData;
};

// There is no DPAPI backend or user-scoped key store. Never report success
// while returning plaintext: callers depend on these APIs for confidentiality.
BOOL MEW4GAPI CryptProtectData(const DataBlob_* data_in, const u16* description,
                               const DataBlob_* entropy, void* reserved, void* prompt,
                               u32 flags, DataBlob_* data_out) {
    (void)data_in; (void)description; (void)entropy; (void)reserved; (void)prompt; (void)flags;
    if (data_out) { data_out->cbData = 0; data_out->pbData = nullptr; }
    teb_set_last_error(50); // ERROR_NOT_SUPPORTED
    return FALSE_;
}

// ── Certificate/message helpers ─────────────────────────────────────────
// There is no certificate store or message decoder behind crypt32. These
// entry points still validate and fill their output parameters so callers see
// the usual "no certificate" result instead of uninitialised memory.

constexpr u32 kCryptEUntrustedRoot = 0x800b0109u;

BOOL MEW4GAPI CertVerifyCertificateChainPolicy(const char* policy_oid, void* chain,
                                               void* para, void* status) {
    (void)policy_oid;
    (void)chain;
    (void)para;
    if (!status || *(u32*)status < 20) {
        teb_set_last_error(87); // ERROR_INVALID_PARAMETER
        return FALSE_;
    }
    u32* fields = (u32*)status;
    fields[1] = kCryptEUntrustedRoot;
    fields[2] = (u32)-1;
    fields[3] = (u32)-1;
    return TRUE_;
}

static u32 format_cert_name(const void* blob, char* tmp, u32 cap) {
    // CERT_NAME_BLOB starts with cbData (4) and pbData (4). Render the raw
    // encoded name as hex, which keeps the output stable and NUL-terminated.
    if (!blob) {
        tmp[0] = 0;
        return 0;
    }
    u32 cb = *(const u32*)blob;
    const u8* p = *(const u8* const*)((const u8*)blob + 4);
    u32 w = 0;
    if (w + 1 < cap)
        tmp[w++] = '[';
    for (u32 i = 0; p && i < cb && w + 4 < cap; i++) {
        w += (u32)snprintf(tmp + w, cap - w, "%02X", p[i]);
        if (i + 1 < cb && w + 2 < cap)
            tmp[w++] = ' ';
    }
    if (w + 1 < cap)
        tmp[w++] = ']';
    tmp[w] = 0;
    return w;
}

static u32 cert_name_to_str_a(const void* blob, char* out, u32 out_len) {
    char tmp[4096];
    u32 full_chars = format_cert_name(blob, tmp, sizeof(tmp));
    if (!out || out_len == 0)
        return full_chars + 1;
    u32 copy = full_chars < out_len - 1 ? full_chars : out_len - 1;
    if (copy)
        memcpy(out, tmp, copy);
    out[copy] = 0;
    return copy + 1;
}

u32 MEW4GAPI CertNameToStrA(u32 encoding, const void* blob, u32 str_type, char* out,
                            u32 out_len) {
    (void)encoding;
    (void)str_type;
    return cert_name_to_str_a(blob, out, out_len);
}

u32 MEW4GAPI CertNameToStrW(u32 encoding, const void* blob, u32 str_type, u16* out,
                            u32 out_len) {
    (void)encoding;
    (void)str_type;
    char tmp[4096];
    u32 full_chars = format_cert_name(blob, tmp, sizeof(tmp));
    if (!out || out_len == 0)
        return full_chars + 1;
    u32 copy = full_chars < out_len - 1 ? full_chars : out_len - 1;
    for (u32 i = 0; i < copy; i++)
        out[i] = (u16)(u8)tmp[i];
    out[copy] = 0;
    return copy + 1;
}

void* MEW4GAPI CryptMemAlloc(u32 size) {
    return calloc(1, size ? size : 1);
}

void* MEW4GAPI CryptMemRealloc(void* ptr, u32 size) {
    return realloc(ptr, size ? size : 1);
}

void MEW4GAPI CryptMemFree(void* ptr) {
    free(ptr);
}

void* MEW4GAPI PFXImportCertStore(const void* blob, const u16* password, u32 flags) {
    (void)blob;
    (void)password;
    (void)flags;
    teb_set_last_error(50); // ERROR_NOT_SUPPORTED
    return nullptr;
}

BOOL MEW4GAPI CertAddEncodedCertificateToStore(void* store, u32 encoding,
                                              const u8* encoded, u32 length,
                                              u32 add_type, void** out) {
    (void)store;
    (void)encoding;
    (void)encoded;
    (void)length;
    (void)add_type;
    if (out)
        *out = nullptr;
    teb_set_last_error(50);
    return FALSE_;
}

BOOL MEW4GAPI CryptVerifyMessageSignature(const void* para, u32 signer_index,
                                          const u8* signed_data, u32 signed_data_len,
                                          u8* message, u32* message_len, void** signer) {
    if (signer)
        *signer = nullptr;
    (void)para;
    (void)signer_index;
    (void)signed_data;
    (void)signed_data_len;
    if (message_len)
        *message_len = 0;
    (void)message;
    teb_set_last_error(50);
    return FALSE_;
}

void* MEW4GAPI CertGetIssuerCertificateFromStore(void* store, void* subject,
                                                 void* prev, u32* flags) {
    (void)store;
    (void)subject;
    (void)prev;
    if (flags)
        *flags = 0;
    return nullptr;
}

BOOL MEW4GAPI CryptMsgClose(void* msg) {
    free(msg);
    return TRUE_;
}

BOOL MEW4GAPI CryptMsgGetParam(void* msg, u32 param_type, u32 index, void* data,
                               u32* data_len) {
    (void)msg;
    (void)param_type;
    (void)index;
    (void)data;
    if (data_len)
        *data_len = 0;
    teb_set_last_error(50);
    return FALSE_;
}

BOOL MEW4GAPI CryptDecodeObject(u32 encoding, const char* struct_type, const u8* encoded,
                                u32 encoded_len, u32 flags, void* out, u32* out_len) {
    (void)encoding;
    (void)struct_type;
    (void)encoded;
    (void)encoded_len;
    (void)flags;
    (void)out;
    if (out_len)
        *out_len = 0;
    teb_set_last_error(50);
    return FALSE_;
}

BOOL MEW4GAPI CryptDecodeObjectEx(u32 encoding, const char* struct_type, const u8* encoded,
                                  u32 encoded_len, u32 flags, void* decode_para,
                                  void* out, u32* out_len) {
    (void)encoding;
    (void)struct_type;
    (void)encoded;
    (void)encoded_len;
    (void)flags;
    (void)decode_para;
    (void)out;
    if (out_len)
        *out_len = 0;
    teb_set_last_error(50);
    return FALSE_;
}

BOOL MEW4GAPI CryptUnprotectData(const DataBlob_* data_in, u16** description,
                                 const DataBlob_* entropy, void* reserved, void* prompt,
                                 u32 flags, DataBlob_* data_out) {
    (void)data_in; (void)entropy; (void)reserved; (void)prompt; (void)flags;
    if (description) *description = nullptr;
    if (data_out) { data_out->cbData = 0; data_out->pbData = nullptr; }
    teb_set_last_error(50); // ERROR_NOT_SUPPORTED
    return FALSE_;
}

} // namespace

static const ModuleExport g_crypt32_exports[] = {
    {"CryptProtectData", 0, (void*)&CryptProtectData, nullptr},
    {"CryptUnprotectData", 0, (void*)&CryptUnprotectData, nullptr},
    {"CryptStringToBinaryA", 0, (void*)&CryptStringToBinaryA, nullptr},
    {"CryptStringToBinaryW", 0, (void*)&CryptStringToBinaryW, nullptr},
    {"CryptBinaryToStringA", 0, (void*)&CryptBinaryToStringA, nullptr},
    {"CryptBinaryToStringW", 0, (void*)&CryptBinaryToStringW, nullptr},
    {"CertCreateCertificateChainEngine", 0, (void*)&CertCreateCertificateChainEngine, nullptr},
    {"CertFreeCertificateChainEngine", 0, (void*)&CertFreeCertificateChainEngine, nullptr},
    {"CertOpenStore", 0, (void*)&CertOpenStore, nullptr},
    {"CertCloseStore", 0, (void*)&CertCloseStore, nullptr},
    {"CertFreeCertificateContext", 0, (void*)&CertFreeCertificateContext, nullptr},
    {"CertFreeCertificateChain", 0, (void*)&CertFreeCertificateChain, nullptr},
    {"CertFindCertificateInStore", 0, (void*)&CertFindCertificateInStore, nullptr},
    {"CertAddCertificateContextToStore", 0, (void*)&CertAddCertificateContextToStore, nullptr},
    {"CertGetCertificateChain", 0, (void*)&CertGetCertificateChain, nullptr},
    {"CertGetNameStringA", 0, (void*)&CertGetNameStringA, nullptr},
    {"CertGetNameStringW", 0, (void*)&CertGetNameStringW, nullptr},
    {"CertFindExtension", 0, (void*)&CertFindExtension, nullptr},
    {"CertEnumCertificatesInStore", 0, (void*)&CertEnumCertificatesInStore, nullptr},
    {"CryptQueryObject", 0, (void*)&CryptQueryObject, nullptr},
    {"CertVerifyCertificateChainPolicy", 0, (void*)&CertVerifyCertificateChainPolicy, nullptr},
    {"CertNameToStrA", 0, (void*)&CertNameToStrA, nullptr},
    {"CertNameToStrW", 0, (void*)&CertNameToStrW, nullptr},
    {"CryptMemAlloc", 0, (void*)&CryptMemAlloc, nullptr},
    {"CryptMemRealloc", 0, (void*)&CryptMemRealloc, nullptr},
    {"CryptMemFree", 0, (void*)&CryptMemFree, nullptr},
    {"PFXImportCertStore", 0, (void*)&PFXImportCertStore, nullptr},
    {"CertAddEncodedCertificateToStore", 0, (void*)&CertAddEncodedCertificateToStore, nullptr},
    {"CryptVerifyMessageSignature", 0, (void*)&CryptVerifyMessageSignature, nullptr},
    {"CertGetIssuerCertificateFromStore", 0, (void*)&CertGetIssuerCertificateFromStore, nullptr},
    {"CryptMsgClose", 0, (void*)&CryptMsgClose, nullptr},
    {"CryptMsgGetParam", 0, (void*)&CryptMsgGetParam, nullptr},
    {"CryptDecodeObject", 0, (void*)&CryptDecodeObject, nullptr},
    {"CryptDecodeObjectEx", 0, (void*)&CryptDecodeObjectEx, nullptr},
};

void crypt32_extras_init(void) {
    Module* m = module_find("crypt32.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < ARRAY_SIZE(g_crypt32_exports); i++) {
        if (module_set_export_fn(m, g_crypt32_exports[i].name, g_crypt32_exports[i].fn))
            installed++;
        else if (module_add_export(m, g_crypt32_exports[i].name, g_crypt32_exports[i].fn))
            installed++;
    }
    LOG_DEBUG("crypt32: installed %u certificate helpers", installed);
}
