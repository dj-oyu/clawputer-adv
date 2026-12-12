#pragma once

#include "cp_ui.h"

void cp_endpoint_menu_load(cp_world_t *world);
void cp_endpoint_menu_open(const cp_world_t *world);
void cp_endpoint_menu_close(void);
bool cp_endpoint_menu_visible(void);
bool cp_endpoint_menu_text(void);
bool cp_endpoint_menu_key(cp_world_t *world, cp_key_event_t event);
bool cp_endpoint_menu_event(cp_world_t *world, cp_event_t event);
