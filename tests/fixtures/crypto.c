#include <windows.h>
#include <wincrypt.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static int same(const BYTE* a, const BYTE* b, DWORD n) {
    for (DWORD i = 0; i < n; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

void entry(void) {
    HCRYPTPROV prov = 0;
    if (!CryptAcquireContextA(&prov, 0, 0, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT)) {
        out("crypto acquire failed\n");
        ExitProcess(1);
    }

    HCRYPTHASH unsupported = 0;
    if (CryptCreateHash(prov, 0xdeadbeef, 0, 0, &unsupported)) {
        out("crypto unknown hash accepted\n"); ExitProcess(11);
    }
    HCRYPTHASH hash = 0;
    if (!CryptCreateHash(prov, CALG_SHA_256, 0, 0, &hash)) {
        out("crypto hash create failed\n");
        ExitProcess(2);
    }
    const char* abc = "abc";
    if (!CryptHashData(hash, (const BYTE*)abc, 3, 0)) {
        out("crypto hash data failed\n");
        ExitProcess(3);
    }
    BYTE tiny[4] = {};
    DWORD tiny_len = sizeof(tiny);
    SetLastError(0);
    if (CryptGetHashParam(hash, HP_HASHVAL, tiny, &tiny_len, 0) ||
        GetLastError() != ERROR_MORE_DATA || tiny_len != 32) {
        out("crypto hash buffer error failed\n");
        ExitProcess(60);
    }
    DWORD query_len = 0;
    if (!CryptGetHashParam(hash, HP_HASHVAL, 0, &query_len, 0) || query_len != 32) {
        out("crypto hash size query failed\n");
        ExitProcess(61);
    }
    BYTE digest[32];
    DWORD digest_len = sizeof(digest);
    if (!CryptGetHashParam(hash, HP_HASHVAL, digest, &digest_len, 0)) {
        out("crypto hash value failed\n");
        ExitProcess(4);
    }
    const BYTE expected[32] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
        0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
        0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad,
    };
    if (digest_len != 32 || !same(digest, expected, 32)) {
        out("crypto sha256 mismatch\n");
        ExitProcess(5);
    }

    typedef BOOL (WINAPI *BinaryToStringA)(const BYTE*, DWORD, DWORD, LPSTR, LPDWORD);
    HMODULE adv = LoadLibraryA("advapi32.dll");
    BinaryToStringA b2s = adv ? (BinaryToStringA)GetProcAddress(adv, "CryptBinaryToStringA") : 0;
    char hex[80];
    DWORD hex_len = sizeof(hex);
    if (!b2s || !b2s(digest, 32, CRYPT_STRING_HEX, hex, &hex_len) ||
        hex[0] != 'B' || hex[1] != 'A' || hex[2] != '7' || hex[3] != '8') {
        out("crypto hex failed\n");
        ExitProcess(6);
    }

    BYTE random_bytes[16];
    memset(random_bytes, 0, sizeof(random_bytes));
    if (!CryptGenRandom(prov, sizeof(random_bytes), random_bytes)) {
        out("crypto random failed\n");
        ExitProcess(7);
    }
    int nonzero = 0;
    for (DWORD i = 0; i < sizeof(random_bytes); i++)
        nonzero |= random_bytes[i] != 0;
    if (!nonzero) {
        out("crypto random zero\n");
        ExitProcess(8);
    }

    HCRYPTKEY key1 = 0, key2 = 0;
    if (!CryptDeriveKey(prov, CALG_RC4, hash, 0, &key1) ||
        !CryptDeriveKey(prov, CALG_RC4, hash, 0, &key2)) {
        out("crypto derive failed\n");
        ExitProcess(9);
    }
    BYTE guard[2] = {0x12, 0x34};
    DWORD oversized = 2;
    if (CryptEncrypt(key1, 0, TRUE, 0, guard, &oversized, 1) ||
        guard[0] != 0x12 || guard[1] != 0x34 ||
        CryptDecrypt(key1, 0, TRUE, 0, guard, 0)) {
        out("crypto buffer validation failed\n"); ExitProcess(12);
    }
    BYTE plain[16] = "RC4 roundtrip!!";
    BYTE work[16];
    memcpy(work, plain, sizeof(work));
    DWORD len = 16;
    if (!CryptEncrypt(key1, 0, TRUE, 0, work, &len, sizeof(work)) ||
        !CryptDecrypt(key2, 0, TRUE, 0, work, &len) ||
        len != 16 || !same(work, plain, 16)) {
        out("crypto rc4 failed\n");
        ExitProcess(10);
    }

    memcpy(work, plain, sizeof(work));
    len = sizeof(work);
    if (!CryptEncrypt(key1, 0, TRUE, 0, work, &len, sizeof(work)) ||
        !CryptDecrypt(key1, 0, TRUE, 0, work, &len) || !same(work, plain, sizeof(work))) {
        out("crypto rc4 final reset failed\n"); ExitProcess(14);
    }

    HMODULE bcrypt = LoadLibraryA("bcrypt.dll");
    typedef LONG (WINAPI *OpenAlg)(void**, const WCHAR*, const WCHAR*, DWORD);
    typedef LONG (WINAPI *GenKey)(void*, void**, BYTE*, DWORD, const BYTE*, DWORD, DWORD);
    typedef LONG (WINAPI *Cipher)(void*, const BYTE*, DWORD, void*, BYTE*, DWORD, BYTE*, DWORD, DWORD*, DWORD);
    typedef LONG (WINAPI *Destroy)(void*);
    typedef LONG (WINAPI *CloseAlg)(void*, DWORD);
    typedef LONG (WINAPI *GetProperty)(void*, const WCHAR*, BYTE*, DWORD, DWORD*, DWORD);
    typedef LONG (WINAPI *SetProperty)(void*, const WCHAR*, const BYTE*, DWORD, DWORD);
    OpenAlg open_alg = bcrypt ? (OpenAlg)GetProcAddress(bcrypt, "BCryptOpenAlgorithmProvider") : 0;
    GenKey gen_key = bcrypt ? (GenKey)GetProcAddress(bcrypt, "BCryptGenerateSymmetricKey") : 0;
    Cipher encrypt = bcrypt ? (Cipher)GetProcAddress(bcrypt, "BCryptEncrypt") : 0;
    Cipher decrypt = bcrypt ? (Cipher)GetProcAddress(bcrypt, "BCryptDecrypt") : 0;
    Destroy destroy_key = bcrypt ? (Destroy)GetProcAddress(bcrypt, "BCryptDestroyKey") : 0;
    CloseAlg close_alg = bcrypt ? (CloseAlg)GetProcAddress(bcrypt, "BCryptCloseAlgorithmProvider") : 0;
    GetProperty get_property = bcrypt ? (GetProperty)GetProcAddress(bcrypt, "BCryptGetProperty") : 0;
    SetProperty set_property = bcrypt ? (SetProperty)GetProcAddress(bcrypt, "BCryptSetProperty") : 0;
    typedef LONG (WINAPI *GenRandom)(void*, BYTE*, ULONG, ULONG);
    GenRandom gen_random = bcrypt ? (GenRandom)GetProcAddress(bcrypt, "BCryptGenRandom") : 0;
    typedef LONG (WINAPI *CreateHash)(void*, void**, BYTE*, DWORD, BYTE*, DWORD, DWORD);
    typedef LONG (WINAPI *DuplicateHash)(void*, void**, BYTE*, DWORD, DWORD);
    typedef LONG (WINAPI *HashData)(void*, const BYTE*, DWORD, DWORD);
    typedef LONG (WINAPI *FinishHash)(void*, BYTE*, DWORD, DWORD);
    CreateHash create_hash = bcrypt ? (CreateHash)GetProcAddress(bcrypt, "BCryptCreateHash") : 0;
    DuplicateHash duplicate_hash = bcrypt ? (DuplicateHash)GetProcAddress(bcrypt, "BCryptDuplicateHash") : 0;
    HashData hash_data = bcrypt ? (HashData)GetProcAddress(bcrypt, "BCryptHashData") : 0;
    FinishHash finish_hash = bcrypt ? (FinishHash)GetProcAddress(bcrypt, "BCryptFinishHash") : 0;
    Destroy destroy_hash = bcrypt ? (Destroy)GetProcAddress(bcrypt, "BCryptDestroyHash") : 0;
    {
        static const BYTE hmac_expected[32] = {
            0x9c,0x19,0x6e,0x32,0xdc,0x01,0x75,0xf8,0x6f,0x4b,0x1c,0xb8,0x92,0x89,0xd6,0x61,
            0x9d,0xe6,0xbe,0xe6,0x99,0xe4,0xc3,0x78,0xe6,0x83,0x09,0xed,0x97,0xa1,0xa6,0xab};
        if (!open_alg || !close_alg || !create_hash || !duplicate_hash || !hash_data || !finish_hash || !destroy_hash) {
            out("crypto bcrypt hash exports missing\n"); ExitProcess(31);
        }
        /* Destroying a NULL handle is an invalid-handle error, not success. */
        if (destroy_hash(0) != (LONG)0xc0000008 || close_alg(0, 0) != (LONG)0xc0000008) {
            out("crypto bcrypt null destroy failed\n"); ExitProcess(37);
        }
        {
            BYTE rnd[16] = {0};
            if (!gen_random || gen_random(0, rnd, sizeof(rnd), 2) || !rnd[0] ||
                gen_random(0, rnd, sizeof(rnd), 0) != (LONG)0xc000000d ||
                gen_random(0, 0, 4, 2) != (LONG)0xc000000d) {
                out("crypto bcrypt random flags failed\n"); ExitProcess(38);
            }
        }
        for (int hmac = 0; hmac < 2; ++hmac) {
            void *hash_alg = 0, *bcrypt_hash = 0;
            BYTE value[33];
            memset(value, 0xa5, sizeof(value));
            if (open_alg(&hash_alg, L"SHA256", 0, hmac ? 8 : 0) ||
                create_hash(hash_alg, &bcrypt_hash, 0, 0, hmac ? (BYTE*)"key" : 0, hmac ? 3 : 0, 0) ||
                hash_data(bcrypt_hash, (const BYTE*)"abc", 3, 0) ||
                finish_hash(bcrypt_hash, value, 31, 0) != (LONG)0xc000000d ||
                finish_hash(bcrypt_hash, value, 33, 0) != (LONG)0xc000000d ||
                value[0] != 0xa5 || value[32] != 0xa5 ||
                finish_hash(bcrypt_hash, value, 32, 0) ||
                !same(value, hmac ? hmac_expected : expected, 32) || value[32] != 0xa5) {
                out("crypto bcrypt hash output size failed\n"); ExitProcess(32);
            }
            destroy_hash(bcrypt_hash);
            bcrypt_hash = 0;

            /* BCRYPT_HASH_REUSABLE_FLAG: Finish resets the hash in place. */
            {
                BYTE first[32], second[32];
                if (create_hash(hash_alg, &bcrypt_hash, 0, 0,
                                hmac ? (BYTE*)"key" : 0, hmac ? 3 : 0, 4) ||
                    hash_data(bcrypt_hash, (const BYTE*)"abc", 3, 0) ||
                    finish_hash(bcrypt_hash, first, sizeof(first), 0) ||
                    !same(first, hmac ? hmac_expected : expected, 32) ||
                    hash_data(bcrypt_hash, (const BYTE*)"abc", 3, 0) ||
                    finish_hash(bcrypt_hash, second, sizeof(second), 0) ||
                    !same(second, first, sizeof(first)) || destroy_hash(bcrypt_hash)) {
                    out("crypto bcrypt reusable hash failed\n"); ExitProcess(38);
                }
                bcrypt_hash = 0;
            }

            void *copy = 0, *reference = 0, *auto_copy = 0;
            BYTE object[512], copy_value[32], reference_value[32];
            if (create_hash(hash_alg, &bcrypt_hash, 0, 0, hmac ? (BYTE*)"key" : 0, hmac ? 3 : 0, 0) ||
                hash_data(bcrypt_hash, (const BYTE*)"ab", 2, 0) ||
                duplicate_hash(bcrypt_hash, &copy, object, sizeof(object) - 1, 0) != (LONG)0xc0000023 || copy ||
                duplicate_hash(bcrypt_hash, &copy, object, sizeof(object), 0) ||
                duplicate_hash(bcrypt_hash, &auto_copy, 0, 0, 0) ||
                hash_data(auto_copy, (const BYTE*)"c", 1, 0) ||
                finish_hash(auto_copy, reference_value, sizeof(reference_value), 0) ||
                !same(reference_value, hmac ? hmac_expected : expected, 32) ||
                destroy_hash(auto_copy) ||
                hash_data(bcrypt_hash, (const BYTE*)"c", 1, 0) ||
                finish_hash(bcrypt_hash, value, 32, 0) || !same(value, hmac ? hmac_expected : expected, 32) ||
                destroy_hash(bcrypt_hash) ||
                hash_data(copy, (const BYTE*)"d", 1, 0) ||
                finish_hash(copy, copy_value, sizeof(copy_value), 0) ||
                create_hash(hash_alg, &reference, 0, 0, hmac ? (BYTE*)"key" : 0, hmac ? 3 : 0, 0) ||
                hash_data(reference, (const BYTE*)"abd", 3, 0) ||
                finish_hash(reference, reference_value, sizeof(reference_value), 0) ||
                !same(copy_value, reference_value, sizeof(copy_value)) || same(copy_value, value, sizeof(copy_value))) {
                out("crypto bcrypt duplicate hash failed\n"); ExitProcess(36);
            }
            destroy_hash(copy);
            destroy_hash(reference);
            close_alg(hash_alg, 0);
        }
    }
    void *alg = 0, *aes = 0;
    BYTE secret[16] = {0}, iv[16] = {0}, ciphertext[32], decoded[32];
    DWORD encrypted_len = 0, decoded_len = 0;
    if (!open_alg || !gen_key || !encrypt || !decrypt || !destroy_key || !close_alg ||
        open_alg(&alg, L"AES", 0, 0) || gen_key(alg, &aes, 0, 0, secret, sizeof(secret), 0) ||
        encrypt(aes, (const BYTE*)"abc", 3, 0, iv, sizeof(iv), ciphertext, sizeof(ciphertext), &encrypted_len, 1) ||
        encrypted_len != 16 || !same(iv, ciphertext, 16)) {
        out("crypto bcrypt aes encryption failed\n"); ExitProcess(13);
    }
    memset(iv, 0, sizeof(iv));
    if (decrypt(aes, ciphertext, encrypted_len, 0, iv, sizeof(iv), decoded, sizeof(decoded), &decoded_len, 1) ||
        decoded_len != 3 || !same(decoded, (const BYTE*)"abc", 3) || !same(iv, ciphertext, 16)) {
        out("crypto bcrypt aes failed\n"); ExitProcess(13);
    }
    {
        static BYTE plain_large[65552], encrypted_large[65552], chunks[65552];
        BYTE iv_single[16] = {0}, iv_chunks[16] = {0};
        DWORD n = 0;
        for (DWORD i = 0; i < sizeof(plain_large); ++i) plain_large[i] = (BYTE)i;
        if (encrypt(aes, plain_large, sizeof(plain_large), 0, iv_single, sizeof(iv_single),
                    encrypted_large, sizeof(encrypted_large), &n, 0) || n != sizeof(plain_large) ||
            encrypt(aes, plain_large, 65536, 0, iv_chunks, sizeof(iv_chunks), chunks, sizeof(chunks), &n, 0) || n != 65536 ||
            encrypt(aes, plain_large + 65536, 16, 0, iv_chunks, sizeof(iv_chunks), chunks + 65536, 16, &n, 0) || n != 16 ||
            !same(encrypted_large, chunks, sizeof(chunks)) || !same(iv_single, iv_chunks, 16)) {
            out("crypto bcrypt aes chunked encryption failed\n"); ExitProcess(33);
        }
        memset(iv_chunks, 0, sizeof(iv_chunks));
        if (decrypt(aes, chunks, 65536, 0, iv_chunks, sizeof(iv_chunks), chunks, 65536, &n, 0) || n != 65536 ||
            decrypt(aes, chunks + 65536, 16, 0, iv_chunks, sizeof(iv_chunks), chunks + 65536, 16, &n, 0) || n != 16 ||
            !same(chunks, plain_large, sizeof(chunks)) || !same(iv_single, iv_chunks, 16)) {
            out("crypto bcrypt aes chunked decryption failed\n"); ExitProcess(34);
        }
        memset(iv_single, 0, sizeof(iv_single));
        if (decrypt(aes, encrypted_large, sizeof(encrypted_large), 0, iv_single, sizeof(iv_single),
                    encrypted_large, sizeof(encrypted_large), &n, 0) || n != sizeof(encrypted_large) ||
            !same(encrypted_large, plain_large, sizeof(plain_large))) {
            out("crypto bcrypt aes large in-place decryption failed\n"); ExitProcess(35);
        }
    }
    {
        static const BYTE expected_ecb[16] = {
            0x66,0xe9,0x4b,0xd4,0xef,0x8a,0x2c,0x3b,0x88,0x4c,0xfa,0x59,0xca,0x34,0x2b,0x2e};
        void* ecb_key = 0;
        WCHAR mode[32];
        BYTE block[16] = {0}, result[16];
        DWORD n = 0;
        if (!get_property || !set_property ||
            set_property(alg, L"ChainingMode", (const BYTE*)L"ChainingModeECB", sizeof(L"ChainingModeECB"), 0) ||
            gen_key(alg, &ecb_key, 0, 0, secret, sizeof(secret), 0) ||
            get_property(alg, L"ChainingMode", (BYTE*)mode, sizeof(mode), &n, 0) || lstrcmpW(mode, L"ChainingModeECB") ||
            get_property(ecb_key, L"ChainingMode", (BYTE*)mode, sizeof(mode), &n, 0) || lstrcmpW(mode, L"ChainingModeECB") ||
            get_property(aes, L"ChainingMode", (BYTE*)mode, sizeof(mode), &n, 0) || lstrcmpW(mode, L"ChainingModeCBC") ||
            encrypt(ecb_key, block, sizeof(block), 0, 0, 0, result, sizeof(result), &n, 0) ||
            n != sizeof(result) || !same(result, expected_ecb, sizeof(result)) ||
            decrypt(ecb_key, result, sizeof(result), 0, 0, 0, result, sizeof(result), &n, 0) ||
            n != sizeof(block) || !same(result, block, sizeof(block)) ||
            set_property(ecb_key, L"ChainingMode", (const BYTE*)L"ChainingModeCBC", sizeof(L"ChainingModeCBC"), 0) ||
            get_property(ecb_key, L"ChainingMode", (BYTE*)mode, sizeof(mode), &n, 0) || lstrcmpW(mode, L"ChainingModeCBC") ||
            set_property(ecb_key, L"ChainingMode", (const BYTE*)L"ChainingModeGCM", sizeof(L"ChainingModeGCM"), 0) == 0 ||
            set_property(ecb_key, L"ChainingMode", (const BYTE*)L"ChainingModeECB", sizeof(L"ChainingModeECB") - sizeof(WCHAR), 0) == 0 ||
            get_property(ecb_key, L"ChainingMode", (BYTE*)mode, sizeof(mode), &n, 0) || lstrcmpW(mode, L"ChainingModeCBC")) {
            out("crypto bcrypt chaining mode failed\n"); ExitProcess(37);
        }
        destroy_key(ecb_key);
    }
    destroy_key(aes);
    close_alg(alg, 0);

    typedef LONG (WINAPI *GeneratePair)(void*, void**, DWORD, DWORD);
    typedef LONG (WINAPI *FinalizePair)(void*, DWORD);
    typedef LONG (WINAPI *ExportPair)(void*, void*, const WCHAR*, BYTE*, DWORD, DWORD*, DWORD);
    typedef LONG (WINAPI *ImportPair)(void*, void*, const WCHAR*, void**, const BYTE*, DWORD, DWORD);
    typedef LONG (WINAPI *Sign)(void*, void*, const BYTE*, DWORD, BYTE*, DWORD, DWORD*, DWORD);
    typedef LONG (WINAPI *Verify)(void*, void*, const BYTE*, DWORD, const BYTE*, DWORD, DWORD);
    typedef LONG (WINAPI *Agreement)(void*, void*, void**, DWORD);
    typedef LONG (WINAPI *Derive)(void*, const WCHAR*, void*, BYTE*, DWORD, DWORD*, DWORD);
    GeneratePair generate = (GeneratePair)GetProcAddress(bcrypt, "BCryptGenerateKeyPair");
    FinalizePair finalize = (FinalizePair)GetProcAddress(bcrypt, "BCryptFinalizeKeyPair");
    ExportPair export_key = (ExportPair)GetProcAddress(bcrypt, "BCryptExportKey");
    ImportPair import_key = (ImportPair)GetProcAddress(bcrypt, "BCryptImportKeyPair");
    Sign sign = (Sign)GetProcAddress(bcrypt, "BCryptSignHash");
    Verify verify = (Verify)GetProcAddress(bcrypt, "BCryptVerifySignature");
    Agreement agree = (Agreement)GetProcAddress(bcrypt, "BCryptSecretAgreement");
    Derive derive = (Derive)GetProcAddress(bcrypt, "BCryptDeriveKey");
    Destroy destroy_secret = (Destroy)GetProcAddress(bcrypt, "BCryptDestroySecret");
    if (!generate || !finalize || !export_key || !import_key || !sign || !verify || !agree || !derive || !destroy_secret) {
        out("crypto asymmetric exports missing\n"); ExitProcess(17);
    }
    const WCHAR* curves[] = {L"ECDSA_P256", L"ECDSA_P384", L"ECDSA_P521"};
    const DWORD bits[] = {256, 384, 521};
    static BYTE sig_digest[32] = {1, 2, 3}, blob[2048], signature[512];
    DWORD blob_len, sig_len;
    for (int c = 0; c < 3; ++c) {
        void *a = 0, *key = 0, *pub = 0, *priv = 0;
        if (open_alg(&a, curves[c], 0, 0) || generate(a, &key, bits[c], 0) || finalize(key, 0) ||
            sign(key, 0, sig_digest, sizeof(sig_digest), 0, 0, &sig_len, 0) || sig_len != 2 * ((bits[c] + 7) / 8) ||
            sign(key, 0, sig_digest, sizeof(sig_digest), signature, sizeof(signature), &sig_len, 0) ||
            export_key(key, 0, L"ECCPUBLICBLOB", blob, sizeof(blob), &blob_len, 0) ||
            import_key(a, 0, L"ECCPUBLICBLOB", &pub, blob, blob_len, 0) ||
            verify(pub, 0, sig_digest, sizeof(sig_digest), signature, sig_len, 0)) {
            out("crypto ecdsa sign/verify failed\n"); ExitProcess(18);
        }
        signature[0] ^= 1;
        if (!verify(pub, 0, sig_digest, sizeof(sig_digest), signature, sig_len, 0)) {
            out("crypto ecdsa accepted bad signature\n"); ExitProcess(19);
        }
        if (export_key(key, 0, L"ECCPRIVATEBLOB", blob, sizeof(blob), &blob_len, 0) ||
            import_key(a, 0, L"ECCPRIVATEBLOB", &priv, blob, blob_len, 0)) {
            out("crypto ecc private import failed\n"); ExitProcess(20);
        }
        blob[8] ^= 1;
        void* bad = 0;
        if (!import_key(a, 0, L"ECCPRIVATEBLOB", &bad, blob, blob_len, 0)) {
            out("crypto ecc inconsistent private accepted\n"); ExitProcess(21);
        }
        destroy_key(priv); destroy_key(pub); destroy_key(key); close_alg(a, 0);
    }
    {
        /* P-256 generator and scalar 1: ECDH(1, G) is the generator's x. */
        static const BYTE generator[64] = {
            0x6b,0x17,0xd1,0xf2,0xe1,0x2c,0x42,0x47,0xf8,0xbc,0xe6,0xe5,0x63,0xa4,0x40,0xf2,
            0x77,0x03,0x7d,0x81,0x2d,0xeb,0x33,0xa0,0xf4,0xa1,0x39,0x45,0xd8,0x98,0xc2,0x96,
            0x4f,0xe3,0x42,0xe2,0xfe,0x1a,0x7f,0x9b,0x8e,0xe7,0xeb,0x4a,0x7c,0x0f,0x9e,0x16,
            0x2b,0xce,0x33,0x57,0x6b,0x31,0x5e,0xce,0xcb,0xb6,0x40,0x68,0x37,0xbf,0x51,0xf5};
        void *a = 0, *key = 0, *peer = 0, *shared = 0;
        DWORD header[2] = {0x324b4345, 32};
        BYTE raw[32], hash_out[32]; DWORD n = 0;
        memcpy(blob, header, 8); memcpy(blob + 8, generator, 64); memset(blob + 72, 0, 32); blob[103] = 1;
        if (open_alg(&a, L"ECDH_P256", 0, 0) ||
            import_key(a, 0, L"ECCPRIVATEBLOB", &key, blob, 104, 0)) {
            out("crypto ecdh private import failed\n"); ExitProcess(22);
        }
        header[0] = 0x314b4345; memcpy(blob, header, 8);
        if (import_key(a, 0, L"ECCPUBLICBLOB", &peer, blob, 72, 0) || agree(key, peer, &shared, 0) ||
            derive(shared, L"TRUNCATE", 0, 0, 0, &n, 0) || n != 32 ||
            derive(shared, L"TRUNCATE", 0, raw, sizeof(raw), &n, 0) || n != 32) {
            out("crypto ecdh agreement failed\n"); ExitProcess(23);
        }
        for (int i = 0; i < 32; ++i) if (raw[i] != generator[31-i]) {
            out("crypto ecdh raw endian failed\n"); ExitProcess(24);
        }
        static const BYTE expected_sha1[20] = {0xc7,0xf2,0x29,0x7b,0x1d,0x00,0x5a,0x8f,0x5c,0x99,0x5f,0xd1,0xd4,0xc8,0x62,0xcc,0x31,0x75,0x37,0x93};
        static const BYTE expected_sha256[32] = {0xd9,0xdb,0x45,0xec,0xe0,0xf6,0x59,0x24,0x46,0x21,0xb7,0x0b,0x1e,0xc7,0x7f,0x13,0x38,0x2f,0x77,0x94,0x2f,0x07,0xd4,0xd4,0xe2,0x9e,0xcc,0x78,0x87,0x85,0x24,0x17};
        struct Buffer { DWORD len, type; const void* data; } params[] = {
            {sizeof(L"SHA256"), 0, L"SHA256"}, {3, 1, "pre"}, {4, 2, "post"}};
        struct Desc { DWORD version, count; struct Buffer* buffers; } desc = {0, 3, params};
        if (derive(shared, L"HASH", 0, hash_out, sizeof(hash_out), &n, 0) || n != 20 ||
            !same(hash_out, expected_sha1, 20) ||
            derive(shared, L"HASH", &desc, hash_out, sizeof(hash_out), &n, 0) || n != 32 ||
            !same(hash_out, expected_sha256, 32)) {
            out("crypto ecdh hash kdf failed\n"); ExitProcess(25);
        }
        destroy_secret(shared); destroy_key(peer); destroy_key(key); close_alg(a, 0);
    }
    {
        struct { const WCHAR* hash; DWORD salt; } pad = {L"SHA256", 32};
        void *a = 0, *key = 0, *pub = 0, *priv = 0;
        static BYTE encrypted[512], decrypted[512]; DWORD enc_len = 0, dec_len = 0;
        if (open_alg(&a, L"RSA", 0, 0) || generate(a, &key, 1024, 0) || finalize(key, 0) ||
            export_key(key, 0, L"RSAPUBLICBLOB", blob, sizeof(blob), &blob_len, 0) ||
            import_key(a, 0, L"RSAPUBLICBLOB", &pub, blob, blob_len, 0) ||
            sign(key, &pad, sig_digest, sizeof(sig_digest), signature, sizeof(signature), &sig_len, 2) ||
            verify(pub, &pad, sig_digest, sizeof(sig_digest), signature, sig_len, 2) ||
            sign(key, &pad, sig_digest, sizeof(sig_digest), signature, sizeof(signature), &sig_len, 8) ||
            verify(pub, &pad, sig_digest, sizeof(sig_digest), signature, sig_len, 8)) {
            out("crypto rsa signatures failed\n"); ExitProcess(26);
        }
        signature[0] ^= 1;
        if (!verify(pub, &pad, sig_digest, sizeof(sig_digest), signature, sig_len, 8)) {
            out("crypto rsa accepted bad signature\n"); ExitProcess(27);
        }
        if (export_key(key, 0, L"RSAFULLPRIVATEBLOB", blob, sizeof(blob), &blob_len, 0) ||
            import_key(a, 0, L"RSAFULLPRIVATEBLOB", &priv, blob, blob_len, 0) ||
            encrypt(pub, (BYTE*)"hello", 5, 0, 0, 0, encrypted, sizeof(encrypted), &enc_len, 2) ||
            decrypt(priv, encrypted, enc_len, 0, 0, 0, decrypted, sizeof(decrypted), &dec_len, 2) ||
            dec_len != 5 || !same(decrypted, (BYTE*)"hello", 5)) {
            out("crypto rsa import/encrypt failed\n"); ExitProcess(28);
        }
        struct { const WCHAR* hash; const BYTE* label; DWORD len; } oaep = {L"SHA256", (const BYTE*)"label", 5};
        if (encrypt(pub, (BYTE*)"hello", 5, &oaep, 0, 0, encrypted, sizeof(encrypted), &enc_len, 4) ||
            decrypt(priv, encrypted, enc_len, &oaep, 0, 0, decrypted, sizeof(decrypted), &dec_len, 4) ||
            dec_len != 5 || !same(decrypted, (BYTE*)"hello", 5)) {
            out("crypto rsa oaep failed\n"); ExitProcess(30);
        }
        destroy_key(priv); priv = 0;
        if (export_key(key, 0, L"RSAPRIVATEBLOB", blob, sizeof(blob), &blob_len, 0) ||
            import_key(a, 0, L"RSAPRIVATEBLOB", &priv, blob, blob_len, 0) ||
            sign(priv, &pad, sig_digest, sizeof(sig_digest), signature, sizeof(signature), &sig_len, 2) ||
            verify(pub, &pad, sig_digest, sizeof(sig_digest), signature, sig_len, 2)) {
            out("crypto rsa private import failed\n"); ExitProcess(29);
        }
        destroy_key(priv); destroy_key(pub); destroy_key(key); close_alg(a, 0);
    }

    typedef BOOL (WINAPI *ProtectData)(DATA_BLOB*, LPCWSTR, DATA_BLOB*, void*, void*, DWORD, DATA_BLOB*);
    typedef BOOL (WINAPI *UnprotectData)(DATA_BLOB*, LPWSTR*, DATA_BLOB*, void*, void*, DWORD, DATA_BLOB*);
    HMODULE crypt32 = LoadLibraryA("crypt32.dll");
    ProtectData protect = crypt32 ? (ProtectData)GetProcAddress(crypt32, "CryptProtectData") : 0;
    UnprotectData unprotect = crypt32 ? (UnprotectData)GetProcAddress(crypt32, "CryptUnprotectData") : 0;
    DATA_BLOB input = {3, (BYTE*)"abc"}, output = {99, (BYTE*)1};
    if (!protect || !unprotect || protect(&input, 0, 0, 0, 0, 0, &output) ||
        GetLastError() != ERROR_NOT_SUPPORTED || output.cbData || output.pbData) {
        out("crypto protect did not fail closed\n"); ExitProcess(15);
    }
    output.cbData = 99; output.pbData = (BYTE*)1;
    LPWSTR description = (LPWSTR)1;
    if (unprotect(&input, &description, 0, 0, 0, 0, &output) ||
        GetLastError() != ERROR_NOT_SUPPORTED || output.cbData || output.pbData || description) {
        out("crypto unprotect did not fail closed\n"); ExitProcess(16);
    }

    {
        typedef BOOL (WINAPI *PolicyFn)(LPCSTR, PCCERT_CHAIN_CONTEXT, PCERT_CHAIN_POLICY_PARA, PCERT_CHAIN_POLICY_STATUS);
        typedef BOOL (WINAPI *VerifyFn)(PCRYPT_VERIFY_MESSAGE_PARA, DWORD, const BYTE*, DWORD, BYTE*, DWORD*, PCCERT_CONTEXT*);
        PolicyFn policy = (PolicyFn)GetProcAddress(crypt32, "CertVerifyCertificateChainPolicy");
        VerifyFn verify_msg = (VerifyFn)GetProcAddress(crypt32, "CryptVerifyMessageSignature");
        CERT_CHAIN_POLICY_STATUS status = {sizeof(status)};
        PCCERT_CONTEXT signer = (PCCERT_CONTEXT)1;
        if (!policy || !policy(CERT_CHAIN_POLICY_BASE, 0, 0, &status) ||
            status.cbSize != sizeof(status) || status.dwError != CERT_E_UNTRUSTEDROOT ||
            !verify_msg || verify_msg(0, 0, 0, 0, 0, 0, &signer) || signer) {
            out("crypto policy or signature ABI failed\n"); ExitProcess(38);
        }
    }
    {
        /* PEM input longer than the old 8192-character staging buffer must
         * still decode instead of returning ERROR_MORE_DATA. */
        typedef BOOL (WINAPI *StringToBinW)(LPCWSTR, DWORD, DWORD, BYTE*, DWORD*, DWORD*, DWORD*);
        StringToBinW to_bin = (StringToBinW)GetProcAddress(crypt32, "CryptStringToBinaryW");
        static WCHAR wide[9000];
        static BYTE decoded[7000];
        for (DWORD i = 0; i < 8992; i++) wide[i] = L'A';
        for (DWORD i = 0; i < 4; i++) wide[8992 + i] = L'=';
        wide[8996] = 0;
        DWORD len = 0;
        if (!to_bin || !to_bin(wide, 0, CRYPT_STRING_BASE64, 0, &len, 0, 0) ||
            len != 6744) {
            out("crypto long pem size failed\n"); ExitProcess(39);
        }
        len = sizeof(decoded);
        if (!to_bin(wide, 0, CRYPT_STRING_BASE64, decoded, &len, 0, 0) ||
            len != 6744) {
            out("crypto long pem decode failed\n"); ExitProcess(40);
        }
        typedef BOOL (WINAPI *StringToBinA)(LPCSTR, DWORD, DWORD, BYTE*, DWORD*, DWORD*, DWORD*);
        StringToBinA to_bin_a = (StringToBinA)GetProcAddress(crypt32, "CryptStringToBinaryA");
        DWORD bad_len = sizeof(decoded);
        if (!to_bin_a || to_bin_a("A!AA", 0, CRYPT_STRING_BASE64, decoded, &bad_len, 0, 0)) {
            out("crypto invalid base64 accepted\n"); ExitProcess(42);
        }
    }
    if (!CryptGenRandom(prov, 0, 0)) {
        out("crypto zero-length random failed\n"); ExitProcess(41);
    }
    CryptDestroyKey(key1);
    CryptDestroyKey(key2);
    CryptDestroyHash(hash);
    CryptReleaseContext(prov, 0);
    out("crypto ok\n");
    ExitProcess(0);
}
