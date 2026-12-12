#include "cp_endpoint_menu.h"

#include "nvs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PROFILE_VERSION = 1, NAME_CAP = 32, MODEL_CAP = 64, URL_CAP = 161, TOKEN_CAP = 257 };
enum { OPENAI, ANTHROPIC, PROTOCOLS };
enum { CLOSED, LIST, DETAIL, NAME, URL, MODEL, TOKEN, PROTOCOL, DELETE };
enum { ACTIVATE_ROW, URL_ROW, MODEL_ROW, TOKEN_ROW, PROTOCOL_ROW, DELETE_ROW };

typedef struct {
    char name[NAME_CAP];
    char url[URL_CAP];
    char model[MODEL_CAP];
    char token[TOKEN_CAP];
    uint8_t protocol;
    uint8_t builtin;
} profile_t;

typedef struct {
    uint8_t version;
    uint8_t count;
    uint8_t active;
    profile_t profiles[CP_MAX_ENDPOINTS];
} profiles_t;

static const profiles_t defaults = {
    .version = PROFILE_VERSION,
    .count = 4,
    .profiles =
        {
            {.name = "Anthropic",
             .url = "https://api.anthropic.com/v1/messages",
             .model = "claude-opus-5-5",
             .protocol = ANTHROPIC,
             .builtin = true},
            {.name = "OpenAI",
             .url = "https://api.openai.com/v1/chat/completions",
             .model = "gpt-5.4",
             .builtin = true},
            {.name = "OpenRouter",
             .url = "https://openrouter.ai/api/v1/chat/completions",
             .model = "openrouter/auto",
             .builtin = true},
            {.name = "Home Ollama",
             .url = "http://192.168.1.10:11434/v1/chat/completions",
             .model = "qwen3:8b"},
        },
};
static const char *const protocols[] = {"OPENAI COMPATIBLE", "ANTHROPIC"};
static profiles_t saved;
static profile_t draft;
static unsigned page;
static unsigned list_row;
static unsigned detail_row;
static unsigned selected;
static bool creating;
static unsigned proposed_protocol;
static char input[TOKEN_CAP];
static size_t input_len;
static bool input_overflow;
static const char *status;

static bool valid_url(const char *url) {
    size_t prefix = strncmp(url, "https://", 8) == 0 ? 8 : strncmp(url, "http://", 7) == 0 ? 7 : 0;
    if (!prefix || strpbrk(url, " \t\r\n")) {
        return false;
    }
    const char *authority = url + prefix;
    size_t authority_len = strcspn(authority, "/?#");
    return authority_len > 0 && !memchr(authority, '@', authority_len);
}

static bool valid_profiles(const profiles_t *data) {
    if (data->version != PROFILE_VERSION || !data->count || data->count > CP_MAX_ENDPOINTS ||
        data->active >= data->count) {
        return false;
    }
    for (unsigned i = 0; i < data->count; i++) {
        const profile_t *p = &data->profiles[i];
        if (!memchr(p->name, '\0', sizeof(p->name)) || !p->name[0] ||
            !memchr(p->url, '\0', sizeof(p->url)) || !valid_url(p->url) ||
            !memchr(p->model, '\0', sizeof(p->model)) || !p->model[0] ||
            !memchr(p->token, '\0', sizeof(p->token)) || p->protocol >= PROTOCOLS ||
            p->builtin > 1) {
            return false;
        }
    }
    return true;
}

bool cp_endpoint_menu_visible(void) { return page != CLOSED; }

bool cp_endpoint_menu_text(void) { return page >= NAME && page <= TOKEN; }

static const char *masked_token(const profile_t *p) { return p->token[0] ? "********" : "NOT SET"; }

static const char *const edit_titles[] = {
    [NAME] = "NEW ENDPOINT NAME",
    [URL] = "ENDPOINT URL",
    [MODEL] = "MODEL",
    [TOKEN] = "API TOKEN",
};

static void add_row(cp_ui_menu_t *view, const char *label, const char *detail, bool focused) {
    cp_ui_menu_row_t *row = &view->row[view->rows++];
    snprintf(row->name, sizeof(row->name), "%s", label);
    snprintf(row->detail, sizeof(row->detail), "%s", detail);
    row->selected = focused;
}

static void refresh(void) {
    cp_ui_menu_t view = {.visible = cp_endpoint_menu_visible(), .prompt = cp_endpoint_menu_text()};
    const char *full_value = "";
    if (page == LIST) {
        snprintf(view.title, sizeof(view.title), "AI / ZCLAW / ENDPOINTS");
        unsigned first = list_row < CP_UI_MENU_ROWS ? 0 : list_row - CP_UI_MENU_ROWS + 1;
        for (unsigned i = first; i <= saved.count && view.rows < CP_UI_MENU_ROWS; i++) {
            if (i == 0) {
                add_row(&view, "+ ADD ENDPOINT", "NAME / URL / MODEL", i == list_row);
            } else {
                const profile_t *p = &saved.profiles[i - 1];
                char name[34];
                snprintf(name, sizeof(name), "%c %.31s", i - 1 == saved.active ? '*' : ' ',
                         p->name);
                add_row(&view, name, p->model, i == list_row);
            }
        }
    } else if (page == DETAIL) {
        const profile_t *p = &saved.profiles[selected];
        snprintf(view.title, sizeof(view.title), "%.23s", p->name);
        const char *const labels[] = {
            selected == saved.active ? "* ACTIVE" : "SET AS ACTIVE",
            "URL",
            "MODEL",
            "API TOKEN",
            "PROTOCOL",
            "DELETE ENDPOINT",
        };
        const char *const values[] = {
            p->name, p->url, p->model, masked_token(p), protocols[p->protocol], "REMOVE PROFILE",
        };
        full_value = values[detail_row];
        unsigned first = detail_row < CP_UI_MENU_ROWS ? 0 : detail_row - CP_UI_MENU_ROWS + 1;
        unsigned count = p->builtin ? DELETE_ROW : DELETE_ROW + 1;
        for (unsigned i = first; i < count && view.rows < CP_UI_MENU_ROWS; i++) {
            add_row(&view, labels[i], values[i], i == detail_row);
        }
    } else if (page == PROTOCOL) {
        snprintf(view.title, sizeof(view.title), "PROTOCOL");
        for (unsigned i = 0; i < PROTOCOLS; i++) {
            add_row(&view, protocols[i], i == draft.protocol ? "CURRENT" : "",
                    i == proposed_protocol);
        }
    } else if (page == DELETE) {
        snprintf(view.title, sizeof(view.title), "DELETE ENDPOINT?");
        add_row(&view, saved.profiles[selected].name, "ENTER:DELETE  ESC:CANCEL", true);
    } else if (view.prompt) {
        snprintf(view.title, sizeof(view.title), "%s", edit_titles[page]);
        if (page == TOKEN) {
            full_value = input_len ? "********" : "";
            snprintf(view.field, sizeof(view.field), "%s", full_value);
            snprintf(view.status, sizeof(view.status), "ENTER:SAVE / EMPTY:CLEAR");
        } else {
            full_value = input;
            size_t offset =
                input_len >= sizeof(view.field) ? input_len - sizeof(view.field) + 1 : 0;
            snprintf(view.field, sizeof(view.field), "%s", input + offset);
            snprintf(view.status, sizeof(view.status), "ENTER:%s  ESC:CANCEL",
                     creating && page != MODEL ? "NEXT" : "SAVE");
        }
    }
    if (status) {
        snprintf(view.status, sizeof(view.status), "%s", status);
    }
    cp_ui_endpoints_t endpoints = {.menu = view};
    snprintf(endpoints.active_name, sizeof(endpoints.active_name), "%s",
             saved.profiles[saved.active].name);
    snprintf(endpoints.selected_value, sizeof(endpoints.selected_value), "%.*s",
             (int)sizeof(endpoints.selected_value) - 1, full_value);
    cp_ui_sync_endpoints(&endpoints);
}

static void clear_input(void) {
    explicit_bzero(input, sizeof(input));
    input_len = 0;
    input_overflow = false;
}

static void clear_draft(void) {
    clear_input();
    explicit_bzero(&draft, sizeof(draft));
    creating = false;
}

void cp_endpoint_menu_close(void) {
    clear_draft();
    page = CLOSED;
    status = NULL;
    refresh();
}

void cp_endpoint_menu_load(cp_world_t *world) {
    nvs_handle_t handle;
    bool loaded = false;
    if (nvs_open("cp_endpoints", NVS_READONLY, &handle) == ESP_OK) {
        size_t size = sizeof(saved);
        loaded = nvs_get_blob(handle, "profiles", &saved, &size) == ESP_OK &&
                 size == sizeof(saved) && valid_profiles(&saved);
        nvs_close(handle);
    }
    if (!loaded) {
        saved = defaults;
    }
    world->endpoints_count = saved.count;
    world->active_endpoint = saved.active;
    cp_endpoint_menu_close();
}

static void storage_error(void) {
    status = "PROFILE SAVE FAILED";
    cp_ui_notify(CP_NOTIFY_ERR, status);
}

static bool save(profiles_t *data, cp_world_t *world, const cp_world_t *next) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open("cp_endpoints", NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_blob(handle, "profiles", data, sizeof(*data));
        if (err == ESP_OK) {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    if (err != ESP_OK) {
        storage_error();
        return false;
    }
    saved = *data;
    *world = *next;
    return true;
}

static bool mutate(cp_world_t *world, cp_world_t next, cp_event_kind_t kind, unsigned index,
                   const profile_t *replacement) {
    if (kind != CP_EV_COMMIT_SETTING && !cp_apply(&next, (cp_event_t){kind, (int)index, 0})) {
        return false;
    }
    profiles_t *pending = malloc(sizeof(*pending));
    if (!pending) {
        storage_error();
        return false;
    }
    *pending = saved;
    if (replacement) {
        pending->profiles[index] = *replacement;
    }
    if (kind == CP_EV_DELETE_ENDPOINT) {
        // Core decrements the count. The editor can delete a profile anywhere in the list.
        int active = world->active_endpoint;
        if ((int)index < active || ((int)index == active && active >= next.endpoints_count)) {
            active--;
        }
        cp_apply(&next, (cp_event_t){CP_EV_SELECT_ENDPOINT, active, 0});
        memmove(&pending->profiles[index], &pending->profiles[index + 1],
                ((unsigned)next.endpoints_count - index) * sizeof(profile_t));
        memset(&pending->profiles[next.endpoints_count], 0, sizeof(profile_t));
    }
    pending->count = (uint8_t)next.endpoints_count;
    pending->active = (uint8_t)next.active_endpoint;
    bool ok = save(pending, world, &next);
    explicit_bzero(pending, sizeof(*pending));
    free(pending);
    if (ok) {
        cp_ui_notify(CP_NOTIFY_OK, kind == CP_EV_DELETE_ENDPOINT   ? "ENDPOINT DELETED"
                                   : kind == CP_EV_SELECT_ENDPOINT ? "ENDPOINT ACTIVE"
                                                                   : "PROFILE SAVED");
    }
    return ok;
}

bool cp_endpoint_menu_event(cp_world_t *world, cp_event_t event) {
    if (cp_endpoint_menu_visible()) {
        return false;
    }
    bool ok;
    if (event.kind == CP_EV_ADD_ENDPOINT) {
        profile_t profile = {.url = "http://localhost/v1/chat/completions", .model = "default"};
        snprintf(profile.name, sizeof(profile.name), "Endpoint %d", world->endpoints_count + 1);
        ok = mutate(world, *world, event.kind, (unsigned)world->endpoints_count, &profile);
    } else {
        unsigned index =
            event.kind == CP_EV_DELETE_ENDPOINT ? saved.count - 1u : (unsigned)event.arg0;
        ok = mutate(world, *world, event.kind, index, NULL);
    }
    refresh();
    return ok;
}

void cp_endpoint_menu_open(const cp_world_t *world) {
    if (world->setting_edit == CP_EDIT_NONE) {
        page = LIST;
        list_row = 0;
        status = NULL;
        refresh();
    }
}

static void begin_input(unsigned field, const char *value) {
    clear_input();
    page = field;
    input_len = strlen(value);
    memcpy(input, value, input_len + 1);
}

static bool begin_edit(cp_world_t *world, unsigned field) {
    cp_setting_edit_t mode = field == PROTOCOL ? CP_EDIT_PICKING : CP_EDIT_TEXT;
    if (!cp_apply(world, (cp_event_t){CP_EV_BEGIN_SETTING_EDIT, mode, 0})) {
        return false;
    }
    creating = field == NAME;
    draft = creating ? (profile_t){0} : saved.profiles[selected];
    if (field == PROTOCOL) {
        page = PROTOCOL;
        proposed_protocol = draft.protocol;
        cp_apply(world, (cp_event_t){CP_EV_PREVIEW_SETTING, draft.protocol, 0});
    } else {
        begin_input(field, field == URL ? draft.url : field == MODEL ? draft.model : "");
    }
    return true;
}

static bool finish_edit(cp_world_t *world) {
    cp_world_t next = *world;
    if (!cp_apply(&next, (cp_event_t){CP_EV_COMMIT_SETTING, 0, 0})) {
        return false;
    }
    unsigned index = creating ? saved.count : selected;
    if (!mutate(world, next, creating ? CP_EV_ADD_ENDPOINT : CP_EV_COMMIT_SETTING, index, &draft)) {
        return false;
    }
    selected = index;
    if (creating) {
        detail_row = 0;
    }
    list_row = index + 1;
    page = DETAIL;
    clear_draft();
    return true;
}

static size_t input_capacity(void) {
    switch (page) {
    case NAME:
        return sizeof(draft.name);
    case URL:
        return sizeof(draft.url);
    case MODEL:
        return sizeof(draft.model);
    default:
        return sizeof(draft.token);
    }
}

static bool save_input(cp_world_t *world) {
    if (input_overflow) {
        status = "INPUT LIMIT / BACKSPACE";
        return true;
    }
    if ((page != TOKEN && !input_len) || (page == URL && !valid_url(input))) {
        status = page == URL ? "ENTER HTTP OR HTTPS URL" : "VALUE REQUIRED";
        return true;
    }
    char *field = page == NAME    ? draft.name
                  : page == URL   ? draft.url
                  : page == MODEL ? draft.model
                                  : draft.token;
    memset(field, 0, input_capacity());
    memcpy(field, input, input_len);
    if (creating && page == NAME) {
        begin_input(URL, "https://");
    } else if (creating && page == URL) {
        begin_input(MODEL, "");
    } else {
        finish_edit(world);
    }
    return true;
}

static bool edit_input(cp_world_t *world, cp_key_event_t event) {
    if (event.text) {
        if (input_len + 1 < input_capacity()) {
            input[input_len++] = event.text;
            input[input_len] = '\0';
        } else {
            input_overflow = true;
            status = "INPUT LIMIT / BACKSPACE";
        }
    } else if (event.key == CP_KEY_ERASE) {
        input_overflow = false;
        if (input_len) {
            input[--input_len] = '\0';
        }
    } else if (event.key == CP_KEY_ENTER) {
        return save_input(world);
    } else {
        return false;
    }
    return true;
}

static bool navigate(cp_world_t *world, cp_key_t key) {
    if (key != CP_KEY_UP && key != CP_KEY_DOWN && key != CP_KEY_ENTER) {
        return false;
    }
    unsigned rows = page == LIST                       ? saved.count + 1
                    : saved.profiles[selected].builtin ? DELETE_ROW
                                                       : DELETE_ROW + 1;
    unsigned *row = page == LIST ? &list_row : &detail_row;
    if (key != CP_KEY_ENTER) {
        *row = (*row + (key == CP_KEY_UP ? rows - 1 : 1)) % rows;
        return true;
    }
    if (page == LIST) {
        if (list_row == 0) {
            if (saved.count == CP_MAX_ENDPOINTS) {
                status = "ENDPOINT LIMIT REACHED";
                return true;
            }
            return begin_edit(world, NAME);
        }
        selected = list_row - 1;
        detail_row = ACTIVATE_ROW;
        page = DETAIL;
        return true;
    }
    switch (detail_row) {
    case ACTIVATE_ROW:
        if (selected != saved.active) {
            mutate(world, *world, CP_EV_SELECT_ENDPOINT, selected, NULL);
        }
        return true;
    case URL_ROW:
        return begin_edit(world, URL);
    case MODEL_ROW:
        return begin_edit(world, MODEL);
    case TOKEN_ROW:
        return begin_edit(world, TOKEN);
    case PROTOCOL_ROW:
        return begin_edit(world, PROTOCOL);
    case DELETE_ROW:
        page = DELETE;
        return true;
    default:
        return false;
    }
}

bool cp_endpoint_menu_key(cp_world_t *world, cp_key_event_t event) {
    cp_key_t key = event.key;
    status = NULL;
    bool handled = true;
    bool text = cp_endpoint_menu_text();
    if ((key == CP_KEY_BACK && (!text || !event.text)) || (key == CP_KEY_LEFT && !text)) {
        if (page == LIST) {
            cp_endpoint_menu_close();
            return true;
        }
        if (world->setting_edit != CP_EDIT_NONE) {
            cp_apply(world, (cp_event_t){CP_EV_CANCEL_SETTING, 0, 0});
        }
        page = creating || page == DETAIL ? LIST : DETAIL;
        clear_draft();
    } else if (text) {
        handled = edit_input(world, event);
    } else if (page == PROTOCOL) {
        if (key == CP_KEY_UP || key == CP_KEY_DOWN) {
            proposed_protocol = (proposed_protocol + 1) % PROTOCOLS;
            cp_apply(world, (cp_event_t){CP_EV_PREVIEW_SETTING, (int)proposed_protocol, 0});
        } else if (key == CP_KEY_ENTER) {
            draft.protocol = (uint8_t)proposed_protocol;
            finish_edit(world);
        } else {
            handled = false;
        }
    } else if (page == DELETE && key == CP_KEY_ENTER) {
        if (saved.count == 1) {
            status = "KEEP AT LEAST ONE ENDPOINT";
        } else if (mutate(world, *world, CP_EV_DELETE_ENDPOINT, selected, NULL)) {
            page = LIST;
            if (list_row > saved.count) {
                list_row = saved.count;
            }
        }
    } else if (page == LIST || page == DETAIL) {
        handled = navigate(world, key);
    } else {
        handled = false;
    }
    if (handled) {
        refresh();
    }
    return handled;
}
