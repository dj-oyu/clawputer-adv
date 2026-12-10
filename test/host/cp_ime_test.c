#include "ime_core.h"

#include <stdio.h>
#include <string.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "  [FAIL] %s:%d: %s\n", __FILE__, __LINE__, (msg));                    \
            g_fail++;                                                                              \
            return;                                                                                \
        }                                                                                          \
    } while (0)

#define RUN_TEST(fn)                                                                               \
    do {                                                                                           \
        int before = g_fail;                                                                       \
        fn();                                                                                      \
        if (g_fail == before) {                                                                    \
            printf("  [PASS] %s\n", #fn);                                                          \
            g_pass++;                                                                              \
        }                                                                                          \
    } while (0)

static void test_ime_passthrough_without_dict(void) {
    ime_t im;
    ime_init(&im);
    CHECK(!ime_ready(&im), "not ready without dictionary");
    CHECK(!ime_on(&im), "disabled by default");
    CHECK(ime_feed(&im, "a", 1) == IME_PASS, "passes key through when disarmed");
}

static void test_ime_romaji_to_hiragana(void) {
    skk_dict_t dict;
    memset(&dict, 0, sizeof(dict));

    ime_t im;
    ime_init(&im);
    ime_attach(&im, &dict);
    CHECK(ime_ready(&im), "ime ready after attach");

    /* Toggle IME on via "\0ime" token */
    CHECK(ime_feed(&im, "\0ime", 4) == IME_TAKEN, "\\0ime token consumed");
    CHECK(ime_on(&im), "ime armed");

    /* Type 'k' (pending) then 'a' -> commits UTF-8 "か" (\xE3\x81\x8B) */
    CHECK(ime_feed(&im, "k", 1) == IME_TAKEN, "'k' held in romaji preedit");
    CHECK(ime_feed(&im, "a", 1) == IME_TEXT, "'a' commits kana");
    size_t len = 0;
    const char *txt = ime_text(&im, &len);
    CHECK(len == 3 && memcmp(txt, "\xE3\x81\x8B", 3) == 0, "committed UTF-8 'か'");

    /* Disarm discards pending reading without committing */
    CHECK(ime_feed(&im, "n", 1) == IME_TAKEN, "'n' pending");
    ime_set_on(&im, false);
    CHECK(!ime_on(&im), "ime disarmed");
    CHECK(ime_feed(&im, "x", 1) == IME_PASS, "passes key through after disarm");
}

int main(void) {
    printf("cp_ime host tests (ime_core + skk_core):\n");
    RUN_TEST(test_ime_passthrough_without_dict);
    RUN_TEST(test_ime_romaji_to_hiragana);
    printf("\nSummary: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
