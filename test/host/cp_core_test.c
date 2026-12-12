#include "cp_core.h"

#include <stdio.h>
#include <string.h>

static int g_passed = 0;
static int g_failed = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "  [FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond);                    \
            return 0;                                                                              \
        }                                                                                          \
    } while (0)

static cp_event_t ev0(cp_event_kind_t k) {
    cp_event_t e = {k, 0, 0};
    return e;
}

static cp_event_t ev1(cp_event_kind_t k, int a0) {
    cp_event_t e = {k, a0, 0};
    return e;
}

static cp_event_t ev2(cp_event_kind_t k, int a0, int a1) {
    cp_event_t e = {k, a0, a1};
    return e;
}

// 1. Mirrors expressiveQuietRoundtripTest in spec/clawputer_test.qnt
static int test_expressive_quiet_roundtrip(void) {
    cp_world_t w;
    memset(&w, 0xAA, sizeof(w));
    cp_init(&w);
    CHECK(cp_safety_ok(&w));
    CHECK(w.screen == CP_SCREEN_HOME);
    CHECK(cp_bg_mode(&w) == CP_BG_EXPRESSIVE);
    CHECK(cp_avatar_pose(&w) == CP_AVATAR_FULL);

    CHECK(cp_apply(&w, ev0(CP_EV_OPEN_EPUB)));
    CHECK(w.screen == CP_SCREEN_EPUB);
    CHECK(cp_bg_mode(&w) == CP_BG_QUIET);
    CHECK(cp_avatar_pose(&w) == CP_AVATAR_PEEK);
    CHECK(cp_safety_ok(&w));

    CHECK(cp_apply(&w, ev0(CP_EV_GO_BACK)));
    CHECK(w.screen == CP_SCREEN_HOME);
    CHECK(cp_bg_mode(&w) == CP_BG_EXPRESSIVE);
    CHECK(cp_avatar_pose(&w) == CP_AVATAR_FULL);
    CHECK(cp_safety_ok(&w));
    return 1;
}

// 2. Mirrors settingTwoModeCommitAndCancelTest in spec/clawputer_test.qnt
static int test_setting_two_mode_commit_and_cancel(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_can(&w, ev1(CP_EV_BEGIN_SETTING_EDIT, CP_EDIT_PICKING)));
    CHECK(cp_apply(&w, ev1(CP_EV_BEGIN_SETTING_EDIT, CP_EDIT_PICKING)));
    CHECK(w.setting_edit == CP_EDIT_PICKING);
    // Cannot open apps while editing a setting
    CHECK(!cp_can(&w, ev0(CP_EV_OPEN_AGENT)));

    CHECK(cp_apply(&w, ev1(CP_EV_PREVIEW_SETTING, 50)));
    CHECK(w.preview_value == 50);
    CHECK(w.saved_value == 100);

    // Cancel restores saved_value
    CHECK(cp_apply(&w, ev0(CP_EV_CANCEL_SETTING)));
    CHECK(w.setting_edit == CP_EDIT_NONE);
    CHECK(w.preview_value == 100);
    CHECK(w.saved_value == 100);

    // Commit persists preview_value and notifies avatar
    CHECK(cp_apply(&w, ev1(CP_EV_BEGIN_SETTING_EDIT, CP_EDIT_PICKING)));
    CHECK(cp_apply(&w, ev1(CP_EV_PREVIEW_SETTING, 75)));
    CHECK(cp_apply(&w, ev0(CP_EV_COMMIT_SETTING)));
    CHECK(w.saved_value == 75);
    CHECK(w.notify == CP_NOTIFY_OK);
    CHECK(cp_safety_ok(&w));
    return 1;
}

// 3. Mirrors agentNoteRoundtripAndShareTest in spec/clawputer_test.qnt
static int test_agent_note_roundtrip_and_share(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, ev0(CP_EV_OPEN_AGENT)));
    CHECK(cp_apply(&w, ev0(CP_EV_OPEN_NOTE)));
    CHECK(w.return_to_agent == true);
    CHECK(cp_avatar_pose(&w) == CP_AVATAR_PEEK);

    // Esc returns to AGENT when opened from AGENT
    CHECK(cp_apply(&w, ev0(CP_EV_GO_BACK)));
    CHECK(w.screen == CP_SCREEN_AGENT);
    CHECK(w.return_to_agent == false);

    // Reopen note, add cell, run QuickJS oneshot, share back to AGENT
    CHECK(cp_apply(&w, ev0(CP_EV_OPEN_NOTE)));
    CHECK(cp_apply(&w, ev0(CP_EV_NOTE_ADD_CELL)));
    CHECK(w.note_cells == 4);
    CHECK(w.note_cursor == 3);
    CHECK(cp_apply(&w, ev1(CP_EV_NOTE_MOVE_CELL, -1)));
    CHECK(w.note_cursor == 2);

    CHECK(cp_apply(&w, ev1(CP_EV_QJS_START, CP_QJS_NOTE)));
    // Cannot leave note while QNote is running
    CHECK(!cp_can(&w, ev0(CP_EV_GO_BACK)));
    CHECK(cp_apply(&w, ev1(CP_EV_QJS_FINISH, 0)));
    CHECK(w.note_has_output == true);
    CHECK(cp_apply(&w, ev0(CP_EV_NOTE_SHARE_TO_AGENT)));
    CHECK(w.screen == CP_SCREEN_AGENT);
    CHECK(w.notify == CP_NOTIFY_OK);
    CHECK(cp_safety_ok(&w));
    return 1;
}

// 4. Mirrors customEndpointsLifecycleTest in spec/clawputer_test.qnt
static int test_custom_endpoints_lifecycle(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(w.endpoints_count == 4);
    CHECK(cp_apply(&w, ev0(CP_EV_ADD_ENDPOINT)));
    CHECK(w.endpoints_count == 5);
    CHECK(w.active_endpoint == 4);

    CHECK(cp_apply(&w, ev0(CP_EV_DELETE_ENDPOINT)));
    CHECK(w.endpoints_count == 4);
    CHECK(w.active_endpoint == 3);

    // Delete down to 1; cannot delete the last remaining endpoint
    while (w.endpoints_count > 1) {
        CHECK(cp_apply(&w, ev0(CP_EV_DELETE_ENDPOINT)));
    }
    CHECK(!cp_can(&w, ev0(CP_EV_DELETE_ENDPOINT)));
    CHECK(cp_safety_ok(&w));
    return 1;
}

// 5. Mirrors internalPinAlwaysBlockedTest & guardReadOnlyBlocksWriteTest
static int test_pin_guard_matrix(void) {
    // Internal pins are NEVER allowed under any policy
    CHECK(!cp_pin_allowed(CP_GUARD_EXT_ONLY, CP_PIN_INTERNAL, CP_PIN_OP_READ));
    CHECK(!cp_pin_allowed(CP_GUARD_EXT_ONLY, CP_PIN_INTERNAL, CP_PIN_OP_WRITE));
    CHECK(!cp_pin_allowed(CP_GUARD_READ_ONLY, CP_PIN_INTERNAL, CP_PIN_OP_READ));
    CHECK(!cp_pin_allowed(CP_GUARD_LOCKED, CP_PIN_INTERNAL, CP_PIN_OP_READ));

    // External pins obey policy
    CHECK(cp_pin_allowed(CP_GUARD_EXT_ONLY, CP_PIN_EXT, CP_PIN_OP_WRITE));
    CHECK(cp_pin_allowed(CP_GUARD_READ_ONLY, CP_PIN_EXT, CP_PIN_OP_READ));
    CHECK(!cp_pin_allowed(CP_GUARD_READ_ONLY, CP_PIN_EXT, CP_PIN_OP_WRITE));
    CHECK(!cp_pin_allowed(CP_GUARD_LOCKED, CP_PIN_EXT, CP_PIN_OP_READ));

    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, ev1(CP_EV_SET_GUARD, CP_GUARD_READ_ONLY)));
    CHECK(cp_apply(&w, ev0(CP_EV_OPEN_NOTE)));
    CHECK(cp_apply(&w, ev1(CP_EV_QJS_START, CP_QJS_NOTE)));
    CHECK(cp_apply(&w, ev2(CP_EV_ATTEMPT_PIN, CP_PIN_EXT, CP_PIN_OP_READ)));
    CHECK(w.pin_blocked_count == 0);
    CHECK(cp_apply(&w, ev2(CP_EV_ATTEMPT_PIN, CP_PIN_EXT, CP_PIN_OP_WRITE)));
    CHECK(w.pin_blocked_count == 1);
    CHECK(w.notify == CP_NOTIFY_ERR);
    CHECK(cp_apply(&w, ev2(CP_EV_ATTEMPT_PIN, CP_PIN_INTERNAL, CP_PIN_OP_READ)));
    CHECK(w.pin_blocked_count == 2);
    CHECK(cp_apply(&w, ev1(CP_EV_QJS_FINISH, 1)));
    CHECK(cp_safety_ok(&w));
    return 1;
}

// 6. Mirrors gracefulYieldUnderZclawAndAutoResumeTest in spec/clawputer_test.qnt
static int test_graceful_yield_and_auto_resume(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, ev0(CP_EV_TOGGLE_EXT_LCD)));
    CHECK(cp_apply(&w, ev0(CP_EV_MUSIC_PLAY)));
    CHECK(cp_apply(&w, ev0(CP_EV_OPEN_EPUB)));
    CHECK(w.music == CP_MUSIC_PLAYING);

    // Start zclaw TLS + QuickJS agent tool -> exceeds 334 KiB unless MP3 yields
    CHECK(cp_apply(&w, ev0(CP_EV_ZCLAW_START_TLS)));
    CHECK(cp_dram_used_kb(&w) <= CP_DRAM_LIMIT_KB);
    CHECK(cp_apply(&w, ev1(CP_EV_QJS_START, CP_QJS_AGENT)));
    CHECK(w.music == CP_MUSIC_YIELDED);
    CHECK(cp_dram_used_kb(&w) <= CP_DRAM_LIMIT_KB);
    CHECK(cp_safety_ok(&w));

    // Finish QuickJS + TLS -> MP3 automatically resumes!
    CHECK(cp_apply(&w, ev1(CP_EV_QJS_FINISH, 0)));
    CHECK(cp_apply(&w, ev0(CP_EV_ZCLAW_FINISH_TLS)));
    CHECK(w.music == CP_MUSIC_PLAYING);
    CHECK(cp_safety_ok(&w));
    return 1;
}

// 7. Mirrors signage3DFallsBackDuringProbeTest in spec/clawputer_test.qnt
static int test_signage_3d_fallback_during_probe(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, ev0(CP_EV_TOGGLE_SIGNAGE)));
    CHECK(cp_avatar_pose(&w) == CP_AVATAR_3D);

    CHECK(cp_apply(&w, ev1(CP_EV_QJS_START, CP_QJS_PROBE)));
    CHECK(cp_avatar_pose(&w) == CP_AVATAR_FULL);
    CHECK(cp_dram_used_kb(&w) <= CP_DRAM_LIMIT_KB);
    CHECK(cp_safety_ok(&w));

    CHECK(cp_apply(&w, ev1(CP_EV_QJS_FINISH, 0)));
    CHECK(cp_avatar_pose(&w) == CP_AVATAR_3D);
    CHECK(cp_safety_ok(&w));
    return 1;
}

// 8. Global Opt+M Music HUD works from any screen without breaking invariants
static int test_music_hud_global_and_wifi_off(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, ev0(CP_EV_OPEN_NOTE)));
    CHECK(cp_apply(&w, ev0(CP_EV_TOGGLE_MUSIC_HUD)));
    CHECK(w.music_hud == true);
    CHECK(cp_apply(&w, ev0(CP_EV_GO_BACK)));

    // Turning Wi-Fi off blocks zclaw TLS
    CHECK(cp_apply(&w, ev1(CP_EV_SET_WIFI, 0)));
    CHECK(!w.wifi_on && !w.wifi_connected);
    CHECK(!cp_can(&w, ev0(CP_EV_ZCLAW_START_TLS)));
    CHECK(cp_safety_ok(&w));
    return 1;
}

static int test_signage_shortcut(void) {
    cp_world_t w;
    cp_init(&w);
    CHECK(cp_apply(&w, ev0(CP_EV_OPEN_HW)));
    CHECK(cp_apply(&w, ev0(CP_EV_TOGGLE_SIGNAGE)));
    CHECK(w.screen == CP_SCREEN_SIGNAGE);
    CHECK(cp_apply(&w, ev0(CP_EV_TOGGLE_SIGNAGE)));
    CHECK(w.screen == CP_SCREEN_HOME);

    CHECK(cp_apply(&w, ev1(CP_EV_BEGIN_SETTING_EDIT, CP_EDIT_PICKING)));
    CHECK(cp_apply(&w, ev1(CP_EV_PREVIEW_SETTING, 50)));
    CHECK(cp_apply(&w, ev0(CP_EV_TOGGLE_SIGNAGE)));
    CHECK(cp_safety_ok(&w));
    CHECK(!cp_can(&w, ev0(CP_EV_COMMIT_SETTING)));
    CHECK(cp_apply(&w, ev0(CP_EV_GO_BACK)));
    CHECK(w.setting_edit == CP_EDIT_PICKING && w.preview_value == 50);
    CHECK(cp_apply(&w, ev0(CP_EV_CANCEL_SETTING)));

    CHECK(cp_apply(&w, ev1(CP_EV_BEGIN_SETTING_EDIT, CP_EDIT_TEXT)));
    CHECK(!cp_can(&w, ev0(CP_EV_TOGGLE_SIGNAGE)));
    CHECK(cp_apply(&w, ev0(CP_EV_CANCEL_SETTING)));
    CHECK(cp_apply(&w, ev0(CP_EV_OPEN_AGENT)));
    CHECK(cp_apply(&w, ev0(CP_EV_OPEN_NOTE)));
    CHECK(!cp_can(&w, ev0(CP_EV_TOGGLE_SIGNAGE)));
    CHECK(w.return_to_agent && cp_safety_ok(&w));
    return 1;
}

static void run_case(const char *name, int (*fn)(void)) {
    if (fn()) {
        printf("  [PASS] %s\n", name);
        g_passed++;
    } else {
        printf("  [FAIL] %s\n", name);
        g_failed++;
    }
}

int main(void) {
    printf("cp_core host tests (derived from spec/clawputer.qnt):\n");
    run_case("expressive_quiet_roundtrip", test_expressive_quiet_roundtrip);
    run_case("setting_two_mode_commit_and_cancel", test_setting_two_mode_commit_and_cancel);
    run_case("agent_note_roundtrip_and_share", test_agent_note_roundtrip_and_share);
    run_case("custom_endpoints_lifecycle", test_custom_endpoints_lifecycle);
    run_case("pin_guard_matrix", test_pin_guard_matrix);
    run_case("graceful_yield_and_auto_resume", test_graceful_yield_and_auto_resume);
    run_case("signage_3d_fallback_during_probe", test_signage_3d_fallback_during_probe);
    run_case("music_hud_global_and_wifi_off", test_music_hud_global_and_wifi_off);
    run_case("signage_shortcut", test_signage_shortcut);

    printf("\nSummary: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
