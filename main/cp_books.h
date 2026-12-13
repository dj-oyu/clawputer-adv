#pragma once

#include "cp_ui.h"

bool cp_books_visible(void);
const cp_ui_books_t *cp_books_state(void);
void cp_books_open_shelf(void);
void cp_media_open_music(void);
void cp_media_follow_track(const char *previous, const char *path);
void cp_books_close(void);
void cp_books_leave_reader(void);
void cp_books_poll(uint64_t now_ms);
bool cp_books_key(cp_world_t *world, cp_key_t key);
