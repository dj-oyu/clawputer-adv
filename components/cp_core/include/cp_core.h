#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Constants mirroring spec/clawputer.qnt
#define CP_DRAM_LIMIT_KB 334
enum {
    CP_EXT_LCD_RESET_GPIO = 3,
    CP_EXT_LCD_BL_GPIO = 4,
    CP_EXT_LCD_CS_GPIO = 5,
    CP_EXT_LCD_DC_GPIO = 6,
};
#define CP_MAX_ENDPOINTS 8
#define CP_MAX_PROBES 4
#define CP_MAX_NOTE_CELLS 32

typedef enum {
    CP_SCREEN_HOME = 0,
    CP_SCREEN_AGENT,
    CP_SCREEN_NOTE,
    CP_SCREEN_EPUB,
    CP_SCREEN_HW,
    CP_SCREEN_SIGNAGE,
} cp_screen_t;

typedef enum {
    CP_BG_EXPRESSIVE = 0,
    CP_BG_QUIET,
    CP_BG_SIGNAGE,
} cp_bg_mode_t;

typedef enum {
    CP_SCENE_WAVE = 0,
    CP_SCENE_OCEAN,
    CP_SCENE_SOLAR,
    CP_SCENE_FLOWER,
} cp_bg_scene_t;

typedef enum {
    CP_AVATAR_FULL = 0,
    CP_AVATAR_PEEK,
    CP_AVATAR_3D,
} cp_avatar_pose_t;

typedef enum {
    CP_GUARD_EXT_ONLY = 0,
    CP_GUARD_READ_ONLY,
    CP_GUARD_LOCKED,
} cp_guard_policy_t;

typedef enum {
    CP_PIN_EXT = 0,
    CP_PIN_INTERNAL,
} cp_pin_kind_t;

typedef enum {
    CP_PIN_OP_READ = 0,
    CP_PIN_OP_WRITE,
} cp_pin_op_t;

typedef enum {
    CP_EDIT_NONE = 0,
    CP_EDIT_PICKING,
    CP_EDIT_TEXT,
} cp_setting_edit_t;

typedef enum {
    CP_QJS_NONE = 0,
    CP_QJS_AGENT,
    CP_QJS_NOTE,
    CP_QJS_PROBE,
    CP_QJS_DIAGNOSTIC,
} cp_qjs_owner_t;

typedef enum {
    CP_MUSIC_STOPPED = 0,
    CP_MUSIC_PLAYING,
    CP_MUSIC_YIELDED,
} cp_music_state_t;

typedef enum {
    CP_NOTIFY_NONE = 0,
    CP_NOTIFY_INFO,
    CP_NOTIFY_OK,
    CP_NOTIFY_WARN,
    CP_NOTIFY_ERR,
} cp_notify_level_t;

// 1-to-1 with spec/clawputer.qnt `type World`
typedef struct {
    cp_screen_t screen;
    bool ext_lcd;
    cp_bg_scene_t scene;
    bool wifi_on;
    bool wifi_connected;
    cp_music_state_t music;
    bool music_hud;
    cp_guard_policy_t guard;
    int endpoints_count;
    int active_endpoint;
    cp_setting_edit_t setting_edit;
    int saved_value;
    int preview_value;
    bool return_to_agent;
    int note_cells;
    int note_cursor;
    bool note_has_output;
    int probes_active;
    bool tls_active;
    cp_qjs_owner_t qjs;
    bool heavy_bg_yielded;
    cp_notify_level_t notify;
    int pin_blocked_count;
} cp_world_t;

// 1-to-1 with every `canX` transition in spec/clawputer.qnt
typedef enum {
    CP_EV_OPEN_AGENT = 0,
    CP_EV_OPEN_NOTE,
    CP_EV_OPEN_EPUB,
    CP_EV_OPEN_HW,
    CP_EV_TOGGLE_SIGNAGE,
    CP_EV_GO_BACK,
    CP_EV_TOGGLE_EXT_LCD,
    CP_EV_MUSIC_PLAY,
    CP_EV_MUSIC_STOP,
    CP_EV_TOGGLE_MUSIC_HUD,
    CP_EV_BEGIN_SETTING_EDIT,
    CP_EV_PREVIEW_SETTING,
    CP_EV_COMMIT_SETTING,
    CP_EV_CANCEL_SETTING,
    CP_EV_SET_WIFI,
    CP_EV_SET_SCENE,
    CP_EV_SET_GUARD,
    CP_EV_ADD_ENDPOINT,
    CP_EV_SELECT_ENDPOINT,
    CP_EV_DELETE_ENDPOINT,
    CP_EV_NOTE_ADD_CELL,
    CP_EV_NOTE_MOVE_CELL,
    CP_EV_NOTE_SHARE_TO_AGENT,
    CP_EV_TOGGLE_PROBE,
    CP_EV_ZCLAW_START_TLS,
    CP_EV_ZCLAW_FINISH_TLS,
    CP_EV_QJS_START,
    CP_EV_QJS_FINISH,
    CP_EV_ATTEMPT_PIN,
} cp_event_kind_t;

typedef struct {
    cp_event_kind_t kind;
    int arg0;
    int arg1;
} cp_event_t;

// Pure state machine API (no dynamic allocation, no ESP-IDF, no I/O)
void cp_init(cp_world_t *w);
cp_bg_mode_t cp_bg_mode(const cp_world_t *w);
cp_avatar_pose_t cp_avatar_pose(const cp_world_t *w);
bool cp_pin_allowed(cp_guard_policy_t guard, cp_pin_kind_t pin, cp_pin_op_t op);
int cp_dram_used_kb(const cp_world_t *w);
bool cp_can(const cp_world_t *w, cp_event_t ev);
bool cp_apply(cp_world_t *w, cp_event_t ev);
bool cp_safety_ok(const cp_world_t *w);

#ifdef __cplusplus
}
#endif
