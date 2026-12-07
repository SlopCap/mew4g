// BCrypt (CNG) subset backed by libtomcrypt.
//
// Many GOG and modern game DLLs import bcrypt.dll. GOG Galaxy's SDK is the
// first one mew4g needs: it hashes data, derives/holds AES keys, encrypts
// packets and uses signatures for peer authentication. Asymmetric operations
// use LibTomMath through LibTomCrypt; unsupported formats fail explicitly.

#include "win32/bcrypt.h"

#include "core/common.h"
#include "core/log.h"
#include "core/strings.h"
#include "module/module.h"

#include <tomcrypt.h>

#include <stdlib.h>
#include <string.h>

namespace {

constexpr i32 kSuccess = 0;
constexpr i32 kBufferTooSmall = (i32)0xC0000023;
constexpr i32 kInvalidHandle = (i32)0xC0000008;
constexpr i32 kInvalidParameter = (i32)0xC000000D;
constexpr i32 kNotSupported = (i32)0xC00000BB;
constexpr i32 kInvalidSignature = (i32)0xC000A000;

constexpr u32 kAlgHandleHmacFlag = 0x00000008;
constexpr u32 kHashReusableFlag = 0x00000004; // BCRYPT_HASH_REUSABLE_FLAG
constexpr u32 kBlockPadding = 0x00000001;
constexpr u32 kUseSystemPreferredRng = 0x00000002;
constexpr u32 kObjectLength = 512;

constexpr u32 kModeCbc = 1;
constexpr u32 kModeEcb = 2;
constexpr u32 kModeCtr = 3;
constexpr u32 kHandleAlg = 0x414c4748;
constexpr u32 kHandleHash = 0x48415348;
constexpr u32 kHandleKey = 0x4b455948;

enum AlgKind : u32 {
    ALG_HASH = 1,
    ALG_CIPHER = 2,
    ALG_RNG = 3,
    ALG_RSA = 4,
    ALG_ECDSA = 5,
    ALG_ECDH = 6,
};

struct BcryptAlg {
    u32 handle_type;
    u32 kind;
    u32 flags;
    int idx;          // hash or cipher descriptor index
    u32 mode;
    u32 bits;
    u16 name[64];
};

struct BcryptHash {
    u32 handle_type;
    int idx;
    bool hmac;
    bool reusable;
    hash_state md;
    hmac_state hm;
    // HMAC needs the key again when a reusable hash is reset after Finish.
    u8* hmac_key;
    u32 hmac_key_len;
};

struct BcryptKey {
    u32 handle_type;
    u32 kind;
    u32 bits;
    bool finalized;
    rsa_key rsa;
    ecc_key ecc;
    int cipher_idx;
    u32 mode;
    u8* key;
    u32 key_len;
};

usize wide_len16(const u16* w) {
    usize n = 0;
    while (w && w[n])
        n++;
    return n;
}

bool wide_eq_ascii(const u16* w, const char* ascii) {
    if (!w)
        return false;
    while (*ascii) {
        u16 a = (u16)*ascii++;
        u16 b = *w++;
        if (a >= 'A' && a <= 'Z')
            a = (u16)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z')
            b = (u16)(b - 'A' + 'a');
        if (a != b)
            return false;
    }
    return *w == 0;
}

void copy_wide(u16* dst, usize cap, const u16* src) {
    usize i = 0;
    if (!dst || !cap)
        return;
    while (src && src[i] && i + 1 < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

int hash_index_for(const u16* alg) {
    if (wide_eq_ascii(alg, "SHA1") || wide_eq_ascii(alg, "SHA-1"))
        return find_hash("sha1");
    if (wide_eq_ascii(alg, "SHA256") || wide_eq_ascii(alg, "SHA-256"))
        return find_hash("sha256");
    if (wide_eq_ascii(alg, "SHA384") || wide_eq_ascii(alg, "SHA-384"))
        return find_hash("sha384");
    if (wide_eq_ascii(alg, "SHA512") || wide_eq_ascii(alg, "SHA-512"))
        return find_hash("sha512");
    if (wide_eq_ascii(alg, "MD5"))
        return find_hash("md5");
    if (wide_eq_ascii(alg, "MD4"))
        return find_hash("md4");
    return -1;
}

const char* mode_name(u32 mode) {
    switch (mode) {
    case kModeEcb: return "ChainingModeECB";
    case kModeCtr: return "ChainingModeCTR";
    default: return "ChainingModeCBC";
    }
}

i32 MEW4GAPI BCryptOpenAlgorithmProvider(void** phAlg, const u16* alg_id,
                                         const u16* implementation, u32 flags) {
    (void)implementation;
    if (!phAlg || !alg_id)
        return kInvalidParameter;

    BcryptAlg* alg = (BcryptAlg*)calloc(1, sizeof(BcryptAlg));
    if (!alg)
        return kNotSupported;
    alg->handle_type = kHandleAlg;
    alg->flags = flags;
    copy_wide(alg->name, ARRAY_SIZE(alg->name), alg_id);

    if (wide_eq_ascii(alg_id, "RNG")) {
        alg->kind = ALG_RNG;
    } else if (wide_eq_ascii(alg_id, "AES")) {
        alg->kind = ALG_CIPHER;
        alg->idx = find_cipher("aes");
        alg->mode = kModeCbc;
        if (alg->idx < 0) {
            free(alg);
            return kNotSupported;
        }
    } else if (wide_eq_ascii(alg_id, "RSA") || wide_eq_ascii(alg_id, "RSA_SIGN")) {
        alg->kind = ALG_RSA;
    } else if (wide_eq_ascii(alg_id, "ECDSA_P256") || wide_eq_ascii(alg_id, "ECDSA_P384") ||
               wide_eq_ascii(alg_id, "ECDSA_P521") || wide_eq_ascii(alg_id, "ECDH_P256") ||
               wide_eq_ascii(alg_id, "ECDH_P384") || wide_eq_ascii(alg_id, "ECDH_P521")) {
        alg->kind = (wide_eq_ascii(alg_id, "ECDSA_P256") || wide_eq_ascii(alg_id, "ECDSA_P384") ||
                     wide_eq_ascii(alg_id, "ECDSA_P521")) ? ALG_ECDSA : ALG_ECDH;
        alg->bits = (wide_eq_ascii(alg_id, "ECDSA_P256") || wide_eq_ascii(alg_id, "ECDH_P256")) ? 256 :
                    (wide_eq_ascii(alg_id, "ECDSA_P384") || wide_eq_ascii(alg_id, "ECDH_P384")) ? 384 : 521;
    } else {
        int idx = hash_index_for(alg_id);
        if (idx < 0) {
            LOG_WARN("bcrypt: unsupported algorithm");
            free(alg);
            return kNotSupported;
        }
        alg->kind = ALG_HASH;
        alg->idx = idx;
        alg->mode = (flags & kAlgHandleHmacFlag) ? 1 : 0;
    }

    *phAlg = alg;
    return kSuccess;
}

i32 MEW4GAPI BCryptCloseAlgorithmProvider(void* hAlg, u32 flags) {
    (void)flags;
    BcryptAlg* alg = (BcryptAlg*)hAlg;
    if (!alg || alg->handle_type != kHandleAlg)
        return kInvalidHandle;
    zeromem(alg, sizeof(*alg));
    free(alg);
    return kSuccess;
}

i32 MEW4GAPI BCryptGetProperty(void* hAlg, const u16* property, u8* output,
                               u32 output_len, u32* result, u32 flags) {
    (void)flags;
    if (!hAlg || !property || !result)
        return kInvalidParameter;
    u32 handle_type = *(u32*)hAlg;
    BcryptAlg* alg = handle_type == kHandleAlg ? (BcryptAlg*)hAlg : nullptr;
    BcryptKey* key = handle_type == kHandleKey ? (BcryptKey*)hAlg : nullptr;
    BcryptHash* hash = handle_type == kHandleHash ? (BcryptHash*)hAlg : nullptr;
    if (!alg && !key && !hash)
        return kInvalidHandle;

    u32 need = 0;
    const u8* value = nullptr;
    u32 hash_len = 0;
    u32 block_len = 0;
    u16 mode_buf[32];
    if ((alg && alg->kind == ALG_HASH) || hash) {
        int idx = hash ? hash->idx : alg->idx;
        hash_len = (u32)hash_descriptor[idx].hashsize;
        block_len = (u32)hash_descriptor[idx].blocksize;
    } else if ((alg && alg->kind == ALG_CIPHER) || (key && key->kind == ALG_CIPHER)) {
        block_len = (u32)cipher_descriptor[key ? key->cipher_idx : alg->idx].block_length;
    }

    if (wide_eq_ascii(property, "ObjectLength")) {
        value = (const u8*)&kObjectLength;
        need = sizeof(kObjectLength);
    } else if (wide_eq_ascii(property, "HashDigestLength") ||
               wide_eq_ascii(property, "HashLength")) {
        if (!hash_len)
            return kInvalidParameter;
        value = (const u8*)&hash_len;
        need = sizeof(hash_len);
    } else if (wide_eq_ascii(property, "HashBlockLength") ||
               wide_eq_ascii(property, "BlockLength")) {
        if (!block_len)
            return kInvalidParameter;
        value = (const u8*)&block_len;
        need = sizeof(block_len);
    } else if (wide_eq_ascii(property, "AlgorithmName") && alg) {
        need = (u32)(wide_len16(alg->name) + 1) * sizeof(u16);
        value = (const u8*)alg->name;
    } else if (wide_eq_ascii(property, "ChainingMode") &&
               ((alg && alg->kind == ALG_CIPHER) || (key && key->kind == ALG_CIPHER))) {
        const char* m = mode_name(key ? key->mode : alg->mode);
        usize i = 0;
        while (m[i] && i + 1 < ARRAY_SIZE(mode_buf)) {
            mode_buf[i] = (u16)m[i];
            i++;
        }
        mode_buf[i] = 0;
        need = (u32)(i + 1) * sizeof(u16);
        value = (const u8*)mode_buf;
    } else {
        *result = 0;
        return kNotSupported;
    }

    if (!output || output_len < need) {
        *result = need;
        return output ? kBufferTooSmall : kSuccess;
    }
    memcpy(output, value, need);
    *result = need;
    return kSuccess;
}

i32 MEW4GAPI BCryptSetProperty(void* object, const u16* property, const u8* input,
                               u32 input_len, u32 flags) {
    if (!object) return kInvalidHandle;
    if (!property || !input || flags || !input_len || (input_len & 1))
        return kInvalidParameter;
    if (!wide_eq_ascii(property, "ChainingMode")) return kNotSupported;
    u32 type = *(u32*)object;
    BcryptAlg* alg = type == kHandleAlg ? (BcryptAlg*)object : nullptr;
    BcryptKey* key = type == kHandleKey ? (BcryptKey*)object : nullptr;
    if ((!alg || alg->kind != ALG_CIPHER) && (!key || key->kind != ALG_CIPHER))
        return kNotSupported;
    u16 mode[32];
    if (input_len > sizeof(mode)) return kInvalidParameter;
    memcpy(mode, input, input_len);
    if (mode[input_len / sizeof(u16) - 1] != 0) return kInvalidParameter;
    u32 value;
    if (wide_eq_ascii(mode, "ChainingModeCBC")) value = kModeCbc;
    else if (wide_eq_ascii(mode, "ChainingModeECB")) value = kModeEcb;
    else return kNotSupported;
    if (alg) alg->mode = value;
    else key->mode = value;
    return kSuccess;
}

i32 MEW4GAPI BCryptCreateHash(void* hAlg, void** phHash, u8* object,
                              u32 object_len, u8* secret, u32 secret_len,
                              u32 flags) {
    (void)object;
    (void)object_len;
    BcryptAlg* alg = (BcryptAlg*)hAlg;
    if (!alg || alg->handle_type != kHandleAlg || alg->kind != ALG_HASH || !phHash)
        return kInvalidParameter;

    BcryptHash* h = (BcryptHash*)calloc(1, sizeof(BcryptHash));
    if (!h)
        return kNotSupported;
    h->handle_type = kHandleHash;
    h->idx = alg->idx;
    h->reusable = (flags & kHashReusableFlag) != 0;
    if ((!secret && secret_len) || (!(alg->flags & kAlgHandleHmacFlag) && secret_len)) {
        free(h);
        return kInvalidParameter;
    }
    h->hmac = (alg->flags & kAlgHandleHmacFlag) != 0;
    if (h->hmac) {
        const u8 empty = 0;
        if (h->reusable && secret_len) {
            h->hmac_key = (u8*)malloc(secret_len);
            if (!h->hmac_key) {
                free(h);
                return kNotSupported;
            }
            memcpy(h->hmac_key, secret, secret_len);
            h->hmac_key_len = secret_len;
        }
        if (hmac_init(&h->hm, h->idx, secret ? secret : &empty, secret_len) != CRYPT_OK) {
            free(h->hmac_key);
            free(h);
            return kInvalidParameter;
        }
    } else if (hash_descriptor[h->idx].init(&h->md) != CRYPT_OK) {
        free(h);
        return kNotSupported;
    }
    *phHash = h;
    return kSuccess;
}

i32 MEW4GAPI BCryptDuplicateHash(void* hHash, void** phNewHash, u8* object,
                                 u32 object_len, u32 flags) {
    if (!hHash)
        return kInvalidHandle;
    if (!phNewHash || flags || (!object && object_len))
        return kInvalidParameter;
    if (object && object_len < kObjectLength)
        return kBufferTooSmall;

    BcryptHash* duplicate = (BcryptHash*)malloc(sizeof(BcryptHash));
    if (!duplicate)
        return kNotSupported;
    *duplicate = *(BcryptHash*)hHash;
    duplicate->hmac_key = nullptr;
    duplicate->hmac_key_len = 0;
    BcryptHash* source = (BcryptHash*)hHash;
    if (source->reusable && source->hmac && source->hmac_key_len) {
        duplicate->hmac_key = (u8*)malloc(source->hmac_key_len);
        if (!duplicate->hmac_key) {
            free(duplicate);
            return kNotSupported;
        }
        memcpy(duplicate->hmac_key, source->hmac_key, source->hmac_key_len);
        duplicate->hmac_key_len = source->hmac_key_len;
    }
    *phNewHash = duplicate;
    return kSuccess;
}

i32 MEW4GAPI BCryptHashData(void* hHash, const u8* input, u32 input_len,
                            u32 flags) {
    (void)flags;
    BcryptHash* h = (BcryptHash*)hHash;
    if (!h || (!input && input_len))
        return kInvalidParameter;
    if (input_len == 0)
        return kSuccess;
    int rc = h->hmac ? hmac_process(&h->hm, (u8*)input, input_len)
                     : hash_descriptor[h->idx].process(&h->md, (u8*)input, input_len);
    return rc == CRYPT_OK ? kSuccess : kInvalidParameter;
}

i32 MEW4GAPI BCryptFinishHash(void* hHash, u8* output, u32 output_len,
                              u32 flags) {
    (void)flags;
    BcryptHash* h = (BcryptHash*)hHash;
    if (!h || !output)
        return kInvalidParameter;
    u32 digest_len = (u32)hash_descriptor[h->idx].hashsize;
    // Windows requires output_len to match the hash digest size exactly.
    if (output_len != digest_len)
        return kInvalidParameter;
    int rc;
    if (h->hmac) {
        unsigned long len = output_len;
        rc = hmac_done(&h->hm, output, &len);
    } else {
        rc = hash_descriptor[h->idx].done(&h->md, output);
    }
    if (rc != CRYPT_OK)
        return kInvalidParameter;
    // A reusable hash resets itself so the next HashData starts fresh.
    if (h->reusable) {
        if (h->hmac)
            hmac_init(&h->hm, h->idx, h->hmac_key_len ? h->hmac_key : (const u8*)"",
                      h->hmac_key_len);
        else
            hash_descriptor[h->idx].init(&h->md);
    }
    return kSuccess;
}

i32 MEW4GAPI BCryptDestroyHash(void* hHash) {
    BcryptHash* h = (BcryptHash*)hHash;
    if (!h || h->handle_type != kHandleHash)
        return kInvalidHandle;
    if (h->hmac_key) {
        zeromem(h->hmac_key, h->hmac_key_len);
        free(h->hmac_key);
    }
    zeromem(h, sizeof(*h));
    free(h);
    return kSuccess;
}

i32 MEW4GAPI BCryptGenRandom(void* hAlg, u8* buffer, u32 len, u32 flags) {
    if (hAlg) {
        // BCRYPT_RNG_USE_ENTROPY_IN_BUFFER (0x1) is also valid with an RNG handle.
        if (flags != 0u && flags != 0x00000001u)
            return kInvalidParameter;
    } else if (flags != 0x00000002u) {
        return kInvalidParameter;
    }
    if (!buffer && len)
        return kInvalidParameter;
    if (!len)
        return kSuccess;
    unsigned long got = rng_get_bytes(buffer, len, nullptr);
    if (got == len)
        return kSuccess;
    // Fall back to the kernel entropy source.
    FILE* f = fopen("/dev/urandom", "rb");
    if (!f)
        return kNotSupported;
    u32 done = (u32)got;
    while (done < len) {
        size_t n = fread(buffer + done, 1, len - done, f);
        if (!n) {
            fclose(f);
            return kNotSupported;
        }
        done += (u32)n;
    }
    fclose(f);
    return kSuccess;
}

i32 MEW4GAPI BCryptGenerateSymmetricKey(void* hAlg, void** phKey, u8* object,
                                        u32 object_len, const u8* secret,
                                        u32 secret_len, u32 flags) {
    (void)object;
    (void)object_len;
    (void)flags;
    BcryptAlg* alg = (BcryptAlg*)hAlg;
    if (!alg || alg->kind != ALG_CIPHER || !phKey || !secret || !secret_len)
        return kInvalidParameter;

    BcryptKey* key = (BcryptKey*)calloc(1, sizeof(BcryptKey));
    if (!key)
        return kNotSupported;
    key->handle_type = kHandleKey;
    key->kind = ALG_CIPHER;
    key->cipher_idx = alg->idx;
    key->mode = alg->mode;
    key->key = (u8*)malloc(secret_len);
    if (!key->key) {
        free(key);
        return kNotSupported;
    }
    memcpy(key->key, secret, secret_len);
    key->key_len = secret_len;
    *phKey = key;
    return kSuccess;
}

i32 MEW4GAPI BCryptDestroyKey(void* hKey) {
    BcryptKey* key = (BcryptKey*)hKey;
    if (!key || key->handle_type != kHandleKey)
        return kInvalidHandle;
    if (key) {
        if (key->finalized && key->kind == ALG_RSA) rsa_free(&key->rsa);
        if (key->finalized && (key->kind == ALG_ECDSA || key->kind == ALG_ECDH)) ecc_free(&key->ecc);
        if (key->key) zeromem(key->key, key->key_len);
        free(key->key);
        memset(key, 0, sizeof(*key));
        free(key);
    }
    return kSuccess;
}

// Shared CBC/ECB/CTR path. When encrypting with BCRYPT_BLOCK_PADDING the
// input is padded with PKCS#7; decrypt strips and validates it afterwards.
i32 crypt_data(void* hKey, const u8* input, u32 input_len, u8* iv,
               u32 iv_len, u8* output, u32 output_len, u32* result,
               u32 flags, bool encrypt) {
    BcryptKey* key = (BcryptKey*)hKey;
    if (!key || key->kind != ALG_CIPHER || !result)
        return kInvalidHandle;
    const u32 block = (u32)cipher_descriptor[key->cipher_idx].block_length;
    const bool pad = (flags & kBlockPadding) != 0;

    u32 data_len = input_len;
    u32 padded_len = data_len;
    u8 pad_byte = 0;
    if (!input && data_len)
        return kInvalidParameter;
    u8 zero_iv[64] = {};
    u8* effective_iv = iv;
    u32 effective_iv_len = iv_len;
    if (key->mode != kModeEcb) {
        if (!iv) {
            if (iv_len != 0 || key->mode != kModeCbc)
                return kInvalidParameter;
            effective_iv = zero_iv;
            effective_iv_len = block;
        } else if (iv_len < block) {
            return kInvalidParameter;
        }
    }
    if (pad && encrypt) {
        pad_byte = (u8)(block - (data_len % block));
        if (data_len > UINT32_MAX - pad_byte)
            return kInvalidParameter;
        padded_len = data_len + pad_byte;
    } else if (data_len % block || (pad && !data_len)) {
        return kInvalidParameter;
    }

    *result = padded_len;
    if (!output)
        return kSuccess;
    const bool decrypt_padded = !encrypt && pad;
    if (!decrypt_padded && output_len < padded_len)
        return kBufferTooSmall;

    u8* work_out = output;
    u8* temp_out = nullptr;
    if (decrypt_padded) {
        temp_out = (u8*)malloc(padded_len);
        if (!temp_out)
            return kNotSupported;
        work_out = temp_out;
    }
    u8 next_iv[64] = {};
    unsigned long next_iv_len = effective_iv_len <= sizeof(next_iv) ? effective_iv_len : sizeof(next_iv);

    if (key->mode == kModeEcb) {
        symmetric_ECB ecb;
        if (ecb_start(key->cipher_idx, key->key, key->key_len, 0, &ecb) != CRYPT_OK) {
            if (temp_out) { zeromem(temp_out, padded_len); free(temp_out); }
            return kInvalidParameter;
        }
        for (u32 off = 0; off < padded_len; off += block) {
            u8 tmp[64];
            const u8* src = input ? input + off : nullptr;
            u8* dst = work_out + off;
            if (off + block > data_len && pad && encrypt) {
                if (data_len != off) memcpy(tmp, src, data_len - off);
                memset(tmp + (data_len - off), pad_byte, block - (data_len - off));
                src = tmp;
            }
            int rc = encrypt ? ecb_encrypt(src, dst, block, &ecb)
                             : ecb_decrypt(src, dst, block, &ecb);
            if (rc != CRYPT_OK) {
                ecb_done(&ecb);
                if (temp_out) { zeromem(temp_out, padded_len); free(temp_out); }
                return kInvalidParameter;
            }
        }
        ecb_done(&ecb);
    } else {
        u8 buf[65536];
        symmetric_CTR ctr;
        symmetric_CBC cbc;
        int rc = key->mode == kModeCtr
                     ? ctr_start(key->cipher_idx, effective_iv, key->key, key->key_len, 0,
                                 CTR_COUNTER_BIG_ENDIAN, &ctr)
                     : cbc_start(key->cipher_idx, effective_iv, key->key, key->key_len, 0, &cbc);
        if (rc != CRYPT_OK) {
            if (temp_out) { zeromem(temp_out, padded_len); free(temp_out); }
            return kInvalidParameter;
        }
        for (u32 off = 0; off < padded_len;) {
            u32 chunk = padded_len - off;
            if (chunk > sizeof(buf)) chunk = sizeof(buf);
            u32 copied = off < data_len ? data_len - off : 0;
            if (copied > chunk) copied = chunk;
            if (copied) memcpy(buf, input + off, copied);
            if (copied < chunk) memset(buf + copied, pad_byte, chunk - copied);
            if (key->mode == kModeCtr)
                rc = ctr_encrypt(buf, work_out + off, chunk, &ctr);
            else if (encrypt)
                rc = cbc_encrypt(buf, work_out + off, chunk, &cbc);
            else
                rc = cbc_decrypt(buf, work_out + off, chunk, &cbc);
            if (rc != CRYPT_OK) break;
            off += chunk;
        }
        if (key->mode == kModeCtr) {
            ctr_done(&ctr);
        } else {
            if (rc == CRYPT_OK && iv)
                rc = cbc_getiv(next_iv, &next_iv_len, &cbc);
            cbc_done(&cbc);
        }
        if (rc != CRYPT_OK) {
            if (temp_out) { zeromem(temp_out, padded_len); free(temp_out); }
            return kInvalidParameter;
        }
    }

    if (!encrypt) {
        data_len = padded_len;
        if (pad) {
            u8 last = work_out[padded_len - 1];
            if (last < 1 || last > block || last > data_len) {
                zeromem(temp_out, padded_len);
                free(temp_out);
                return kInvalidParameter;
            }
            for (u32 i = 0; i < last; ++i) {
                if (work_out[padded_len - 1 - i] != last) {
                    zeromem(temp_out, padded_len);
                    free(temp_out);
                    return kInvalidParameter;
                }
            }
            data_len -= last;
            *result = data_len;
            if (output_len < data_len) {
                zeromem(temp_out, padded_len);
                free(temp_out);
                return kBufferTooSmall;
            }
            if (data_len)
                memcpy(output, temp_out, data_len);
            zeromem(temp_out, padded_len);
            free(temp_out);
        }
    }
    if (iv && key->mode == kModeCbc)
        memcpy(iv, next_iv, next_iv_len);
    *result = encrypt ? padded_len : data_len;
    return kSuccess;
}

i32 rsa_crypt(BcryptKey* key, const u8* input, u32 input_len, void* padding_info,
              u8* output, u32 output_len, u32* result, u32 flags, bool encrypt);

i32 MEW4GAPI BCryptEncrypt(void* hKey, const u8* input, u32 input_len,
                           void* padding_info, u8* iv, u32 iv_len, u8* output,
                           u32 output_len, u32* result, u32 flags) {
    if (hKey && ((BcryptKey*)hKey)->kind == ALG_RSA) {
        if (iv || iv_len) return kInvalidParameter;
        return rsa_crypt((BcryptKey*)hKey, input, input_len, padding_info, output, output_len, result, flags, true);
    }
    return crypt_data(hKey, input, input_len, iv, iv_len, output, output_len,
                      result, flags, true);
}

i32 MEW4GAPI BCryptDecrypt(void* hKey, const u8* input, u32 input_len,
                           void* padding_info, u8* iv, u32 iv_len, u8* output,
                           u32 output_len, u32* result, u32 flags) {
    if (hKey && ((BcryptKey*)hKey)->kind == ALG_RSA) {
        if (iv || iv_len) return kInvalidParameter;
        return rsa_crypt((BcryptKey*)hKey, input, input_len, padding_info, output, output_len, result, flags, false);
    }
    return crypt_data(hKey, input, input_len, iv, iv_len, output, output_len,
                      result, flags, false);
}

struct EccBlob { u32 magic, size; };
struct RsaBlob { u32 magic, bits, exp, modulus, prime1, prime2; };
struct BcryptSecret { u32 len; u8 bytes[66]; };
struct BcryptBuffer { u32 len, type; const void* data; };
struct BcryptBufferDesc { u32 version, count; BcryptBuffer* buffers; };
struct RsaPadding { const u16* hash; u32 salt; };
struct OaepPadding { const u16* hash; const u8* label; u32 label_len; };

i32 rsa_crypt(BcryptKey* key, const u8* input, u32 input_len, void* padding_info,
              u8* output, u32 output_len, u32* result, u32 flags, bool encrypt) {
    if (!key->finalized || !input || !result || (!encrypt && key->rsa.type != PK_PRIVATE)) return kInvalidParameter;
    ltc_rsa_op_parameters params = {};
    if (flags == 2) {
        if (padding_info) return kInvalidParameter;
        params.padding = LTC_PKCS_1_V1_5;
        params.params.hash_idx = params.params.mgf1_hash_idx = -1;
    } else if (flags == 4 && padding_info) {
        OaepPadding* p = (OaepPadding*)padding_info;
        int idx = hash_index_for(p->hash);
        if (idx < 0) return kNotSupported;
        if (!p->label && p->label_len) return kInvalidParameter;
        params.padding = LTC_PKCS_1_OAEP;
        params.params.hash_idx = params.params.mgf1_hash_idx = idx;
        params.u.crypt.lparam = p->label; params.u.crypt.lparamlen = p->label_len;
    } else return kNotSupported;
    *result = key->bits / 8;
    if (!output) return kSuccess;
    u8 tmp[512]; unsigned long len = sizeof(tmp);
    prng_state state = {}; params.prng = &state; params.wprng = find_prng("sprng");
    int valid = 0;
    int rc = encrypt ? rsa_encrypt_key_v2(input, input_len, tmp, &len, &params, &key->rsa)
                     : rsa_decrypt_key_v2(input, input_len, tmp, &len, &params, &valid, &key->rsa);
    if (rc != CRYPT_OK || (!encrypt && !valid)) { zeromem(tmp, sizeof(tmp)); return kInvalidParameter; }
    *result = (u32)len;
    if (output_len < len) { zeromem(tmp, sizeof(tmp)); return kBufferTooSmall; }
    memcpy(output, tmp, len); zeromem(tmp, sizeof(tmp));
    return kSuccess;
}

u32 ecc_bytes(u32 bits) { return (bits + 7) / 8; }
const char* ecc_curve(u32 bits) {
    return bits == 256 ? "P-256" : bits == 384 ? "P-384" : "P-521";
}
u32 ecc_magic(u32 kind, u32 bits, bool priv) {
    u32 curve = bits == 256 ? 0 : bits == 384 ? 2 : 4;
    return (kind == ALG_ECDH ? 0x314b4345u : 0x31534345u) +
           ((curve + (priv ? 1 : 0)) << 24);
}

bool write_integer(void* n, u8* out, u32 size) {
    unsigned long len = ltc_mp.unsigned_size(n);
    if (len > size) return false;
    memset(out, 0, size);
    return ltc_mp.unsigned_write(n, out + size - len) == CRYPT_OK;
}

i32 MEW4GAPI BCryptGenerateKeyPair(void* hAlg, void** out, u32 bits, u32 flags) {
    BcryptAlg* alg = (BcryptAlg*)hAlg;
    if (!alg || !out || flags) return kInvalidParameter;
    if (alg->kind != ALG_RSA && alg->kind != ALG_ECDSA && alg->kind != ALG_ECDH)
        return kNotSupported;
    if ((alg->kind == ALG_RSA && (bits < 512 || bits > 4096 || bits % 64)) ||
        (alg->kind != ALG_RSA && bits != alg->bits)) return kInvalidParameter;
    BcryptKey* key = (BcryptKey*)calloc(1, sizeof(*key));
    if (!key) return kNotSupported;
    key->handle_type = kHandleKey;
    key->kind = alg->kind; key->bits = bits;
    *out = key;
    return kSuccess;
}

i32 MEW4GAPI BCryptFinalizeKeyPair(void* hKey, u32 flags) {
    BcryptKey* key = (BcryptKey*)hKey;
    if (!key || flags || key->finalized) return kInvalidParameter;
    int prng = find_prng("sprng");
    prng_state state = {};
    int rc;
    if (key->kind == ALG_RSA) {
        rc = rsa_make_key(&state, prng, key->bits / 8, 65537, &key->rsa);
    } else if (key->kind == ALG_ECDSA || key->kind == ALG_ECDH) {
        const ltc_ecc_curve* curve = nullptr;
        rc = ecc_find_curve(ecc_curve(key->bits), &curve);
        if (rc == CRYPT_OK) rc = ecc_make_key_ex(&state, prng, &key->ecc, curve);
    } else return kInvalidParameter;
    if (rc != CRYPT_OK) return kNotSupported;
    key->finalized = true;
    return kSuccess;
}

i32 rsa_padding(void* padding, u32 flags, ltc_rsa_op_parameters* params) {
    if (!padding || (flags != 2 && flags != 8)) return kInvalidParameter;
    RsaPadding* p = (RsaPadding*)padding;
    int idx = hash_index_for(p->hash);
    if (idx < 0) return kNotSupported;
    memset(params, 0, sizeof(*params));
    params->padding = flags == 2 ? LTC_PKCS_1_V1_5 : LTC_PKCS_1_PSS;
    params->params.hash_idx = params->params.mgf1_hash_idx = idx;
    params->params.saltlen = flags == 8 ? p->salt : 0;
    return kSuccess;
}

i32 MEW4GAPI BCryptSignHash(void* hKey, void* padding, const u8* hash, u32 hash_len,
                             u8* output, u32 output_len, u32* result, u32 flags) {
    BcryptKey* key = (BcryptKey*)hKey;
    if (!key || !key->finalized || !hash || !result) return kInvalidParameter;
    if (key->kind != ALG_RSA && key->kind != ALG_ECDSA) return kNotSupported;
    if ((key->kind == ALG_RSA && key->rsa.type != PK_PRIVATE) ||
        (key->kind == ALG_ECDSA && key->ecc.type != PK_PRIVATE)) return kInvalidParameter;
    if (key->kind == ALG_ECDSA && (flags || padding)) return kInvalidParameter;
    ltc_rsa_op_parameters params = {};
    if (key->kind == ALG_RSA) {
        i32 status = rsa_padding(padding, flags, &params);
        if (status) return status;
    }
    *result = key->kind == ALG_RSA ? key->bits / 8 : 2 * ecc_bytes(key->bits);
    if (!output) return kSuccess;
    if (output_len < *result) return kBufferTooSmall;
    unsigned long len = output_len;
    int rc;
    prng_state state = {};
    if (key->kind == ALG_RSA) {
        params.prng = &state; params.wprng = find_prng("sprng");
        rc = rsa_sign_hash_v2(hash, hash_len, output, &len, &params, &key->rsa);
    } else {
        ltc_ecc_sig_opts opts = {};
        opts.type = LTC_ECCSIG_RFC7518; opts.prng = &state; opts.wprng = find_prng("sprng");
        rc = ecc_sign_hash_v2(hash, hash_len, output, &len, &opts, &key->ecc);
    }
    if (rc != CRYPT_OK) return kInvalidParameter;
    *result = (u32)len;
    return kSuccess;
}

i32 MEW4GAPI BCryptVerifySignature(void* hKey, void* padding, const u8* hash, u32 hash_len,
                                   const u8* signature, u32 signature_len, u32 flags) {
    BcryptKey* key = (BcryptKey*)hKey;
    if (!key || !key->finalized || !hash || !signature) return kInvalidParameter;
    int valid = 0, rc;
    if (key->kind == ALG_RSA) {
        ltc_rsa_op_parameters params = {};
        i32 status = rsa_padding(padding, flags, &params);
        if (status) return status;
        rc = rsa_verify_hash_v2(signature, signature_len, hash, hash_len, &params, &valid, &key->rsa);
    } else if (key->kind == ALG_ECDSA) {
        if (flags || padding) return kInvalidParameter;
        ltc_ecc_sig_opts opts = {}; opts.type = LTC_ECCSIG_RFC7518;
        rc = ecc_verify_hash_v2(signature, signature_len, hash, hash_len, &opts, &valid, &key->ecc);
    } else return kNotSupported;
    return rc == CRYPT_OK && valid ? kSuccess : kInvalidSignature;
}

i32 MEW4GAPI BCryptExportKey(void* hKey, void* encrypt_key, const u16* type, u8* out,
                             u32 out_len, u32* result, u32 flags) {
    BcryptKey* key = (BcryptKey*)hKey;
    if (!key || !key->finalized || !type || !result || encrypt_key || flags) return kInvalidParameter;
    bool pub = wide_eq_ascii(type, "PUBLICBLOB") || wide_eq_ascii(type, "ECCPUBLICBLOB") || wide_eq_ascii(type, "RSAPUBLICBLOB");
    bool priv = wide_eq_ascii(type, "PRIVATEBLOB") || wide_eq_ascii(type, "ECCPRIVATEBLOB") || wide_eq_ascii(type, "RSAPRIVATEBLOB");
    bool full = wide_eq_ascii(type, "RSAFULLPRIVATEBLOB");
    if (!pub && !priv && !full) return kNotSupported;
    if ((key->kind == ALG_RSA && (wide_eq_ascii(type, "ECCPUBLICBLOB") || wide_eq_ascii(type, "ECCPRIVATEBLOB"))) ||
        (key->kind != ALG_RSA && (full || wide_eq_ascii(type, "RSAPUBLICBLOB") || wide_eq_ascii(type, "RSAPRIVATEBLOB")))) return kNotSupported;
    if (key->kind == ALG_RSA) {
        rsa_key* r = &key->rsa;
        if ((priv || full) && r->type != PK_PRIVATE) return kInvalidParameter;
        u32 e = (u32)ltc_mp.unsigned_size(r->e), n = key->bits / 8;
        u32 p = pub ? 0 : (u32)ltc_mp.unsigned_size(r->p);
        u32 q = pub ? 0 : (u32)ltc_mp.unsigned_size(r->q);
        *result = sizeof(RsaBlob) + e + n + p + q + (full ? p + q + p + n : 0);
        if (!out) return kSuccess;
        if (out_len < *result) return kBufferTooSmall;
        RsaBlob h = {pub ? 0x31415352u : full ? 0x33415352u : 0x32415352u, key->bits, e, n, p, q};
        memcpy(out, &h, sizeof(h)); u8* cur = out + sizeof(h);
        if (!write_integer(r->e, cur, e)) return kInvalidParameter;
        cur += e;
        if (!write_integer(r->N, cur, n)) return kInvalidParameter;
        cur += n;
        if (!pub) {
            if (!write_integer(r->p, cur, p)) return kInvalidParameter;
            cur += p;
            if (!write_integer(r->q, cur, q)) return kInvalidParameter;
            cur += q;
            if (full) {
                if (!write_integer(r->dP, cur, p)) return kInvalidParameter;
                cur += p;
                if (!write_integer(r->dQ, cur, q)) return kInvalidParameter;
                cur += q;
                if (!write_integer(r->qP, cur, p)) return kInvalidParameter;
                cur += p;
                if (!write_integer(r->d, cur, n)) return kInvalidParameter;
            }
        }
        return kSuccess;
    }
    if (key->kind != ALG_ECDSA && key->kind != ALG_ECDH) return kNotSupported;
    if (priv && key->ecc.type != PK_PRIVATE) return kInvalidParameter;
    u32 n = ecc_bytes(key->bits);
    *result = sizeof(EccBlob) + n * (priv ? 3 : 2);
    if (!out) return kSuccess;
    if (out_len < *result) return kBufferTooSmall;
    EccBlob h = {ecc_magic(key->kind, key->bits, priv), n};
    memcpy(out, &h, sizeof(h));
    u8 point[133]; unsigned long len = sizeof(point);
    if (ecc_get_key(point, &len, PK_PUBLIC, &key->ecc) != CRYPT_OK || len != 1 + 2 * n) return kInvalidParameter;
    memcpy(out + sizeof(h), point + 1, 2 * n);
    if (priv) {
        len = n;
        if (ecc_get_key(out + sizeof(h) + 2 * n, &len, PK_PRIVATE, &key->ecc) != CRYPT_OK) return kInvalidParameter;
    }
    return kSuccess;
}

i32 MEW4GAPI BCryptImportKeyPair(void* hAlg, void* import_key, const u16* type, void** out,
                                 const u8* input, u32 input_len, u32 flags) {
    BcryptAlg* alg = (BcryptAlg*)hAlg;
    if (!alg || !type || !out || !input || import_key || flags) return kInvalidParameter;
    bool pub = wide_eq_ascii(type, "PUBLICBLOB") || wide_eq_ascii(type, "ECCPUBLICBLOB") || wide_eq_ascii(type, "RSAPUBLICBLOB");
    bool priv = wide_eq_ascii(type, "PRIVATEBLOB") || wide_eq_ascii(type, "ECCPRIVATEBLOB") || wide_eq_ascii(type, "RSAPRIVATEBLOB");
    bool full = wide_eq_ascii(type, "RSAFULLPRIVATEBLOB");
    if (!pub && !priv && !full) return kNotSupported;
    if (alg->kind != ALG_RSA && alg->kind != ALG_ECDSA && alg->kind != ALG_ECDH) return kNotSupported;
    if ((alg->kind == ALG_RSA && (wide_eq_ascii(type, "ECCPUBLICBLOB") || wide_eq_ascii(type, "ECCPRIVATEBLOB"))) ||
        (alg->kind != ALG_RSA && (full || wide_eq_ascii(type, "RSAPUBLICBLOB") || wide_eq_ascii(type, "RSAPRIVATEBLOB")))) return kNotSupported;
    BcryptKey* key = (BcryptKey*)calloc(1, sizeof(*key));
    if (!key) return kNotSupported;
    key->handle_type = kHandleKey;
    key->kind = alg->kind;
    int rc = CRYPT_ERROR;
    if (alg->kind == ALG_RSA) {
        RsaBlob h = {};
        if (input_len < sizeof(h)) goto fail;
        memcpy(&h, input, sizeof(h));
        if (h.magic != (pub ? 0x31415352u : full ? 0x33415352u : 0x32415352u) ||
            h.bits < 512 || h.bits > 4096 || h.bits % 64 || h.modulus != h.bits / 8 ||
            !h.exp || h.exp > 8 || (pub && (h.prime1 || h.prime2)) ||
            (!pub && (!h.prime1 || !h.prime2 || h.prime1 > h.modulus || h.prime2 > h.modulus))) goto fail;
        u64 need = sizeof(h) + (u64)h.exp + h.modulus + h.prime1 + h.prime2 +
                   (full ? (u64)h.prime1 * 2 + h.prime2 + h.modulus : 0);
        if (need != input_len) goto fail;
        const u8* e = input + sizeof(h); const u8* n = e + h.exp;
        const u8* p = n + h.modulus; const u8* q = p + h.prime1;
        rc = rsa_set_key(n, h.modulus, e, h.exp, nullptr, 0, &key->rsa);
        if (rc != CRYPT_OK) goto fail;
        key->finalized = true; key->bits = h.bits;
        rsa_key* r = &key->rsa;
        if (ltc_mp.count_bits(r->N) != (int)h.bits || ltc_mp.compare_d(r->e, 3) == LTC_MP_LT || !(e[h.exp - 1] & 1)) goto fail;
        if (!pub) {
            void *a = nullptr, *b = nullptr, *t = nullptr;
            if (ltc_mp.init(&a) != CRYPT_OK) goto fail;
            if (ltc_mp.init(&b) != CRYPT_OK) { ltc_mp.deinit(a); goto fail; }
            if (ltc_mp.init(&t) != CRYPT_OK) { ltc_mp.deinit(a); ltc_mp.deinit(b); goto fail; }
            rc = ltc_mp.unsigned_read(r->p, p, h.prime1);
            if (rc == CRYPT_OK) rc = ltc_mp.unsigned_read(r->q, q, h.prime2);
            if (rc == CRYPT_OK && (ltc_mp.compare_d(r->p, 3) == LTC_MP_LT ||
                                   ltc_mp.compare_d(r->q, 3) == LTC_MP_LT ||
                                   !(p[h.prime1 - 1] & 1) || !(q[h.prime2 - 1] & 1))) rc = CRYPT_INVALID_PACKET;
            int prime = 0;
            if (rc == CRYPT_OK) rc = ltc_mp.isprime(r->p, 40, &prime);
            if (rc == CRYPT_OK && !prime) rc = CRYPT_INVALID_PACKET;
            if (rc == CRYPT_OK) rc = ltc_mp.isprime(r->q, 40, &prime);
            if (rc == CRYPT_OK && !prime) rc = CRYPT_INVALID_PACKET;
            if (rc == CRYPT_OK) rc = ltc_mp.mul(r->p, r->q, t);
            if (rc == CRYPT_OK && ltc_mp.compare(t, r->N) != LTC_MP_EQ) rc = CRYPT_INVALID_PACKET;
            if (rc == CRYPT_OK) rc = ltc_mp.subi(r->p, 1, a);
            if (rc == CRYPT_OK) rc = ltc_mp.subi(r->q, 1, b);
            if (rc == CRYPT_OK) rc = ltc_mp.lcm(a, b, t);
            if (rc == CRYPT_OK) rc = ltc_mp.invmod(r->e, t, r->d);
            if (rc == CRYPT_OK) rc = ltc_mp.mpdiv(r->d, a, nullptr, r->dP);
            if (rc == CRYPT_OK) rc = ltc_mp.mpdiv(r->d, b, nullptr, r->dQ);
            if (rc == CRYPT_OK) rc = ltc_mp.invmod(r->q, r->p, r->qP);
            if (rc == CRYPT_OK && full) {
                const u8* d = q + h.prime2 + h.prime1 + h.prime2 + h.prime1;
                rc = ltc_mp.unsigned_read(a, d, h.modulus);
                if (rc == CRYPT_OK) rc = ltc_mp.mulmod(a, r->e, t, b);
                if (rc == CRYPT_OK && ltc_mp.compare_d(b, 1) != LTC_MP_EQ) rc = CRYPT_INVALID_PACKET;
                if (rc == CRYPT_OK) rc = ltc_mp.copy(a, r->d);
            }
            ltc_mp.deinit(a); ltc_mp.deinit(b); ltc_mp.deinit(t);
            if (rc != CRYPT_OK) goto fail;
            r->type = PK_PRIVATE;
            if (full) {
                const u8* dP = q + h.prime2; const u8* dQ = dP + h.prime1;
                const u8* qP = dQ + h.prime2;
                u8 tmp[512];
                if (!write_integer(r->dP, tmp, h.prime1) || memcmp(tmp, dP, h.prime1) ||
                    !write_integer(r->dQ, tmp, h.prime2) || memcmp(tmp, dQ, h.prime2) ||
                    !write_integer(r->qP, tmp, h.prime1) || memcmp(tmp, qP, h.prime1)) goto fail;
            }
        }
    } else {
        u32 n = ecc_bytes(alg->bits); EccBlob h = {};
        if (input_len != sizeof(h) + n * (priv ? 3 : 2)) goto fail;
        memcpy(&h, input, sizeof(h));
        if (h.magic != ecc_magic(alg->kind, alg->bits, priv) || h.size != n) goto fail;
        const ltc_ecc_curve* curve = nullptr;
        if (ecc_find_curve(ecc_curve(alg->bits), &curve) != CRYPT_OK || ecc_set_curve(curve, &key->ecc) != CRYPT_OK) goto fail;
        u8 point[133]; point[0] = 4; memcpy(point + 1, input + sizeof(h), 2 * n);
        rc = ecc_set_key(priv ? input + sizeof(h) + 2 * n : point, priv ? n : 1 + 2 * n,
                         priv ? PK_PRIVATE : PK_PUBLIC, &key->ecc);
        if (rc != CRYPT_OK) goto fail; // ecc_set_key frees the curve on error.
        key->finalized = true; key->bits = alg->bits;
        if (priv) {
            u8 actual[133]; unsigned long len = sizeof(actual);
            if (ecc_get_key(actual, &len, PK_PUBLIC, &key->ecc) != CRYPT_OK || len != 1 + 2 * n || memcmp(actual, point, len)) goto fail;
        }
    }
    *out = key;
    return kSuccess;
fail:
    BCryptDestroyKey(key);
    return kInvalidParameter;
}

i32 MEW4GAPI BCryptSecretAgreement(void* private_handle, void* public_handle, void** out, u32 flags) {
    BcryptKey* priv = (BcryptKey*)private_handle; BcryptKey* pub = (BcryptKey*)public_handle;
    if (!priv || !pub || !out || flags || !priv->finalized || !pub->finalized ||
        priv->kind != ALG_ECDH || pub->kind != ALG_ECDH || priv->bits != pub->bits || priv->ecc.type != PK_PRIVATE)
        return kInvalidParameter;
    BcryptSecret* secret = (BcryptSecret*)calloc(1, sizeof(*secret));
    if (!secret) return kNotSupported;
    unsigned long len = sizeof(secret->bytes);
    if (ecc_shared_secret(&priv->ecc, &pub->ecc, secret->bytes, &len) != CRYPT_OK) { free(secret); return kInvalidParameter; }
    secret->len = (u32)len; *out = secret;
    return kSuccess;
}

i32 MEW4GAPI BCryptDeriveKey(void* handle, const u16* kdf, BcryptBufferDesc* params,
                             u8* output, u32 output_len, u32* result, u32 flags) {
    BcryptSecret* secret = (BcryptSecret*)handle;
    if (!secret || !kdf || !result || flags) return kInvalidParameter;
    u8 derived[64]; u32 len;
    if (wide_eq_ascii(kdf, "TRUNCATE")) {
        if (params) return kInvalidParameter;
        len = secret->len;
        *result = output ? (output_len < len ? output_len : len) : len;
        for (u32 i = 0; output && i < *result; ++i) output[i] = secret->bytes[len - 1 - i];
        return kSuccess;
    }
    if (!wide_eq_ascii(kdf, "HASH")) return kNotSupported;
    int idx = find_hash("sha1");
    if (params) {
        if (params->version || (params->count && !params->buffers)) return kInvalidParameter;
        for (u32 i = 0; i < params->count; ++i) {
            const BcryptBuffer& b = params->buffers[i];
            if (b.len && !b.data) return kInvalidParameter;
            if (b.type == 0) {
                if (!b.data || b.len < 2 || (b.len & 1) || ((const u16*)b.data)[b.len / 2 - 1]) return kInvalidParameter;
                idx = hash_index_for((const u16*)b.data);
                if (idx < 0) return kNotSupported;
            } else if (b.type != 1 && b.type != 2) return kNotSupported;
        }
    }
    hash_state hash;
    if (idx < 0 || hash_descriptor[idx].init(&hash) != CRYPT_OK) return kNotSupported;
    for (u32 i = 0; params && i < params->count; ++i)
        if (params->buffers[i].type == 1 && params->buffers[i].len)
            hash_descriptor[idx].process(&hash, (const u8*)params->buffers[i].data, params->buffers[i].len);
    hash_descriptor[idx].process(&hash, secret->bytes, secret->len);
    for (u32 i = 0; params && i < params->count; ++i)
        if (params->buffers[i].type == 2 && params->buffers[i].len)
            hash_descriptor[idx].process(&hash, (const u8*)params->buffers[i].data, params->buffers[i].len);
    hash_descriptor[idx].done(&hash, derived); len = (u32)hash_descriptor[idx].hashsize;
    *result = output ? (output_len < len ? output_len : len) : len;
    if (output) memcpy(output, derived, *result);
    zeromem(derived, sizeof(derived));
    return kSuccess;
}

i32 MEW4GAPI BCryptDestroySecret(void* handle) {
    if (!handle)
        return kInvalidHandle;
    zeromem(handle, sizeof(BcryptSecret));
    free(handle);
    return kSuccess;
}

} // namespace

static const ModuleExport g_bcrypt_exports[] = {
    {"BCryptOpenAlgorithmProvider", 0, (void*)&BCryptOpenAlgorithmProvider, nullptr},
    {"BCryptCloseAlgorithmProvider", 0, (void*)&BCryptCloseAlgorithmProvider, nullptr},
    {"BCryptGetProperty", 0, (void*)&BCryptGetProperty, nullptr},
    {"BCryptSetProperty", 0, (void*)&BCryptSetProperty, nullptr},
    {"BCryptCreateHash", 0, (void*)&BCryptCreateHash, nullptr},
    {"BCryptDuplicateHash", 0, (void*)&BCryptDuplicateHash, nullptr},
    {"BCryptHashData", 0, (void*)&BCryptHashData, nullptr},
    {"BCryptFinishHash", 0, (void*)&BCryptFinishHash, nullptr},
    {"BCryptDestroyHash", 0, (void*)&BCryptDestroyHash, nullptr},
    {"BCryptGenRandom", 0, (void*)&BCryptGenRandom, nullptr},
    {"BCryptGenerateSymmetricKey", 0, (void*)&BCryptGenerateSymmetricKey, nullptr},
    {"BCryptEncrypt", 0, (void*)&BCryptEncrypt, nullptr},
    {"BCryptDecrypt", 0, (void*)&BCryptDecrypt, nullptr},
    {"BCryptDestroyKey", 0, (void*)&BCryptDestroyKey, nullptr},
    {"BCryptSignHash", 0, (void*)&BCryptSignHash, nullptr},
    {"BCryptVerifySignature", 0, (void*)&BCryptVerifySignature, nullptr},
    {"BCryptGenerateKeyPair", 0, (void*)&BCryptGenerateKeyPair, nullptr},
    {"BCryptFinalizeKeyPair", 0, (void*)&BCryptFinalizeKeyPair, nullptr},
    {"BCryptExportKey", 0, (void*)&BCryptExportKey, nullptr},
    {"BCryptImportKeyPair", 0, (void*)&BCryptImportKeyPair, nullptr},
    {"BCryptSecretAgreement", 0, (void*)&BCryptSecretAgreement, nullptr},
    {"BCryptDeriveKey", 0, (void*)&BCryptDeriveKey, nullptr},
    {"BCryptDestroySecret", 0, (void*)&BCryptDestroySecret, nullptr},
};

void bcrypt_init(void) {
    ltc_mp = ltm_desc;
    register_prng(&sprng_desc);
    register_all_hashes();
    register_all_ciphers();
    module_register_builtin("bcrypt.dll", g_bcrypt_exports,
                            (u32)ARRAY_SIZE(g_bcrypt_exports), 0, nullptr);
}
