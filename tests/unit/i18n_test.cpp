#include "core/strings.h"
#include "core/unicode.h"

#include <stdio.h>
#include <string.h>

static int g_failures = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
            g_failures++;                                                      \
        }                                                                      \
    } while (0)

static void test_single_byte_codepages(void) {
    const u32 cps[] = {437, 1250, 1251, 1252, 1253, 1254, 1255, 1256, 1257, 1258, 28591, 20127};
    for (u32 i = 0; i < ARRAY_SIZE(cps); ++i)
        CHECK(unicode::codepage_is_single_byte(cps[i]));

    // Spot checks across newly added code pages.
    CHECK(unicode::codepage_to_wide(437, 0xB3) == 0x2502);   // box drawing vertical
    CHECK(unicode::wide_to_codepage(437, 0x2502) == 0xB3);
    CHECK(unicode::codepage_to_wide(1252, 0x80) == 0x20AC);  // Euro sign
    CHECK(unicode::wide_to_codepage(1252, 0x20AC) == 0x80);
    CHECK(unicode::codepage_to_wide(1253, 0xD9) == 0x03A9);  // Greek Omega
    CHECK(unicode::wide_to_codepage(1253, 0x03A9) == 0xD9);
    CHECK(unicode::codepage_to_wide(1254, 0xDD) == 0x0130);  // Turkish dotted I
    CHECK(unicode::wide_to_codepage(1254, 0x0130) == 0xDD);
    CHECK(unicode::codepage_to_wide(1255, 0xE0) == 0x05D0);  // Hebrew Alef
    CHECK(unicode::wide_to_codepage(1255, 0x05D0) == 0xE0);
    CHECK(unicode::codepage_to_wide(1257, 0xC2) == 0x0100);  // Baltic A-macron
    CHECK(unicode::wide_to_codepage(1257, 0x0100) == 0xC2);
    CHECK(unicode::codepage_to_wide(1258, 0xFE) == 0x20AB);  // Vietnamese Dong
    CHECK(unicode::wide_to_codepage(1258, 0x20AB) == 0xFE);
    CHECK(unicode::codepage_to_wide(28591, 0xE9) == 0x00E9); // ISO-8859-1 e-acute
    CHECK(unicode::wide_to_codepage(28591, 0x00E9) == 0xE9);
    CHECK(unicode::wide_to_codepage(28591, 0x20AC) == -1);
    CHECK(unicode::wide_to_codepage(20127, 0x00E9) == -1);   // US-ASCII rejects >= 0x80
}

static void test_cp932_shift_jis(void) {
    // "日本語" in Shift-JIS: 93 FA 96 7B 8C EA
    const char sjis[] = "\x93\xFA\x96\x7B\x8C\xEA";
    u16 wide[16] = {};
    i32 n = unicode::cp932_to_utf16(sjis, 6, wide, 16, true);
    CHECK(n == 3);
    CHECK(wide[0] == 0x65E5); // 日
    CHECK(wide[1] == 0x672C); // 本
    CHECK(wide[2] == 0x8A9E); // 語

    // Round-trip back to CP932
    char back[16] = {};
    bool used_def = true;
    i32 bn = unicode::utf16_to_cp932(wide, 3, back, 16, nullptr, &used_def);
    CHECK(bn == 6);
    CHECK(!used_def);
    CHECK(memcmp(back, sjis, 6) == 0);

    // Halfwidth katakana 'ｱ' (0xB1 <-> U+FF71) + NEC extension '①' (0x8740 <-> U+2460)
    const char mixed[] = "A\xB1\x87\x40";
    n = unicode::cp932_to_utf16(mixed, 4, wide, 16, true);
    CHECK(n == 3);
    CHECK(wide[0] == 'A');
    CHECK(wide[1] == 0xFF71);
    CHECK(wide[2] == 0x2460);

    // Truncated lead byte: err_invalid=true fails, err_invalid=false -> U+FFFD
    const char trunc[] = "\x93";
    CHECK(unicode::cp932_to_utf16(trunc, 1, wide, 16, true) == -1);
    CHECK(unicode::cp932_to_utf16(trunc, 1, wide, 16, false) == 1);
    CHECK(wide[0] == 0xFFFD);

    // Non-BMP surrogate pair (U+1F600) -> single '?' default byte with used_def=true
    const u16 emoji[2] = {0xD83D, 0xDE00};
    used_def = false;
    bn = unicode::utf16_to_cp932(emoji, 2, back, 16, nullptr, &used_def);
    CHECK(bn == 1);
    CHECK(used_def);
    CHECK(back[0] == '?');
}

static void test_acp_utf8_helpers(void) {
    // CP1252 "Caf\xE9 \x80" -> UTF-8 "Café €"
    const char acp[] = "Caf\xE9 \x80";
    char utf8[32] = {};
    i32 ulen = acp_to_utf8(acp, -1, utf8, sizeof(utf8));
    CHECK(ulen == 9); // "Caf"(3) + "\xC3\xA9"(2) + " "(1) + "\xE2\x82\xAC"(3)
    CHECK(strcmp(utf8, "Caf\xC3\xA9 \xE2\x82\xAC") == 0);

    // Round-trip back to CP1252
    char back[32] = {};
    i32 alen = utf8_to_acp(utf8, -1, back, sizeof(back));
    CHECK(alen == 6);
    CHECK(memcmp(back, acp, 7) == 0);

    // Safe truncation: 5 bytes can only hold "Caf" + NUL (splitting é is forbidden)
    char trunc[5] = {};
    acp_to_utf8(acp, -1, trunc, sizeof(trunc));
    CHECK(strcmp(trunc, "Caf") == 0);

    // Unmappable UTF-8 -> '?' in CP1252
    char fallback[16] = {};
    utf8_to_acp("\xE6\x97\xA5\xE6\x9C\xAC", -1, fallback, sizeof(fallback));
    CHECK(strcmp(fallback, "??") == 0);

    // cp_to_utf8 with CP932
    char sjis_utf8[32] = {};
    u32 slen = cp_to_utf8(932, "\x93\xFA\x96\x7B", 4, sjis_utf8, sizeof(sjis_utf8));
    CHECK(slen == 6);
    CHECK(strcmp(sjis_utf8, "\xE6\x97\xA5\xE6\x9C\xAC") == 0);
}

static void test_utf8_iequals(void) {
    CHECK(unicode::utf8_iequals("SaveGame.dat", "savegame.dat"));
    CHECK(unicode::utf8_iequals("Caf\xC3\xA9.sav", "CAF\xC3\x89.SAV"));       // Café vs CAFÉ
    CHECK(unicode::utf8_iequals("\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82",
                                "\xD0\xBF\xD0\xA0\xD0\x98\xD0\x92\xD0\x95\xD0\xA2")); // Привет
    CHECK(unicode::utf8_iequals("\xCE\x91\xCE\xB8\xCE\xAE\xCE\xBD\xCE\xB1",
                                "\xCE\xB1\xCE\x98\xCE\x89\xCE\x9D\xCE\x91")); // Αθήνα vs αΘΉΝΑ
    CHECK(!unicode::utf8_iequals("Caf\xC3\xA9", "Cafe"));
    CHECK(!unicode::utf8_iequals("abc", "abcd"));
}

int main(void) {
    test_single_byte_codepages();
    test_cp932_shift_jis();
    test_acp_utf8_helpers();
    test_utf8_iequals();
    if (g_failures) {
        fprintf(stderr, "i18n_test: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("i18n_test: ok\n");
    return 0;
}
