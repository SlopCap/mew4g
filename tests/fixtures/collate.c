#include <windows.h>

// Regression fixture for the linguistic collation path: word sort versus
// SORT_STRINGSORT punctuation handling, and NORM_IGNOREWIDTH folding of
// halfwidth katakana (plus fullwidth forms). CompareStringW and LCMAP_SORTKEY
// share one implementation, so every pair is checked both ways.

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

// Sort keys are byte strings with no embedded NUL before the terminator.
static int sort_key_cmp(const BYTE* a, const BYTE* b) {
    int i = 0;
    while (a[i] && a[i] == b[i])
        i++;
    return (int)a[i] - (int)b[i];
}

static int sort_key_has_nul(const BYTE* key, int len) {
    for (int i = 0; i + 1 < len; i++)
        if (!key[i])
            return 1;
    return len <= 0 || key[len - 1] != 0;
}

static int key_of(const WCHAR* s, DWORD flags, BYTE* key, int cap) {
    return LCMapStringW(0, LCMAP_SORTKEY | flags, s, -1, (LPWSTR)key, cap);
}

void entry(void) {
    BYTE key1[128], key2[128];
    int len1, len2;

    SetLastError(0);
    if (CompareStringA(0, 0, 0, 0, "a", 1) != 0 ||
        GetLastError() != ERROR_INVALID_PARAMETER) {
        out("collate null operand failed\n");
        ExitProcess(60);
    }

    // Word sort (the default) ignores punctuation, so hyphenated and spaced
    // forms compare equal to the plain word but base letters still decide the
    // order. SORT_STRINGSORT weights the punctuation instead of dropping it.
    if (CompareStringW(0, 0, L"co-op", -1, L"coop", -1) != CSTR_EQUAL ||
        CompareStringW(0, 0, L"foo.bar", -1, L"foobar", -1) != CSTR_EQUAL ||
        CompareStringW(0, 0, L"(a)", -1, L"a", -1) != CSTR_EQUAL ||
        CompareStringW(0, 0, L"co-op", -1, L"cow", -1) != CSTR_LESS_THAN ||
        CompareStringW(0, 0, L"co-op", -1, L"coop", -1) ==
            CompareStringW(0, SORT_STRINGSORT, L"co-op", -1, L"coop", -1)) {
        out("collate word sort punctuation failed\n");
        ExitProcess(61);
    }
    // Hyphen (U+002D) weighs less than 'o', so "co-op" sorts first; the reverse
    // comparison must agree.
    if (CompareStringW(0, SORT_STRINGSORT, L"co-op", -1, L"coop", -1) != CSTR_LESS_THAN ||
        CompareStringW(0, SORT_STRINGSORT, L"coop", -1, L"co-op", -1) != CSTR_GREATER_THAN ||
        CompareStringW(0, SORT_STRINGSORT, L"a-b", -1, L"ab", -1) != CSTR_LESS_THAN) {
        out("collate string sort punctuation failed\n");
        ExitProcess(62);
    }

    // Sort keys follow the same rule: punctuation-free under word sort,
    // weighted (and ordered like CompareStringW) under SORT_STRINGSORT.
    len1 = key_of(L"co-op", 0, key1, sizeof(key1));
    len2 = key_of(L"coop", 0, key2, sizeof(key2));
    if (len1 <= 0 || len2 <= 0 || len1 != len2 || sort_key_cmp(key1, key2) != 0 ||
        sort_key_has_nul(key1, len1)) {
        out("collate word sort key failed\n");
        ExitProcess(63);
    }
    len1 = key_of(L"co-op", SORT_STRINGSORT, key1, sizeof(key1));
    len2 = key_of(L"coop", SORT_STRINGSORT, key2, sizeof(key2));
    if (len1 <= 0 || len2 <= 0 || sort_key_cmp(key1, key2) >= 0 ||
        (len1 == len2 && sort_key_cmp(key1, key2) == 0) || sort_key_has_nul(key1, len1)) {
        out("collate string sort key failed\n");
        ExitProcess(64);
    }

    // NORM_IGNOREWIDTH unifies halfwidth and fullwidth katakana; without the
    // flag they stay distinct. Voiced halfwidth katakana decomposes into the
    // fullwidth kana plus a combining mark, which must equal the precomposed
    // fullwidth form.
    if (CompareStringW(0, NORM_IGNOREWIDTH, L"\u30a2", -1, L"\uff71", -1) != CSTR_EQUAL ||
        CompareStringW(0, NORM_IGNOREWIDTH, L"\u30ac", -1, L"\uff76\uff9e", -1) != CSTR_EQUAL ||
        CompareStringW(0, NORM_IGNOREWIDTH, L"\u30a2\u30a4", -1, L"\uff71\uff72", -1) != CSTR_EQUAL ||
        CompareStringW(0, 0, L"\u30a2", -1, L"\uff71", -1) == CSTR_EQUAL ||
        CompareStringW(0, 0, L"\u30ac", -1, L"\uff76\uff9e", -1) == CSTR_EQUAL) {
        out("collate katakana width failed\n");
        ExitProcess(65);
    }
    // Width folding must not unify kana type; that is NORM_IGNOREKANATYPE's job.
    if (CompareStringW(0, NORM_IGNOREWIDTH, L"\u30a2", -1, L"\u3042", -1) == CSTR_EQUAL ||
        CompareStringW(0, NORM_IGNOREKANATYPE, L"\u30a2", -1, L"\u3042", -1) != CSTR_EQUAL) {
        out("collate kana type independence failed\n");
        ExitProcess(66);
    }

    // Fullwidth ASCII and the ideographic space fold to their narrow forms.
    if (CompareStringW(0, NORM_IGNOREWIDTH, L"\uff21\uff22", -1, L"AB", -1) != CSTR_EQUAL ||
        CompareStringW(0, 0, L"\uff21\uff22", -1, L"AB", -1) == CSTR_EQUAL ||
        CompareStringW(0, NORM_IGNOREWIDTH, L"a\u3000b", -1, L"a b", -1) != CSTR_EQUAL ||
        CompareStringW(0, 0, L"a\u3000b", -1, L"a b", -1) == CSTR_EQUAL) {
        out("collate fullwidth width failed\n");
        ExitProcess(67);
    }

    // The katakana width rule lives in the shared sort-key builder too.
    len1 = key_of(L"\u30a2\u30a4", NORM_IGNOREWIDTH, key1, sizeof(key1));
    len2 = key_of(L"\uff71\uff72", NORM_IGNOREWIDTH, key2, sizeof(key2));
    if (len1 <= 0 || len2 <= 0 || len1 != len2 || sort_key_cmp(key1, key2) != 0 ||
        sort_key_has_nul(key1, len1)) {
        out("collate katakana width key failed\n");
        ExitProcess(68);
    }
    // Size query and short-buffer reporting agree with the real key length.
    if (key_of(L"\uff71\uff72", NORM_IGNOREWIDTH, 0, 0) != len1) {
        out("collate width key size query failed\n");
        ExitProcess(69);
    }
    SetLastError(0);
    if (key_of(L"\uff71\uff72", NORM_IGNOREWIDTH, key2, len1 - 1) != 0 ||
        GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        out("collate width key short buffer failed\n");
        ExitProcess(70);
    }
    if (key_of(L"\uff71\uff72", NORM_IGNOREWIDTH, key2, len1) != len1 ||
        sort_key_cmp(key1, key2) != 0) {
        out("collate width key exact buffer failed\n");
        ExitProcess(71);
    }
    {
        WCHAR mapped[4] = {0xaaaa, 0xbbbb, 0xcccc, 0xdddd};
        if (LCMapStringW(0, LCMAP_UPPERCASE, L"ab", -1, 0, 0) != 3 ||
            LCMapStringW(0, LCMAP_UPPERCASE, L"ab", -1, mapped, 3) != 3 ||
            mapped[0] != L'A' || mapped[1] != L'B' || mapped[2] != 0 || mapped[3] != 0xdddd) {
            out("collate case map buffer failed\n");
            ExitProcess(72);
        }
        SetLastError(0);
        if (LCMapStringW(0, LCMAP_UPPERCASE, L"ab", -1, mapped, 2) != 0 ||
            GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
            out("collate case map short buffer failed\n");
            ExitProcess(73);
        }
    }

    {
        BYTE akey[64], wkey[64];
        int alen = LCMapStringA(0, LCMAP_SORTKEY, "cafe", -1, (char*)akey, sizeof(akey));
        int wlen = LCMapStringW(0, LCMAP_SORTKEY, L"cafe", -1, (LPWSTR)wkey, sizeof(wkey));
        if (alen <= 0 || wlen <= 0 || alen != wlen || sort_key_cmp(akey, wkey) != 0) {
            out("collate ansi sort key failed\n");
            ExitProcess(74);
        }
    }

    out("collate ok\n");
    ExitProcess(0);
}
