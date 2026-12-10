#include "cp_core.h"

// Red-TDD stub: intentionally unimplemented until Step 5 (Green phase).

void cp_init(cp_world_t *w) { (void)w; }

cp_bg_mode_t cp_bg_mode(const cp_world_t *w) {
    (void)w;
    return CP_BG_EXPRESSIVE;
}

cp_avatar_pose_t cp_avatar_pose(const cp_world_t *w) {
    (void)w;
    return CP_AVATAR_FULL;
}

bool cp_pin_allowed(cp_guard_policy_t guard, cp_pin_kind_t pin, cp_pin_op_t op) {
    (void)guard;
    (void)pin;
    (void)op;
    return false;
}

int cp_dram_used_kb(const cp_world_t *w) {
    (void)w;
    return 0;
}

bool cp_can(const cp_world_t *w, cp_event_t ev) {
    (void)w;
    (void)ev;
    return false;
}

bool cp_apply(cp_world_t *w, cp_event_t ev) {
    (void)w;
    (void)ev;
    return false;
}

bool cp_safety_ok(const cp_world_t *w) {
    (void)w;
    return false;
}
