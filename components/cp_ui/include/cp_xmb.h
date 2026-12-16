#pragma once

#include "cp_core.h"

typedef enum {
    CP_KEY_NONE = 0,
    CP_KEY_LEFT,
    CP_KEY_RIGHT,
    CP_KEY_UP,
    CP_KEY_DOWN,
    CP_KEY_ENTER,
    CP_KEY_BACK,
    CP_KEY_TAB,
    CP_KEY_MUSIC,
    CP_KEY_ERASE,
    CP_KEY_EXT_LCD,
    CP_KEY_NOTE_RUN,
    CP_KEY_NOTE_RUN_NEXT,
    CP_KEY_NOTE_HOME,
    CP_KEY_NOTE_END,
    CP_KEY_NOTE_CELL_UP,
    CP_KEY_NOTE_CELL_DOWN,
    CP_KEY_NOTE_SAVE,
    CP_KEY_NOTE_IME,
    CP_KEY_NOTE_NEW,
    CP_KEY_NOTE_NAMES,
    CP_KEY_NOTE_RESET,
    CP_KEY_FN_ENTER,
    CP_KEY_PC_NOTE,
} cp_key_t;

typedef struct {
    cp_key_t key;
    char text;
} cp_key_event_t;

typedef enum {
    CP_XMB_UNAVAILABLE = 0,
    CP_XMB_OPEN_SCREEN,
    CP_XMB_PICK_SCENE,
    CP_XMB_SCAN_I2C,
    CP_XMB_TOGGLE_ADC_PROBE,
    CP_XMB_TEST_PIN_GUARD,
    CP_XMB_OPEN_WIFI,
    CP_XMB_OPEN_BOOKS,
    CP_XMB_OPEN_MUSIC,
    CP_XMB_PICK_VOLUME,
    CP_XMB_PICK_BRIGHTNESS,
    CP_XMB_PICK_TIME,
    CP_XMB_OPEN_ZCLAW,
    CP_XMB_PICK_GUARD,
    CP_XMB_OPEN_ENDPOINTS,
} cp_xmb_action_t;

typedef struct {
    const char *title;
    const char *description;
    cp_xmb_action_t action;
    cp_event_kind_t open_event;
} cp_xmb_item_t;

typedef struct {
    const char *name;
    const cp_xmb_item_t *items;
    int count;
} cp_xmb_category_t;

enum { CP_XMB_CATEGORY_COUNT = 4, CP_XMB_ZCLAW_ITEM_COUNT = 2 };

typedef struct {
    const char *title;
    const char *const *options;
    int count;
} cp_xmb_setting_t;

typedef struct {
    int category;
    int item;
    cp_xmb_action_t picker;
    int brightness;
    bool time_manual;
    bool zclaw_menu;
    int zclaw_item;
} cp_xmb_t;

extern const cp_xmb_category_t cp_xmb_categories[CP_XMB_CATEGORY_COUNT];
extern const cp_xmb_item_t cp_xmb_zclaw_items[CP_XMB_ZCLAW_ITEM_COUNT];

bool cp_xmb_move(cp_xmb_t *xmb, cp_key_t key);
const cp_xmb_setting_t *cp_xmb_setting(cp_xmb_action_t action);
int cp_xmb_setting_current(const cp_xmb_t *xmb, const cp_world_t *world, cp_xmb_action_t action);
unsigned cp_xmb_brightness_percent(int option);
