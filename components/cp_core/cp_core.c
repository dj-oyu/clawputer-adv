#include "cp_core.h"

static bool is_quiet_screen(cp_screen_t s) {
    return s == CP_SCREEN_AGENT || s == CP_SCREEN_NOTE || s == CP_SCREEN_EPUB || s == CP_SCREEN_HW;
}

void cp_init(cp_world_t *w) {
    *w = (cp_world_t){
        .screen = CP_SCREEN_HOME,
        .ext_lcd = false,
        .scene = CP_SCENE_WAVE,
        .wifi_on = true,
        .wifi_connected = true,
        .music = CP_MUSIC_STOPPED,
        .music_hud = false,
        .guard = CP_GUARD_EXT_ONLY,
        .endpoints_count = 4,
        .active_endpoint = 0,
        .setting_edit = CP_EDIT_NONE,
        .saved_value = 100,
        .preview_value = 100,
        .return_to_agent = false,
        .note_cells = 3,
        .note_cursor = 0,
        .note_has_output = false,
        .probes_active = 1,
        .tls_active = false,
        .qjs = CP_QJS_NONE,
        .heavy_bg_yielded = false,
        .notify = CP_NOTIFY_NONE,
        .pin_blocked_count = 0,
    };
}

cp_bg_mode_t cp_bg_mode(const cp_world_t *w) {
    if (w->screen == CP_SCREEN_HOME) {
        return CP_BG_EXPRESSIVE;
    }
    if (w->screen == CP_SCREEN_SIGNAGE) {
        return CP_BG_SIGNAGE;
    }
    return CP_BG_QUIET;
}

cp_avatar_pose_t cp_avatar_pose(const cp_world_t *w) {
    if (w->screen == CP_SCREEN_SIGNAGE && !w->tls_active && w->qjs == CP_QJS_NONE) {
        return CP_AVATAR_3D;
    }
    if (w->screen == CP_SCREEN_HOME || w->screen == CP_SCREEN_SIGNAGE) {
        return CP_AVATAR_FULL;
    }
    return CP_AVATAR_PEEK;
}

bool cp_pin_allowed(cp_guard_policy_t guard, cp_pin_kind_t pin, cp_pin_op_t op) {
    if (pin == CP_PIN_INTERNAL) {
        return false;
    }
    if (guard == CP_GUARD_LOCKED) {
        return false;
    }
    if (guard == CP_GUARD_READ_ONLY) {
        return op == CP_PIN_OP_READ;
    }
    return true;
}

static int bg_dram_kb(const cp_world_t *w) {
    if (w->screen == CP_SCREEN_SIGNAGE) {
        return 2;
    }
    if (w->scene == CP_SCENE_FLOWER && cp_bg_mode(w) == CP_BG_EXPRESSIVE && !w->heavy_bg_yielded) {
        return 32;
    }
    return 8;
}

int cp_dram_used_kb(const cp_world_t *w) {
    return 78 + (w->wifi_on ? 37 : 0) + (w->ext_lcd ? 12 : 0) + bg_dram_kb(w) +
           (cp_avatar_pose(w) == CP_AVATAR_3D ? 68 : 6) + (w->music == CP_MUSIC_PLAYING ? 46 : 4) +
           (w->screen == CP_SCREEN_EPUB ? 44 : 0) + (w->tls_active ? 54 : 0) +
           (w->qjs != CP_QJS_NONE ? 62 : 0);
}

static cp_world_t apply_yield(cp_world_t w) {
    if (w.scene == CP_SCENE_FLOWER && (w.tls_active || w.qjs != CP_QJS_NONE)) {
        w.heavy_bg_yielded = true;
    }
    if (cp_dram_used_kb(&w) > CP_DRAM_LIMIT_KB && w.music == CP_MUSIC_PLAYING) {
        w.music = CP_MUSIC_YIELDED;
    }
    return w;
}

static cp_world_t release_yield_if_idle(cp_world_t w) {
    if (!w.tls_active && w.qjs == CP_QJS_NONE) {
        w.heavy_bg_yielded = false;
        if (w.music == CP_MUSIC_YIELDED) {
            cp_world_t probe = w;
            probe.music = CP_MUSIC_PLAYING;
            if (cp_dram_used_kb(&probe) <= CP_DRAM_LIMIT_KB) {
                w.music = CP_MUSIC_PLAYING;
            } else {
                w.music = CP_MUSIC_STOPPED;
            }
        }
    }
    return w;
}

bool cp_can(const cp_world_t *w, cp_event_t ev) {
    switch (ev.kind) {
    case CP_EV_OPEN_AGENT:
    case CP_EV_OPEN_HW:
        return w->screen == CP_SCREEN_HOME && w->setting_edit == CP_EDIT_NONE;
    case CP_EV_OPEN_NOTE:
        return (w->screen == CP_SCREEN_HOME && w->setting_edit == CP_EDIT_NONE) ||
               w->screen == CP_SCREEN_AGENT;
    case CP_EV_OPEN_EPUB: {
        if (w->screen != CP_SCREEN_HOME || w->setting_edit != CP_EDIT_NONE) {
            return false;
        }
        cp_world_t next = *w;
        next.screen = CP_SCREEN_EPUB;
        next = apply_yield(next);
        return cp_dram_used_kb(&next) <= CP_DRAM_LIMIT_KB;
    }
    case CP_EV_TOGGLE_SIGNAGE: {
        if (w->screen == CP_SCREEN_SIGNAGE) {
            return true;
        }
        if (w->screen == CP_SCREEN_NOTE || w->setting_edit == CP_EDIT_TEXT) {
            return false;
        }
        cp_world_t next = *w;
        next.screen = CP_SCREEN_SIGNAGE;
        next = apply_yield(next);
        return cp_dram_used_kb(&next) <= CP_DRAM_LIMIT_KB;
    }
    case CP_EV_GO_BACK:
        return w->screen != CP_SCREEN_HOME && w->qjs != CP_QJS_NOTE;
    case CP_EV_TOGGLE_EXT_LCD: {
        if (w->ext_lcd) {
            return true;
        }
        cp_world_t next = *w;
        next.ext_lcd = true;
        next = apply_yield(next);
        return cp_dram_used_kb(&next) <= CP_DRAM_LIMIT_KB;
    }
    case CP_EV_MUSIC_PLAY: {
        if (w->music != CP_MUSIC_STOPPED) {
            return false;
        }
        cp_world_t next = *w;
        next.music = CP_MUSIC_PLAYING;
        return cp_dram_used_kb(&next) <= CP_DRAM_LIMIT_KB;
    }
    case CP_EV_MUSIC_STOP:
        return w->music != CP_MUSIC_STOPPED;
    case CP_EV_TOGGLE_MUSIC_HUD:
        return true;
    case CP_EV_BEGIN_SETTING_EDIT:
        return w->screen == CP_SCREEN_HOME && w->setting_edit == CP_EDIT_NONE &&
               ev.arg0 != CP_EDIT_NONE;
    case CP_EV_PREVIEW_SETTING:
        return w->screen == CP_SCREEN_HOME && w->setting_edit != CP_EDIT_NONE && ev.arg0 >= 0 &&
               ev.arg0 <= 100;
    case CP_EV_COMMIT_SETTING:
    case CP_EV_CANCEL_SETTING:
        return w->screen == CP_SCREEN_HOME && w->setting_edit != CP_EDIT_NONE;
    case CP_EV_SET_WIFI: {
        if (ev.arg0) {
            if (w->wifi_on) {
                return false;
            }
            cp_world_t next = *w;
            next.wifi_on = true;
            next.wifi_connected = true;
            next = apply_yield(next);
            return cp_dram_used_kb(&next) <= CP_DRAM_LIMIT_KB;
        }
        return w->wifi_on && !w->tls_active;
    }
    case CP_EV_SET_SCENE: {
        if (w->screen != CP_SCREEN_HOME) {
            return false;
        }
        cp_world_t next = *w;
        next.scene = (cp_bg_scene_t)ev.arg0;
        next = apply_yield(next);
        return cp_dram_used_kb(&next) <= CP_DRAM_LIMIT_KB;
    }
    case CP_EV_SET_GUARD:
        return w->screen == CP_SCREEN_HOME && ev.arg0 >= CP_GUARD_EXT_ONLY &&
               ev.arg0 <= CP_GUARD_LOCKED;
    case CP_EV_ADD_ENDPOINT:
        return w->screen == CP_SCREEN_HOME && w->endpoints_count < CP_MAX_ENDPOINTS;
    case CP_EV_SELECT_ENDPOINT:
        return w->screen == CP_SCREEN_HOME && ev.arg0 >= 0 && ev.arg0 < w->endpoints_count;
    case CP_EV_DELETE_ENDPOINT:
        return w->screen == CP_SCREEN_HOME && w->endpoints_count > 1;
    case CP_EV_NOTE_ADD_CELL:
        return w->screen == CP_SCREEN_NOTE && w->note_cells < CP_MAX_NOTE_CELLS;
    case CP_EV_NOTE_MOVE_CELL:
        return w->screen == CP_SCREEN_NOTE && w->note_cursor + ev.arg0 >= 0 &&
               w->note_cursor + ev.arg0 < w->note_cells;
    case CP_EV_NOTE_SHARE_TO_AGENT:
        return w->screen == CP_SCREEN_NOTE && w->qjs == CP_QJS_NONE;
    case CP_EV_TOGGLE_PROBE:
        return ev.arg0 ? (w->probes_active < CP_MAX_PROBES) : (w->probes_active > 0);
    case CP_EV_ZCLAW_START_TLS: {
        if (!w->wifi_connected || w->tls_active) {
            return false;
        }
        cp_world_t next = *w;
        next.tls_active = true;
        next = apply_yield(next);
        return cp_dram_used_kb(&next) <= CP_DRAM_LIMIT_KB;
    }
    case CP_EV_ZCLAW_FINISH_TLS:
        return w->tls_active && w->qjs != CP_QJS_AGENT;
    case CP_EV_QJS_START: {
        cp_qjs_owner_t owner = (cp_qjs_owner_t)ev.arg0;
        if (w->qjs != CP_QJS_NONE || owner <= CP_QJS_NONE || owner > CP_QJS_DIAGNOSTIC) {
            return false;
        }
        if (owner == CP_QJS_NOTE && w->screen != CP_SCREEN_NOTE) {
            return false;
        }
        if (owner == CP_QJS_PROBE && w->probes_active <= 0) {
            return false;
        }
        if (owner == CP_QJS_AGENT && !w->tls_active) {
            return false;
        }
        cp_world_t next = *w;
        next.qjs = owner;
        next = apply_yield(next);
        return cp_dram_used_kb(&next) <= CP_DRAM_LIMIT_KB;
    }
    case CP_EV_QJS_FINISH:
        return w->qjs != CP_QJS_NONE;
    case CP_EV_ATTEMPT_PIN:
        return w->qjs != CP_QJS_NONE;
    default:
        return false;
    }
}

bool cp_apply(cp_world_t *w, cp_event_t ev) {
    if (!cp_can(w, ev)) {
        return false;
    }
    switch (ev.kind) {
    case CP_EV_OPEN_AGENT:
        w->screen = CP_SCREEN_AGENT;
        w->return_to_agent = false;
        return true;
    case CP_EV_OPEN_NOTE:
        w->return_to_agent = (w->screen == CP_SCREEN_AGENT);
        w->screen = CP_SCREEN_NOTE;
        return true;
    case CP_EV_OPEN_EPUB:
        w->screen = CP_SCREEN_EPUB;
        *w = apply_yield(*w);
        return true;
    case CP_EV_OPEN_HW:
        w->screen = CP_SCREEN_HW;
        return true;
    case CP_EV_TOGGLE_SIGNAGE:
        if (w->screen == CP_SCREEN_SIGNAGE) {
            w->screen = CP_SCREEN_HOME;
            *w = release_yield_if_idle(*w);
        } else {
            w->screen = CP_SCREEN_SIGNAGE;
            *w = apply_yield(*w);
        }
        return true;
    case CP_EV_GO_BACK:
        if (w->screen == CP_SCREEN_NOTE && w->return_to_agent) {
            w->screen = CP_SCREEN_AGENT;
            w->return_to_agent = false;
            w->notify = CP_NOTIFY_OK;
        } else {
            w->screen = CP_SCREEN_HOME;
            w->return_to_agent = false;
            *w = release_yield_if_idle(*w);
        }
        return true;
    case CP_EV_TOGGLE_EXT_LCD:
        if (w->ext_lcd) {
            w->ext_lcd = false;
        } else {
            w->ext_lcd = true;
            *w = apply_yield(*w);
        }
        return true;
    case CP_EV_MUSIC_PLAY:
        w->music = CP_MUSIC_PLAYING;
        return true;
    case CP_EV_MUSIC_STOP:
        w->music = CP_MUSIC_STOPPED;
        return true;
    case CP_EV_TOGGLE_MUSIC_HUD:
        w->music_hud = !w->music_hud;
        return true;
    case CP_EV_BEGIN_SETTING_EDIT:
        w->setting_edit = (cp_setting_edit_t)ev.arg0;
        w->preview_value = w->saved_value;
        return true;
    case CP_EV_PREVIEW_SETTING:
        w->preview_value = ev.arg0;
        return true;
    case CP_EV_COMMIT_SETTING:
        w->setting_edit = CP_EDIT_NONE;
        w->saved_value = w->preview_value;
        w->notify = CP_NOTIFY_OK;
        return true;
    case CP_EV_CANCEL_SETTING:
        w->setting_edit = CP_EDIT_NONE;
        w->preview_value = w->saved_value;
        return true;
    case CP_EV_SET_WIFI:
        w->wifi_on = (ev.arg0 != 0);
        w->wifi_connected = w->wifi_on;
        if (w->wifi_on) {
            *w = apply_yield(*w);
        }
        return true;
    case CP_EV_SET_SCENE:
        w->scene = (cp_bg_scene_t)ev.arg0;
        *w = apply_yield(*w);
        return true;
    case CP_EV_SET_GUARD:
        w->guard = (cp_guard_policy_t)ev.arg0;
        return true;
    case CP_EV_ADD_ENDPOINT:
        w->active_endpoint = w->endpoints_count;
        w->endpoints_count++;
        w->notify = CP_NOTIFY_OK;
        return true;
    case CP_EV_SELECT_ENDPOINT:
        w->active_endpoint = ev.arg0;
        return true;
    case CP_EV_DELETE_ENDPOINT:
        w->endpoints_count--;
        if (w->active_endpoint >= w->endpoints_count) {
            w->active_endpoint = w->endpoints_count - 1;
        }
        w->notify = CP_NOTIFY_WARN;
        return true;
    case CP_EV_NOTE_ADD_CELL:
        w->note_cursor = w->note_cells;
        w->note_cells++;
        return true;
    case CP_EV_NOTE_MOVE_CELL:
        w->note_cursor += ev.arg0;
        return true;
    case CP_EV_NOTE_SHARE_TO_AGENT:
        w->screen = CP_SCREEN_AGENT;
        w->return_to_agent = false;
        w->notify = CP_NOTIFY_OK;
        return true;
    case CP_EV_TOGGLE_PROBE:
        w->probes_active += ev.arg0 ? 1 : -1;
        return true;
    case CP_EV_ZCLAW_START_TLS:
        w->tls_active = true;
        *w = apply_yield(*w);
        return true;
    case CP_EV_ZCLAW_FINISH_TLS:
        w->tls_active = false;
        *w = release_yield_if_idle(*w);
        return true;
    case CP_EV_QJS_START:
        w->qjs = (cp_qjs_owner_t)ev.arg0;
        *w = apply_yield(*w);
        return true;
    case CP_EV_QJS_FINISH:
        if (w->qjs == CP_QJS_NOTE) {
            w->note_has_output = true;
        }
        w->qjs = CP_QJS_NONE;
        w->notify = ev.arg0 ? CP_NOTIFY_ERR : CP_NOTIFY_OK;
        *w = release_yield_if_idle(*w);
        return true;
    case CP_EV_ATTEMPT_PIN:
        if (!cp_pin_allowed(w->guard, (cp_pin_kind_t)ev.arg0, (cp_pin_op_t)ev.arg1)) {
            w->pin_blocked_count++;
            w->notify = CP_NOTIFY_ERR;
        }
        return true;
    default:
        return false;
    }
}

bool cp_safety_ok(const cp_world_t *w) {
    if (cp_dram_used_kb(w) > CP_DRAM_LIMIT_KB) {
        return false;
    }
    if (w->wifi_connected && !w->wifi_on) {
        return false;
    }
    if (w->tls_active && !w->wifi_connected) {
        return false;
    }
    if (w->endpoints_count < 1 || w->endpoints_count > CP_MAX_ENDPOINTS) {
        return false;
    }
    if (w->active_endpoint < 0 || w->active_endpoint >= w->endpoints_count) {
        return false;
    }
    if (w->note_cells < 1 || w->note_cursor < 0 || w->note_cursor >= w->note_cells) {
        return false;
    }
    if (w->probes_active < 0 || w->probes_active > CP_MAX_PROBES) {
        return false;
    }
    if (w->setting_edit != CP_EDIT_NONE && w->screen != CP_SCREEN_HOME &&
        !(w->setting_edit == CP_EDIT_PICKING && w->screen == CP_SCREEN_SIGNAGE)) {
        return false;
    }
    if (w->return_to_agent && w->screen != CP_SCREEN_NOTE) {
        return false;
    }
    if (w->music == CP_MUSIC_YIELDED && !w->tls_active && w->qjs == CP_QJS_NONE) {
        return false;
    }
    if (is_quiet_screen(w->screen) && cp_avatar_pose(w) != CP_AVATAR_PEEK) {
        return false;
    }
    return true;
}
