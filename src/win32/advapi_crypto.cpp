#include "win32/advapi_crypto.h"
#include "win32/win32.h"
#include "core/handles.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/teb.h"
#include "module/module.h"

#include <tomcrypt.h>
#include <cstdio>

constexpr u32 PROV_RSA_FULL = 1;
constexpr u32 PROV_RSA_SIG = 2;
constexpr u32 PROV_DSS = 3;
constexpr u32 PROV_FORTEZZA = 4;
constexpr u32 PROV_MS_EXCHANGE = 5;
constexpr u32 PROV_SSL = 6;
constexpr u32 PROV_RSA_SCHANNEL = 12;
constexpr u32 PROV_DSS_DH = 13;
constexpr u32 PROV_EC_ECDSA_SIG = 14;

constexpr u32 CRYPT_VERIFYCONTEXT = 0xF0000000;
constexpr u32 CRYPT_NEWKEYSET = 0x00000008;
constexpr u32 CRYPT_DELETEKEYSET = 0x00000010;
constexpr u32 CRYPT_MACHINE_KEYSET = 0x00000020;
constexpr u32 CRYPT_SILENT = 0x00000040;

constexpr u32 CALG_MD5 = 0x00008003;
constexpr u32 CALG_SHA1 = 0x00008004;
constexpr u32 CALG_SHA_256 = 0x0000800c;
constexpr u32 CALG_SHA_384 = 0x0000800d;
constexpr u32 CALG_SHA_512 = 0x0000800e;
constexpr u32 CALG_RC4 = 0x00006801;
constexpr u32 CALG_RC2 = 0x00006602;
constexpr u32 CALG_DES = 0x00006601;
constexpr u32 CALG_AES_128 = 0x0000660e;
constexpr u32 CALG_AES_192 = 0x0000660f;
constexpr u32 CALG_AES_256 = 0x00006610;

constexpr u32 HP_ALGID = 1;
constexpr u32 HP_HASHVAL = 2;
constexpr u32 HP_HASHSIZE = 4;

constexpr u32 CRYPT_STRING_BASE64 = 0x00000001;
constexpr u32 CRYPT_STRING_NOCRLF = 0x40000000;
constexpr u32 CRYPT_STRING_HEX = 0x00000004;
constexpr u32 CRYPT_STRING_HEXASCII = 0x00000005;
constexpr u32 CRYPT_STRING_HEXRAW = 0x0000000c;
constexpr u8 PLAINTEXTKEYBLOB_ = 0x08;
constexpr u8 CUR_BLOB_VERSION_ = 0x02;

struct ProvObj {
    u32 type;
};

struct KeyObj {
    u32 alg;
    u8* key;
    u32 len;
    rc4_state rc4;
    bool rc4_ready;
};

struct HashObj {
    u32 alg;
    int hash_idx;
    hash_state md;
    hmac_state hmac;
    bool is_hmac;
    u8* base_key;
    u32 base_key_len;
};

static int hash_index_for(u32 alg) {
    const char* name = "sha1";
    switch (alg) {
    case CALG_MD5: name = "md5"; break;
    case CALG_SHA1: name = "sha1"; break;
    case CALG_SHA_256: name = "sha256"; break;
    case CALG_SHA_384: name = "sha384"; break;
    case CALG_SHA_512: name = "sha512"; break;
    default: return -1;
    }
    return find_hash(name);
}

static bool random_bytes(void* buffer, u32 len) {
    u8* out = (u8*)buffer;
    u32 done = 0;
    while (done < len) {
        unsigned long n = rng_get_bytes(out + done, len - done, nullptr);
        if (!n)
            break;
        done += (u32)n;
    }
    if (done == len)
        return true;
    // The bundled RNG is not always seeded at startup (rng_get_bytes
    // returns 0), which made SystemFunction036/CryptGenRandom fail and
    // DFEngine's std::random_device throw "invalid random_device value"
    // -> terminate -> abort at 0x100E4D3B. Fall back to the kernel.
    FILE* f = fopen("/dev/urandom", "rb");
    if (!f)
        return false;
    while (done < len) {
        size_t n = fread(out + done, 1, len - done, f);
        if (!n) {
            fclose(f);
            return false;
        }
        done += (u32)n;
    }
    fclose(f);
    return true;
}

static bool finish_hash(HashObj* h, u8* digest, u32* out_len) {
    if (!h || !digest || !out_len)
        return false;
    if (h->is_hmac) {
        hmac_state copy = h->hmac;
        unsigned long len = MAXBLOCKSIZE;
        if (hmac_done(&copy, digest, &len) != CRYPT_OK)
            return false;
        *out_len = (u32)len;
    } else {
        if (hash_is_valid(h->hash_idx) != CRYPT_OK)
            return false;
        hash_state copy = h->md;
        if (hash_descriptor[h->hash_idx].done(&copy, digest) != CRYPT_OK)
            return false;
        *out_len = (u32)hash_descriptor[h->hash_idx].hashsize;
    }
    return true;
}

static ProvObj* prov_from(u32 h) {
    return (ProvObj*)handle_get(h, HANDLE_CRYPTPROV);
}
static HashObj* hash_from(u32 h) {
    return (HashObj*)handle_get(h, HANDLE_CRYPTHASH);
}
static KeyObj* key_from(u32 h) {
    return (KeyObj*)handle_get(h, HANDLE_CRYPTKEY);
}

extern "C" {

BOOL MEW4GAPI CryptAcquireContextA(u32* phProv, const char* container, const char* provider,
                                 u32 provType, u32 flags) {
    (void)container;
    (void)provider;
    if (!phProv)
        return FALSE_;
    if (flags & CRYPT_DELETEKEYSET) {
        *phProv = 0;
        return TRUE_;
    }
    ProvObj* p = (ProvObj*)calloc(1, sizeof(ProvObj));
    if (!p) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE_;
    }
    p->type = provType;
    u32 h = handle_alloc(HANDLE_CRYPTPROV, p);
    if (!h) {
        free(p);
        return FALSE_;
    }
    *phProv = h;
    return TRUE_;
}

BOOL MEW4GAPI CryptAcquireContextW(u32* phProv, const u16* container, const u16* provider,
                                 u32 provType, u32 flags) {
    char c[256] = "", p[256] = "";
    utf16_to_utf8(container, -1, c, sizeof(c));
    utf16_to_utf8(provider, -1, p, sizeof(p));
    return CryptAcquireContextA(phProv, c[0] ? c : nullptr, p[0] ? p : nullptr, provType,
                                flags);
}

BOOL MEW4GAPI CryptReleaseContext(u32 prov, u32 flags) {
    (void)flags;
    void* ptr = nullptr;
    if (!handle_close(prov, &ptr, nullptr, HANDLE_NONE, false, HANDLE_CRYPTPROV)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    free(ptr);
    return TRUE_;
}

BOOL MEW4GAPI CryptGenRandom(u32 prov, u32 len, u8* buffer) {
    (void)prov;
    // A zero-byte request is valid and fills nothing.
    if (len == 0)
        return TRUE_;
    if (!buffer)
        return FALSE_;
    return random_bytes(buffer, len) ? TRUE_ : FALSE_;
}

bool crypto_random_bytes(void* buffer, u32 len) {
    if (!buffer || len == 0)
        return false;
    return random_bytes(buffer, len);
}

BOOL MEW4GAPI SystemFunction036(void* buffer, u32 len) {
    if (len == 0)
        return TRUE_;
    if (!buffer)
        return FALSE_;
    return random_bytes(buffer, len) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI CryptCreateHash(u32 prov, u32 alg, u32 base_key, u32 flags, u32* phHash) {
    (void)prov;
    (void)flags;
    if (!phHash) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    HashObj* h = (HashObj*)calloc(1, sizeof(HashObj));
    if (!h) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE_;
    }
    h->alg = alg;
    h->hash_idx = hash_index_for(alg);
    if (hash_is_valid(h->hash_idx) != CRYPT_OK) {
        free(h);
        return FALSE_;
    }
    KeyObj* key = base_key ? key_from(base_key) : nullptr;
    if (base_key && !key) {
        free(h);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (key) {
        if (hmac_init(&h->hmac, h->hash_idx, key->key, key->len) != CRYPT_OK) {
            free(h);
            return FALSE_;
        }
        h->is_hmac = true;
        h->base_key = (u8*)malloc(key->len);
        if (h->base_key) {
            memcpy(h->base_key, key->key, key->len);
            h->base_key_len = key->len;
        }
    } else {
        if (hash_descriptor[h->hash_idx].init(&h->md) != CRYPT_OK) {
            free(h);
            return FALSE_;
        }
    }
    u32 handle = handle_alloc(HANDLE_CRYPTHASH, h);
    if (!handle) {
        free(h->base_key);
        free(h);
        return FALSE_;
    }
    *phHash = handle;
    return TRUE_;
}

BOOL MEW4GAPI CryptHashData(u32 hash, const u8* data, u32 len, u32 flags) {
    (void)flags;
    HashObj* h = hash_from(hash);
    if (!h || (!data && len))
        return FALSE_;
    if (len == 0)
        return TRUE_;
    if (h->is_hmac)
        return hmac_process(&h->hmac, data, len) == CRYPT_OK ? TRUE_ : FALSE_;
    return hash_descriptor[h->hash_idx].process(&h->md, data, len) == CRYPT_OK ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI CryptGetHashParam(u32 hash, u32 param, u8* data, u32* len, u32 flags) {
    (void)flags;
    HashObj* h = hash_from(hash);
    if (!h || !len)
        return FALSE_;
    if (param == HP_ALGID) {
        u32 need = 4;
        if (!data || *len < need) {
            *len = need;
            if (!data)
                return TRUE_;
            teb_set_last_error(234); // ERROR_MORE_DATA
            return FALSE_;
        }
        *(u32*)data = h->alg;
        *len = need;
        return TRUE_;
    }
    u32 digest_len = (u32)hash_descriptor[h->hash_idx].hashsize;
    if (param == HP_HASHSIZE) {
        u32 need = 4;
        if (!data || *len < need) {
            *len = need;
            if (!data)
                return TRUE_;
            teb_set_last_error(234); // ERROR_MORE_DATA
            return FALSE_;
        }
        *(u32*)data = digest_len;
        *len = need;
        return TRUE_;
    }
    if (param != HP_HASHVAL) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    unsigned char digest[MAXBLOCKSIZE];
    u32 out_len = 0;
    if (!finish_hash(h, digest, &out_len))
        return FALSE_;
    if (!data || *len < out_len) {
        *len = out_len;
        if (!data)
            return TRUE_;
        teb_set_last_error(234); // ERROR_MORE_DATA
        return FALSE_;
    }
    memcpy(data, digest, out_len);
    *len = out_len;
    return TRUE_;
}

BOOL MEW4GAPI CryptDestroyHash(u32 hash) {
    void* ptr = nullptr;
    if (!handle_close(hash, &ptr, nullptr, HANDLE_NONE, false, HANDLE_CRYPTHASH)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    HashObj* h = (HashObj*)ptr;
    free(h->base_key);
    free(h);
    return TRUE_;
}

static u32 key_len_for(u32 alg) {
    switch (alg) {
    case CALG_RC4:
    case CALG_RC2:
    case CALG_AES_128: return 16;
    case CALG_AES_192: return 24;
    case CALG_AES_256: return 32;
    case CALG_DES: return 8;
    default: return 16;
    }
}

BOOL MEW4GAPI CryptDeriveKey(u32 prov, u32 alg, u32 base_hash, u32 flags, u32* phKey) {
    (void)prov;
    HashObj* h = hash_from(base_hash);
    if (!h || !phKey)
        return FALSE_;
    unsigned char digest[MAXBLOCKSIZE];
    u32 out_len = 0;
    if (!finish_hash(h, digest, &out_len))
        return FALSE_;
    KeyObj* k = (KeyObj*)calloc(1, sizeof(KeyObj));
    if (!k)
        return FALSE_;
    k->alg = alg;
    u32 req_bits = flags >> 16;
    if (req_bits && (req_bits % 8) == 0 && req_bits <= 2048)
        k->len = req_bits / 8;
    else
        k->len = key_len_for(alg);
    k->key = (u8*)malloc(k->len);
    if (!k->key) {
        free(k);
        return FALSE_;
    }
    if (k->len <= out_len) {
        memcpy(k->key, digest, k->len);
    } else {
        // Windows CAPI CryptDeriveKey 0x36/0x5C double-hash expansion.
        u8 buf1[64], buf2[64];
        memset(buf1, 0x36, sizeof(buf1));
        memset(buf2, 0x5c, sizeof(buf2));
        u32 n = out_len < 64 ? out_len : 64;
        for (u32 i = 0; i < n; i++) {
            buf1[i] ^= digest[i];
            buf2[i] ^= digest[i];
        }
        unsigned char d1[MAXBLOCKSIZE], d2[MAXBLOCKSIZE];
        hash_state md1, md2;
        hash_descriptor[h->hash_idx].init(&md1);
        hash_descriptor[h->hash_idx].process(&md1, buf1, sizeof(buf1));
        hash_descriptor[h->hash_idx].done(&md1, d1);
        hash_descriptor[h->hash_idx].init(&md2);
        hash_descriptor[h->hash_idx].process(&md2, buf2, sizeof(buf2));
        hash_descriptor[h->hash_idx].done(&md2, d2);
        u32 first = out_len < k->len ? out_len : k->len;
        memcpy(k->key, d1, first);
        if (k->len > first) {
            u32 second = k->len - first;
            if (second > out_len) second = out_len;
            memcpy(k->key + first, d2, second);
            if (first + second < k->len)
                memset(k->key + first + second, 0, k->len - first - second);
        }
    }
    u32 handle = handle_alloc(HANDLE_CRYPTKEY, k);
    if (!handle) {
        free(k->key);
        free(k);
        return FALSE_;
    }
    *phKey = handle;
    return TRUE_;
}

BOOL MEW4GAPI CryptGenKey(u32 prov, u32 alg, u32 flags, u32* phKey) {
    (void)prov;
    (void)flags;
    if (!phKey)
        return FALSE_;
    KeyObj* k = (KeyObj*)calloc(1, sizeof(KeyObj));
    if (!k)
        return FALSE_;
    k->alg = alg;
    k->len = key_len_for(alg);
    k->key = (u8*)malloc(k->len);
    if (!k->key || !random_bytes(k->key, k->len)) {
        free(k->key);
        free(k);
        return FALSE_;
    }
    u32 handle = handle_alloc(HANDLE_CRYPTKEY, k);
    if (!handle) {
        free(k->key);
        free(k);
        return FALSE_;
    }
    *phKey = handle;
    return TRUE_;
}

BOOL MEW4GAPI CryptDestroyKey(u32 key) {
    void* ptr = nullptr;
    if (!handle_close(key, &ptr, nullptr, HANDLE_NONE, false, HANDLE_CRYPTKEY)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    KeyObj* k = (KeyObj*)ptr;
    free(k->key);
    free(k);
    return TRUE_;
}

BOOL MEW4GAPI CryptEncrypt(u32 key, u32 hash, BOOL final, u32 flags, u8* data, u32* len,
                         u32 buf_len) {
    (void)flags;
    KeyObj* k = key_from(key);
    if (!k || !len || k->alg != CALG_RC4) {
        teb_set_last_error(k ? 0x80090008u /* NTE_BAD_ALGID */ : ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!data)
        return TRUE_; // RC4 ciphertext has the same length as plaintext.
    if (*len > buf_len) {
        teb_set_last_error(234); // ERROR_MORE_DATA
        return FALSE_;
    }
    if (hash && !CryptHashData(hash, data, *len, 0))
        return FALSE_;
    if (!k->rc4_ready) {
        if (rc4_stream_setup(&k->rc4, k->key, k->len) != CRYPT_OK)
            return FALSE_;
        k->rc4_ready = true;
    }
    if (rc4_stream_crypt(&k->rc4, data, *len, data) != CRYPT_OK)
        return FALSE_;
    if (final) {
        rc4_stream_done(&k->rc4);
        k->rc4_ready = false;
    }
    return TRUE_;
}

BOOL MEW4GAPI CryptDecrypt(u32 key, u32 hash, BOOL final, u32 flags, u8* data, u32* len) {
    (void)flags;
    if (!len || !data)
        return FALSE_;
    KeyObj* k = key_from(key);
    if (!k || k->alg != CALG_RC4) {
        teb_set_last_error(k ? 0x80090008u /* NTE_BAD_ALGID */ : ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!k->rc4_ready) {
        if (rc4_stream_setup(&k->rc4, k->key, k->len) != CRYPT_OK)
            return FALSE_;
        k->rc4_ready = true;
    }
    if (rc4_stream_crypt(&k->rc4, data, *len, data) != CRYPT_OK)
        return FALSE_;
    if (final) {
        rc4_stream_done(&k->rc4);
        k->rc4_ready = false;
    }
    if (hash && !CryptHashData(hash, data, *len, 0))
        return FALSE_;
    return TRUE_;
}

BOOL MEW4GAPI CryptImportKey(u32 prov, const u8* blob, u32 blob_len, u32 pub_key, u32 flags,
                           u32* phKey) {
    (void)prov;
    (void)pub_key;
    (void)flags;
    if (!blob || blob_len < 8 || !phKey) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 alg = CALG_RC4;
    u32 key_len = 0;
    u32 offset = 8;
    if (blob[0] == PLAINTEXTKEYBLOB_) {
        if (blob_len < 12) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return FALSE_;
        }
        u32 hdr_alg = 0, dw_key_size = 0;
        memcpy(&hdr_alg, blob + 4, 4);
        memcpy(&dw_key_size, blob + 8, 4);
        if (dw_key_size == 0 || blob_len - 12 < dw_key_size) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return FALSE_;
        }
        alg = hdr_alg ? hdr_alg : CALG_RC4;
        key_len = dw_key_size;
        offset = 12;
    } else {
        u32 hdr_alg = 0;
        memcpy(&hdr_alg, blob + 4, 4);
        if (hdr_alg)
            alg = hdr_alg;
        key_len = key_len_for(alg);
    }
    KeyObj* k = (KeyObj*)calloc(1, sizeof(KeyObj));
    if (!k)
        return FALSE_;
    k->alg = alg;
    k->len = key_len;
    k->key = (u8*)malloc(k->len);
    if (!k->key) {
        free(k);
        return FALSE_;
    }
    u32 available = blob_len - offset;
    u32 copy = available < k->len ? available : k->len;
    memset(k->key, 0, k->len);
    if (copy)
        memcpy(k->key, blob + offset, copy);
    u32 handle = handle_alloc(HANDLE_CRYPTKEY, k);
    if (!handle) {
        free(k->key);
        free(k);
        return FALSE_;
    }
    *phKey = handle;
    return TRUE_;
}

BOOL MEW4GAPI CryptExportKey(u32 key, u32 pub_key, u32 blob_type, u32 flags, u8* blob,
                           u32* blob_len) {
    (void)pub_key;
    (void)flags;
    KeyObj* k = key_from(key);
    if (!k || !blob_len) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (blob_type == PLAINTEXTKEYBLOB_) {
        u32 need = 12 + k->len;
        if (!blob || *blob_len < need) {
            *blob_len = need;
            if (blob)
                teb_set_last_error(234); // ERROR_MORE_DATA
            return blob ? FALSE_ : TRUE_;
        }
        blob[0] = PLAINTEXTKEYBLOB_;
        blob[1] = CUR_BLOB_VERSION_;
        blob[2] = 0;
        blob[3] = 0;
        memcpy(blob + 4, &k->alg, 4);
        memcpy(blob + 8, &k->len, 4);
        memcpy(blob + 12, k->key, k->len);
        *blob_len = need;
        return TRUE_;
    }
    u32 need = k->len;
    if (!blob || *blob_len < need) {
        *blob_len = need;
        if (blob)
            teb_set_last_error(234); // ERROR_MORE_DATA
        return blob ? FALSE_ : TRUE_;
    }
    memcpy(blob, k->key, need);
    *blob_len = need;
    return TRUE_;
}

BOOL MEW4GAPI CryptSetKeyParam(u32 key, u32 param, const u8* data, u32 flags) {
    (void)key;
    (void)param;
    (void)data;
    (void)flags;
    return TRUE_;
}

BOOL MEW4GAPI CryptSetHashParam(u32 hash, u32 param, const u8* data, u32 flags) {
    (void)hash;
    (void)param;
    (void)data;
    (void)flags;
    return TRUE_;
}

BOOL MEW4GAPI CryptGetProvParam(u32 prov, u32 param, u8* data, u32* len, u32 flags) {
    (void)prov;
    (void)param;
    (void)flags;
    if (len)
        *len = 0;
    (void)data;
    return FALSE_;
}

BOOL MEW4GAPI CryptGetUserKey(u32 prov, u32 key_spec, u32* phKey) {
    (void)prov;
    (void)key_spec;
    if (phKey)
        *phKey = 0;
    return FALSE_;
}

BOOL MEW4GAPI CryptEnumProvidersA(u32 index, u32* reserved, u32 flags, u32* prov_type,
                                char* name, u32* name_len) {
    (void)index;
    (void)reserved;
    (void)flags;
    (void)name;
    (void)name_len;
    if (prov_type)
        *prov_type = PROV_RSA_FULL;
    return FALSE_;
}

BOOL MEW4GAPI CryptEnumProvidersW(u32 index, u32* reserved, u32 flags, u32* prov_type,
                                u16* name, u32* name_len) {
    return CryptEnumProvidersA(index, reserved, flags, prov_type, nullptr, name_len);
}

BOOL MEW4GAPI CryptSignHashA(u32 hash, u32 key_spec, const char* desc, u32 flags, u8* sig,
                           u32* sig_len) {
    (void)hash;
    (void)key_spec;
    (void)desc;
    (void)flags;
    (void)sig;
    if (sig_len)
        *sig_len = 0;
    return FALSE_;
}

BOOL MEW4GAPI CryptSignHashW(u32 hash, u32 key_spec, const u16* desc, u32 flags, u8* sig,
                           u32* sig_len) {
    return CryptSignHashA(hash, key_spec, nullptr, flags, sig, sig_len);
}

BOOL MEW4GAPI CryptVerifySignatureA(u32 hash, const u8* sig, u32 sig_len, u32 pub_key,
                                  const char* desc, u32 flags) {
    (void)hash;
    (void)sig;
    (void)sig_len;
    (void)pub_key;
    (void)desc;
    (void)flags;
    return FALSE_;
}

BOOL MEW4GAPI CryptVerifySignatureW(u32 hash, const u8* sig, u32 sig_len, u32 pub_key,
                                  const u16* desc, u32 flags) {
    return CryptVerifySignatureA(hash, sig, sig_len, pub_key, nullptr, flags);
}

static const char hex[] = "0123456789ABCDEF";

BOOL MEW4GAPI CryptBinaryToStringA(const u8* data, u32 data_len, u32 flags, char* out,
                                 u32* out_len) {
    if (!out_len) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (!data) {
        if (data_len > 0) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return FALSE_;
        }
        data = (const u8*)"";
    }
    u32 mode = flags & 0x0000000f;
    u32 need = 0;
    if (mode == CRYPT_STRING_BASE64) {
        need = 4 * ((data_len + 2) / 3) + 1;
        if (!out || *out_len < need) {
            *out_len = need;
            if (out)
                teb_set_last_error(234); // ERROR_MORE_DATA
            return out ? FALSE_ : TRUE_;
        }
        if (data_len == 0) {
            out[0] = 0;
            *out_len = 0;
            return TRUE_;
        }
        unsigned long n = need;
        if (base64_encode(data, data_len, out, &n) != CRYPT_OK)
            return FALSE_;
        out[n] = 0;
        *out_len = (u32)n;
        return TRUE_;
    }
    if (mode == CRYPT_STRING_HEX || mode == CRYPT_STRING_HEXRAW ||
        mode == CRYPT_STRING_HEXASCII) {
        need = data_len * 2 + 1;
        if (!out || *out_len < need) {
            *out_len = need;
            if (out)
                teb_set_last_error(234); // ERROR_MORE_DATA
            return out ? FALSE_ : TRUE_;
        }
        u32 p = 0;
        for (u32 i = 0; i < data_len; i++) {
            out[p++] = hex[data[i] >> 4];
            out[p++] = hex[data[i] & 0xf];
        }
        out[p] = 0;
        *out_len = p;
        return TRUE_;
    }
    *out_len = 0;
    teb_set_last_error(ERROR_INVALID_PARAMETER);
    return FALSE_;
}

BOOL MEW4GAPI CryptBinaryToStringW(const u8* data, u32 data_len, u32 flags, u16* out,
                                 u32* out_len) {
    if (!out_len) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 need = 0;
    if (!CryptBinaryToStringA(data, data_len, flags, nullptr, &need))
        return FALSE_;
    if (!out || *out_len < need) {
        *out_len = need;
        if (out)
            teb_set_last_error(234); // ERROR_MORE_DATA
        return out ? FALSE_ : TRUE_;
    }
    char* tmp = (char*)malloc(need);
    if (!tmp) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE_;
    }
    u32 cap = need;
    if (!CryptBinaryToStringA(data, data_len, flags, tmp, &cap)) {
        free(tmp);
        return FALSE_;
    }
    for (u32 i = 0; i <= cap; i++)
        out[i] = (u16)(u8)tmp[i];
    free(tmp);
    *out_len = cap;
    return TRUE_;
}

} // extern "C"

static const ModuleExport g_crypto_exports[] = {
    {"CryptAcquireContextA", 0, (void*)(uptr)&CryptAcquireContextA, nullptr},
    {"CryptAcquireContextW", 0, (void*)(uptr)&CryptAcquireContextW, nullptr},
    {"CryptReleaseContext", 0, (void*)(uptr)&CryptReleaseContext, nullptr},
    {"CryptGenRandom", 0, (void*)(uptr)&CryptGenRandom, nullptr},
    {"SystemFunction036", 0, (void*)(uptr)&SystemFunction036, nullptr},
    {"CryptCreateHash", 0, (void*)(uptr)&CryptCreateHash, nullptr},
    {"CryptHashData", 0, (void*)(uptr)&CryptHashData, nullptr},
    {"CryptGetHashParam", 0, (void*)(uptr)&CryptGetHashParam, nullptr},
    {"CryptDestroyHash", 0, (void*)(uptr)&CryptDestroyHash, nullptr},
    {"CryptDeriveKey", 0, (void*)(uptr)&CryptDeriveKey, nullptr},
    {"CryptGenKey", 0, (void*)(uptr)&CryptGenKey, nullptr},
    {"CryptDestroyKey", 0, (void*)(uptr)&CryptDestroyKey, nullptr},
    {"CryptEncrypt", 0, (void*)(uptr)&CryptEncrypt, nullptr},
    {"CryptDecrypt", 0, (void*)(uptr)&CryptDecrypt, nullptr},
    {"CryptImportKey", 0, (void*)(uptr)&CryptImportKey, nullptr},
    {"CryptExportKey", 0, (void*)(uptr)&CryptExportKey, nullptr},
    {"CryptSetKeyParam", 0, (void*)(uptr)&CryptSetKeyParam, nullptr},
    {"CryptSetHashParam", 0, (void*)(uptr)&CryptSetHashParam, nullptr},
    {"CryptGetProvParam", 0, (void*)(uptr)&CryptGetProvParam, nullptr},
    {"CryptGetUserKey", 0, (void*)(uptr)&CryptGetUserKey, nullptr},
    {"CryptEnumProvidersA", 0, (void*)(uptr)&CryptEnumProvidersA, nullptr},
    {"CryptEnumProvidersW", 0, (void*)(uptr)&CryptEnumProvidersW, nullptr},
    {"CryptSignHashA", 0, (void*)(uptr)&CryptSignHashA, nullptr},
    {"CryptSignHashW", 0, (void*)(uptr)&CryptSignHashW, nullptr},
    {"CryptVerifySignatureA", 0, (void*)(uptr)&CryptVerifySignatureA, nullptr},
    {"CryptVerifySignatureW", 0, (void*)(uptr)&CryptVerifySignatureW, nullptr},
    {"CryptBinaryToStringA", 0, (void*)(uptr)&CryptBinaryToStringA, nullptr},
    {"CryptBinaryToStringW", 0, (void*)(uptr)&CryptBinaryToStringW, nullptr},
};

void crypto_init(void) {
    static bool registered = false;
    if (!registered) {
        register_all_hashes();
        registered = true;
    }

    Module* m = module_find("advapi32.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < (u32)ARRAY_SIZE(g_crypto_exports); i++)
        installed += module_set_export_fn(m, g_crypto_exports[i].name,
                                          g_crypto_exports[i].fn);
    LOG_DEBUG("advapi32: installed %u crypto exports", installed);
}
