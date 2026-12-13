#include "cp_xmb.h"

#include <stddef.h>

static const cp_xmb_item_t agent[] = {
    {"+ NEW CHAT", "START NEW SESSION", CP_XMB_OPEN_SCREEN, CP_EV_OPEN_AGENT},
};

static const cp_xmb_item_t hardware[] = {
    {"HW MONITOR", "PINS / ACTIVE PROBES", CP_XMB_OPEN_SCREEN, CP_EV_OPEN_HW},
    {.title = "I2C BUS SCAN", .description = "CHECK 0X3C / 0X76", .action = CP_XMB_SCAN_I2C},
    {.title = "GPIO1 PROBE", .description = "PERIODIC QUICKJS", .action = CP_XMB_TOGGLE_ADC_PROBE},
    {.title = "PIN GUARD TEST",
     .description = "VERIFY LCD/SD GUARD",
     .action = CP_XMB_TEST_PIN_GUARD},
};

static const cp_xmb_item_t media[] = {
    {.title = "MUSIC", .description = "SD:/MUSIC FOLDERS", .action = CP_XMB_OPEN_MUSIC},
    {.title = "BOOKS", .description = "SD:/BOOKS EPUB SHELF", .action = CP_XMB_OPEN_BOOKS},
    {"NOTES", "DEVICE / SD", CP_XMB_OPEN_SCREEN, CP_EV_OPEN_NOTE},
};

static const cp_xmb_item_t settings[] = {
    {.title = "WI-FI", .action = CP_XMB_OPEN_WIFI},
    {.title = "AI / ZCLAW", .description = "GPIO GUARD", .action = CP_XMB_OPEN_ZCLAW},
    {.title = "SCENE", .action = CP_XMB_PICK_SCENE},
    {.title = "BRIGHTNESS", .action = CP_XMB_PICK_BRIGHTNESS},
    {.title = "AUDIO VOL", .action = CP_XMB_PICK_VOLUME},
    {.title = "TIME SYNC", .action = CP_XMB_PICK_TIME},
};

const cp_xmb_item_t cp_xmb_zclaw_items[CP_XMB_ZCLAW_ITEM_COUNT] = {
    {.title = "ENDPOINTS", .action = CP_XMB_OPEN_ENDPOINTS},
    {.title = "GPIO GUARD", .action = CP_XMB_PICK_GUARD},
};

static const char *const scenes[] = {
    [CP_SCENE_WAVE] = "LEVEL WAVE",
    [CP_SCENE_OCEAN] = "OCEAN + STARS",
    [CP_SCENE_SOLAR] = "SOLAR SAIL",
    [CP_SCENE_FLOWER] = "FLOWER",
};

static const char *const brightness[] = {"100% (MAX)", "75% (NORMAL)", "50% (DIM)", "25% (NIGHT)"};
static const char *const time_sync[] = {"AUTO (SNTP)", "MANUAL"};
static const char *const guard[] = {
    [CP_GUARD_EXT_ONLY] = "EXT_ONLY",
    [CP_GUARD_READ_ONLY] = "READ_ONLY",
    [CP_GUARD_LOCKED] = "LOCKED",
};

#define PICKER(title, entries) {title, entries, sizeof(entries) / sizeof((entries)[0])}

const cp_xmb_setting_t *cp_xmb_setting(cp_xmb_action_t action) {
    static const cp_xmb_setting_t scene_picker = PICKER("SCENE", scenes);
    static const cp_xmb_setting_t backlight_picker = PICKER("BRIGHTNESS", brightness);
    static const cp_xmb_setting_t time_picker = PICKER("AUTO TIME SYNC", time_sync);
    static const cp_xmb_setting_t guard_picker = PICKER("GPIO GUARD", guard);
    switch (action) {
    case CP_XMB_PICK_SCENE:
        return &scene_picker;
    case CP_XMB_PICK_BRIGHTNESS:
        return &backlight_picker;
    case CP_XMB_PICK_TIME:
        return &time_picker;
    case CP_XMB_PICK_GUARD:
        return &guard_picker;
    default:
        return NULL;
    }
}

int cp_xmb_setting_current(const cp_xmb_t *xmb, const cp_world_t *world, cp_xmb_action_t action) {
    switch (action) {
    case CP_XMB_PICK_BRIGHTNESS:
        return xmb->brightness;
    case CP_XMB_PICK_TIME:
        return xmb->time_manual;
    case CP_XMB_PICK_GUARD:
        return world->guard;
    default:
        return world->scene;
    }
}

unsigned cp_xmb_brightness_percent(int option) { return 100u - 25u * (unsigned)option; }

#define CATEGORY(label, entries) {label, entries, sizeof(entries) / sizeof((entries)[0])}

const cp_xmb_category_t cp_xmb_categories[CP_XMB_CATEGORY_COUNT] = {
    CATEGORY("AGENT", agent),
    CATEGORY("HARDWARE", hardware),
    CATEGORY("MEDIA", media),
    CATEGORY("SETTINGS", settings),
};

bool cp_xmb_move(cp_xmb_t *xmb, cp_key_t key) {
    switch (key) {
    case CP_KEY_LEFT:
    case CP_KEY_RIGHT:
        xmb->category = (xmb->category + CP_XMB_CATEGORY_COUNT + (key == CP_KEY_LEFT ? -1 : 1)) %
                        CP_XMB_CATEGORY_COUNT;
        xmb->item = 0;
        return true;
    case CP_KEY_UP:
    case CP_KEY_DOWN: {
        int count = cp_xmb_categories[xmb->category].count;
        xmb->item = (xmb->item + count + (key == CP_KEY_UP ? -1 : 1)) % count;
        return true;
    }
    default:
        return false;
    }
}
