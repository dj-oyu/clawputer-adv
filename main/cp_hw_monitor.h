#pragma once

#include "cp_ui.h"

void cp_hw_reset(void);
const cp_ui_hardware_t *cp_hw_state(void);
bool cp_hw_key(cp_world_t *world, cp_key_t key, uint64_t now);
bool cp_hw_toggle(cp_world_t *world, unsigned probe, uint64_t now);
void cp_hw_legacy_disabled(const cp_world_t *world);
void cp_hw_poll(cp_world_t *world, uint64_t now);
bool cp_hw_scan_once(cp_world_t *world);
bool cp_hw_test_guard(cp_world_t *world);
