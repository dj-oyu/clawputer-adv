#pragma once

#include "cp_ui.h"

bool cp_wifi_apply_radio(cp_world_t *world, bool on);
void cp_wifi_restore(cp_world_t *world, uint64_t now);
bool cp_wifi_remembered(void);
bool cp_wifi_menu_visible(void);
bool cp_wifi_menu_text(void);
void cp_wifi_menu_open(const cp_world_t *world);
void cp_wifi_menu_reset(void);
bool cp_wifi_menu_key(cp_world_t *world, cp_key_event_t event, uint64_t now);
bool cp_wifi_menu_poll(cp_world_t *world, uint64_t now);
