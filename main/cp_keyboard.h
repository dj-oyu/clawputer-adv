#pragma once

#include "cp_xmb.h"
#include "esp_err.h"

#include <stddef.h>

enum { CP_KEYBOARD_FIFO_SIZE = 10 };

esp_err_t cp_keyboard_init(void);
size_t cp_keyboard_poll(cp_key_event_t keys[CP_KEYBOARD_FIFO_SIZE]);
