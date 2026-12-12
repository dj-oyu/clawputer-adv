#include "cp_wifi_menu.h"

#include "cp_net.h"
#include "esp_timer.h"
#include "nvs.h"

#include <stdio.h>
#include <string.h>

enum {
    WIFI_CLOSED,
    WIFI_MENU,
    WIFI_RADIO,
    WIFI_SCANNING,
    WIFI_AP_LIST,
    WIFI_SSID,
    WIFI_PASSWORD,
    WIFI_JOINING,
    WIFI_FORGET,
};
enum { WIFI_RADIO_ITEM, WIFI_SCAN_ITEM, WIFI_MANUAL_ITEM, WIFI_FORGET_ITEM, WIFI_MENU_COUNT };
enum { JOIN_NONE, JOIN_MANUAL, JOIN_SAVED };
enum { WIFI_JOIN_TIMEOUT_MS = 15000, WIFI_SETTINGS_VERSION = 1 };

typedef struct {
    uint8_t version;
    uint8_t radio_on;
    char ssid[33];
    char password[65];
} wifi_settings_t;

static unsigned page;
static unsigned menu_row;
static unsigned ap_row;
static unsigned join_kind;
static bool radio_preview;
static bool manual;
static bool scan_pending;
static size_t ap_count;
static cp_wifi_ap_t aps[CP_UI_WIFI_AP_ROWS];
static char target[33];
static char connected_ssid[33];
static char input[65];
static char pending_password[65];
static wifi_settings_t saved = {.version = WIFI_SETTINGS_VERSION, .radio_on = true};
static size_t input_length;
static uint64_t join_deadline;
static uint64_t next_link_check;
static const char *status;

bool cp_wifi_remembered(void) { return saved.ssid[0] != '\0'; }

static bool store_wifi(bool on, const char *ssid, const char *password) {
    wifi_settings_t next = {.version = WIFI_SETTINGS_VERSION, .radio_on = on};
    snprintf(next.ssid, sizeof(next.ssid), "%s", ssid);
    snprintf(next.password, sizeof(next.password), "%s", password);
    if (memcmp(&next, &saved, sizeof(next)) == 0) {
        explicit_bzero(next.password, sizeof(next.password));
        return true;
    }
    nvs_handle_t handle;
    esp_err_t err = nvs_open("cp_wifi", NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_blob(handle, "station", &next, sizeof(next));
        if (err == ESP_OK) {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    if (err == ESP_OK) {
        saved = next;
    }
    explicit_bzero(next.password, sizeof(next.password));
    return err == ESP_OK;
}

static void load_wifi(void) {
    nvs_handle_t handle;
    if (nvs_open("cp_wifi", NVS_READONLY, &handle) == ESP_OK) {
        wifi_settings_t state;
        size_t size = sizeof(state);
        if (nvs_get_blob(handle, "station", &state, &size) == ESP_OK && size == sizeof(state) &&
            state.version == WIFI_SETTINGS_VERSION && state.radio_on <= 1 &&
            memchr(state.ssid, '\0', sizeof(state.ssid)) &&
            memchr(state.password, '\0', sizeof(state.password))) {
            saved = state;
        }
        explicit_bzero(state.password, sizeof(state.password));
        nvs_close(handle);
    }
}

static void clear_join(void) {
    join_kind = JOIN_NONE;
    explicit_bzero(pending_password, sizeof(pending_password));
}

static void start_saved_join(uint64_t now) {
    if (cp_wifi_remembered() && cp_net_connect(saved.ssid, saved.password) == ESP_OK) {
        memcpy(target, saved.ssid, sizeof(target));
        join_kind = JOIN_SAVED;
        join_deadline = now + WIFI_JOIN_TIMEOUT_MS;
    }
}

void cp_wifi_restore(cp_world_t *world, uint64_t now) {
    load_wifi();
    world->wifi_on = cp_net_set_radio(saved.radio_on != 0) == ESP_OK && saved.radio_on;
    world->wifi_connected = false;
    if (world->wifi_on) {
        start_saved_join(now);
    }
}

static void clear_input(void) {
    explicit_bzero(input, sizeof(input));
    input_length = 0;
}

bool cp_wifi_menu_visible(void) { return page != WIFI_CLOSED; }

bool cp_wifi_menu_text(void) { return page == WIFI_SSID || page == WIFI_PASSWORD; }

static void add_row(cp_ui_menu_t *view, const char *name, const char *detail, bool selected) {
    cp_ui_menu_row_t *row = &view->row[view->rows++];
    snprintf(row->name, sizeof(row->name), "%s", name);
    snprintf(row->detail, sizeof(row->detail), "%s", detail);
    row->selected = selected;
}

static void refresh(const cp_world_t *world) {
    cp_ui_wifi_t wifi = {0};
    cp_ui_menu_t *view = &wifi.menu;
    view->visible = cp_wifi_menu_visible();
    view->prompt = cp_wifi_menu_text();
    char address[16] = {0};
    if (page == WIFI_MENU || page == WIFI_AP_LIST) {
        bool has_ip = world->wifi_connected && cp_net_ip(address, sizeof(address));
        if (has_ip && connected_ssid[0]) {
            snprintf(wifi.link, sizeof(wifi.link), "%s  %s", connected_ssid, address);
        } else {
            const char *link = !world->wifi_on          ? "RADIO OFF / AIRPLANE"
                               : world->wifi_connected  ? "CONNECTED"
                               : join_kind != JOIN_NONE ? "CONNECTING"
                                                        : "NOT CONNECTED";
            snprintf(wifi.link, sizeof(wifi.link), "%s", link);
        }
    }
    if (status) {
        snprintf(view->status, sizeof(view->status), "%s", status);
    }
    switch (page) {
    case WIFI_MENU: {
        const char *radio = !world->wifi_on          ? "OFF / AIRPLANE"
                            : join_kind != JOIN_NONE ? "CONNECTING"
                                                     : "ON / IDLE";
        if (world->wifi_connected) {
            radio = address[0] ? address : "ON / CONNECTED";
        }
        snprintf(view->title, sizeof(view->title), "WI-FI");
        add_row(view, "RADIO", radio, menu_row == WIFI_RADIO_ITEM);
        const char *network = world->wifi_connected && connected_ssid[0] ? connected_ssid
                              : cp_wifi_remembered()                     ? saved.ssid
                                                                         : "2.4 GHZ";
        add_row(view, "SCAN NETWORKS", network, menu_row == WIFI_SCAN_ITEM);
        add_row(view, "MANUAL SSID", "TYPE NETWORK NAME", menu_row == WIFI_MANUAL_ITEM);
        if (cp_wifi_remembered()) {
            add_row(view, "FORGET NETWORK", saved.ssid, menu_row == WIFI_FORGET_ITEM);
        }
        break;
    }
    case WIFI_RADIO:
        snprintf(view->title, sizeof(view->title), "WI-FI RADIO");
        wifi.radio_preview =
            radio_preview ? CP_UI_WIFI_RADIO_PREVIEW_ON : CP_UI_WIFI_RADIO_PREVIEW_OFF;
        add_row(view, "ON", world->wifi_on ? "CURRENT" : "ENABLE WI-FI", radio_preview);
        add_row(view, "OFF", world->wifi_on ? "AIRPLANE MODE" : "CURRENT", !radio_preview);
        snprintf(view->status, sizeof(view->status), "ENTER:APPLY  ESC:CANCEL");
        break;
    case WIFI_SCANNING:
        snprintf(view->title, sizeof(view->title), "SCAN NETWORKS");
        snprintf(view->status, sizeof(view->status), "SCANNING 2.4 GHZ");
        break;
    case WIFI_AP_LIST: {
        snprintf(view->title, sizeof(view->title), "WI-FI / SCAN");
        wifi.show_scan = true;
        wifi.count = (uint8_t)ap_count;
        wifi.selected = (uint8_t)ap_row;
        for (unsigned i = 0; i < ap_count; i++) {
            memcpy(wifi.aps[i].ssid, aps[i].ssid, sizeof(wifi.aps[i].ssid));
            wifi.aps[i].rssi = aps[i].rssi;
            wifi.aps[i].secured = aps[i].secured;
        }
        unsigned start = ap_row < CP_UI_MENU_ROWS ? 0 : ap_row - CP_UI_MENU_ROWS + 1;
        for (unsigned i = start; i < ap_count && view->rows < CP_UI_MENU_ROWS; i++) {
            char detail[28];
            snprintf(detail, sizeof(detail), "%d DBM / %s", aps[i].rssi,
                     aps[i].secured ? "LOCKED" : "OPEN");
            add_row(view, aps[i].ssid, detail, i == ap_row);
        }
        break;
    }
    case WIFI_SSID:
        snprintf(view->title, sizeof(view->title), "MANUAL SSID");
        snprintf(view->field, sizeof(view->field), "%.32s", input);
        if (!status) {
            snprintf(view->status, sizeof(view->status), "ENTER:NEXT  ESC:CANCEL");
        }
        break;
    case WIFI_PASSWORD: {
        snprintf(view->title, sizeof(view->title), "WI-FI PASSWORD");
        size_t shown =
            input_length < sizeof(view->field) - 1 ? input_length : sizeof(view->field) - 1;
        memset(view->field, '*', shown);
        if (!status) {
            snprintf(view->status, sizeof(view->status), "ENTER:CONNECT  ESC:CANCEL");
        }
        break;
    }
    case WIFI_JOINING:
        snprintf(view->title, sizeof(view->title), "CONNECTING");
        add_row(view, target, "WAITING FOR NETWORK", false);
        break;
    case WIFI_FORGET:
        snprintf(view->title, sizeof(view->title), "FORGET NETWORK?");
        add_row(view, saved.ssid, "ENTER:FORGET  ESC:CANCEL", true);
        break;
    }
    cp_ui_sync_wifi(&wifi);
}

bool cp_wifi_apply_radio(cp_world_t *world, bool on) {
    if (on == world->wifi_on) {
        return cp_net_set_radio(on) == ESP_OK;
    }
    cp_world_t next = *world;
    if (!cp_apply(&next, (cp_event_t){CP_EV_SET_WIFI, on, 0}) || cp_net_set_radio(on) != ESP_OK) {
        cp_ui_notify(CP_NOTIFY_WARN, "WI-FI RADIO CHANGE FAILED");
        return false;
    }
    next.wifi_connected = cp_net_connected();
    *world = next;
    cp_ui_notify(CP_NOTIFY_OK, on ? "WI-FI RADIO ON" : "WI-FI RADIO OFF");
    if (!on) {
        scan_pending = false;
        clear_join();
        connected_ssid[0] = '\0';
        if (page != WIFI_CLOSED && page != WIFI_MENU && page != WIFI_RADIO) {
            page = WIFI_MENU;
            clear_input();
        }
    } else {
        start_saved_join((uint64_t)esp_timer_get_time() / 1000u);
    }
    if (cp_wifi_menu_visible()) {
        refresh(world);
    }
    return true;
}

void cp_wifi_menu_open(const cp_world_t *world) {
    page = WIFI_MENU;
    menu_row = WIFI_RADIO_ITEM;
    status = NULL;
    refresh(world);
}

void cp_wifi_menu_reset(void) {
    if (join_kind != JOIN_NONE) {
        cp_net_disconnect();
        clear_join();
    }
    clear_input();
    page = WIFI_CLOSED;
    status = NULL;
    cp_ui_sync_wifi(&(cp_ui_wifi_t){0});
}

static void back(const cp_world_t *world) {
    status = NULL;
    switch (page) {
    case WIFI_PASSWORD:
        clear_input();
        page = manual ? WIFI_SSID : WIFI_AP_LIST;
        if (manual) {
            input_length = strlen(target);
            memcpy(input, target, input_length + 1);
        }
        break;
    case WIFI_JOINING:
        cp_net_disconnect();
        clear_join();
        page = WIFI_MENU;
        break;
    case WIFI_MENU:
        page = WIFI_CLOSED;
        break;
    default:
        clear_input();
        page = WIFI_MENU;
        break;
    }
    refresh(world);
}

static void join(const cp_world_t *world, uint64_t now) {
    esp_err_t err = world->tls_active ? ESP_ERR_INVALID_STATE : cp_net_connect(target, input);
    if (err != ESP_OK) {
        status = "CONNECTION COULD NOT START";
        cp_ui_notify(CP_NOTIFY_ERR, "WI-FI CONNECTION COULD NOT START");
        page = WIFI_MENU;
    } else {
        memcpy(pending_password, input, input_length + 1);
        join_kind = JOIN_MANUAL;
        status = NULL;
        page = WIFI_JOINING;
        join_deadline = now + WIFI_JOIN_TIMEOUT_MS;
    }
    clear_input();
}

static void choose_menu_item(const cp_world_t *world) {
    status = NULL;
    if (menu_row == WIFI_RADIO_ITEM) {
        radio_preview = world->wifi_on;
        page = WIFI_RADIO;
    } else if (menu_row == WIFI_FORGET_ITEM) {
        page = WIFI_FORGET;
    } else if (!world->wifi_on) {
        status = "TURN RADIO ON TO CONNECT";
    } else if (menu_row == WIFI_SCAN_ITEM) {
        if (join_kind == JOIN_SAVED) {
            cp_net_disconnect();
            clear_join();
        }
        if (scan_pending || cp_net_scan_start() != ESP_OK) {
            status = "SCAN BUSY / TRY AGAIN";
            return;
        }
        scan_pending = true;
        page = WIFI_SCANNING;
    } else {
        if (join_kind == JOIN_SAVED) {
            cp_net_disconnect();
            clear_join();
        }
        manual = true;
        clear_input();
        page = WIFI_SSID;
    }
}

static bool edit_text(const cp_world_t *world, cp_key_event_t event, uint64_t now) {
    size_t limit = page == WIFI_SSID ? 32 : 64;
    if (event.text) {
        if (input_length < limit) {
            input[input_length++] = event.text;
            input[input_length] = '\0';
        }
    } else if (event.key == CP_KEY_ERASE) {
        if (input_length) {
            input[--input_length] = '\0';
        }
    } else if (event.key == CP_KEY_ENTER && page == WIFI_SSID && input_length) {
        memcpy(target, input, input_length + 1);
        clear_input();
        page = WIFI_PASSWORD;
    } else if (event.key == CP_KEY_ENTER && page == WIFI_PASSWORD) {
        if ((input_length && input_length < 8) || (!manual && !input_length)) {
            status = "ENTER 8+ CHARACTERS";
            refresh(world);
            return true;
        }
        join(world, now);
    } else {
        return false;
    }
    refresh(world);
    return true;
}

bool cp_wifi_menu_key(cp_world_t *world, cp_key_event_t event, uint64_t now) {
    cp_key_t key = event.key;
    if (!event.text && (key == CP_KEY_BACK || (key == CP_KEY_LEFT && !cp_wifi_menu_text()))) {
        back(world);
        return true;
    }
    if (cp_wifi_menu_text()) {
        if (key != CP_KEY_ENTER) {
            status = NULL;
        }
        return edit_text(world, event, now);
    }
    unsigned count =
        page == WIFI_MENU ? WIFI_MENU_COUNT - !cp_wifi_remembered() : (unsigned)ap_count;
    if (key == CP_KEY_UP || key == CP_KEY_DOWN) {
        if (page == WIFI_RADIO) {
            radio_preview = !radio_preview;
        } else if ((page == WIFI_MENU || page == WIFI_AP_LIST) && count) {
            unsigned *row = page == WIFI_MENU ? &menu_row : &ap_row;
            *row = (*row + (key == CP_KEY_UP ? count - 1 : 1)) % count;
        } else {
            return false;
        }
    } else if (key == CP_KEY_ENTER && page == WIFI_MENU) {
        choose_menu_item(world);
    } else if (key == CP_KEY_ENTER && page == WIFI_RADIO) {
        if (!cp_wifi_apply_radio(world, radio_preview)) {
            status = "RADIO CHANGE FAILED";
        } else if (!store_wifi(radio_preview, saved.ssid, saved.password)) {
            status = "RADIO SETTING NOT SAVED";
            cp_ui_notify(CP_NOTIFY_WARN, status);
        } else {
            status = NULL;
        }
        page = WIFI_MENU;
    } else if (key == CP_KEY_ENTER && page == WIFI_FORGET) {
        bool disconnect = join_kind == JOIN_SAVED || cp_net_link_matches(saved.ssid);
        if (disconnect && world->tls_active) {
            status = "WAIT FOR NETWORK REQUEST";
        } else if (!store_wifi(saved.radio_on, "", "")) {
            status = "CANNOT FORGET NETWORK";
            cp_ui_notify(CP_NOTIFY_WARN, status);
        } else {
            if (disconnect) {
                cp_net_disconnect();
                clear_join();
                connected_ssid[0] = '\0';
                world->wifi_connected = false;
            }
            menu_row = WIFI_RADIO_ITEM;
            page = WIFI_MENU;
            status = "NETWORK FORGOTTEN";
            cp_ui_notify(CP_NOTIFY_OK, "WI-FI NETWORK FORGOTTEN");
        }
    } else if (key == CP_KEY_ENTER && page == WIFI_AP_LIST && ap_count) {
        manual = false;
        snprintf(target, sizeof(target), "%s", aps[ap_row].ssid);
        clear_input();
        if (aps[ap_row].secured) {
            page = WIFI_PASSWORD;
        } else {
            join(world, now);
        }
    } else {
        return false;
    }
    refresh(world);
    return true;
}

bool cp_wifi_menu_poll(cp_world_t *world, uint64_t now) {
    if (scan_pending) {
        esp_err_t err = cp_net_scan_poll(aps, CP_UI_WIFI_AP_ROWS, &ap_count);
        if (err != ESP_ERR_NOT_FINISHED) {
            scan_pending = false;
            ap_row = 0;
            if (page == WIFI_SCANNING) {
                page = WIFI_AP_LIST;
                status = err != ESP_OK ? "SCAN FAILED" : ap_count ? NULL : "NO NETWORKS FOUND";
                if (status) {
                    cp_ui_notify(CP_NOTIFY_WARN, status);
                }
                refresh(world);
            }
        }
    }
    if (join_kind == JOIN_NONE && now < next_link_check) {
        return false;
    }
    next_link_check = now + 200;
    bool connected = world->wifi_on &&
                     (join_kind == JOIN_NONE ? cp_net_connected() : cp_net_link_matches(target));
    bool changed = !world->tls_active && world->wifi_connected != connected;
    if (changed) {
        world->wifi_connected = connected;
    }
    if (join_kind != JOIN_NONE && (connected || now >= join_deadline)) {
        if (connected) {
            memcpy(connected_ssid, target, strlen(target) + 1);
            bool remembered =
                join_kind != JOIN_MANUAL || store_wifi(saved.radio_on, target, pending_password);
            status = remembered ? "CONNECTED" : "CONNECTED / NOT SAVED";
            cp_ui_notify(remembered ? CP_NOTIFY_OK : CP_NOTIFY_WARN,
                         remembered ? "WI-FI CONNECTED" : "WI-FI CONNECTED / NOT SAVED");
        } else {
            cp_net_disconnect();
            status = "CONNECTION TIMED OUT";
            cp_ui_notify(CP_NOTIFY_ERR, "WI-FI CONNECTION TIMED OUT");
        }
        clear_join();
        if (page == WIFI_JOINING) {
            page = WIFI_MENU;
        }
        refresh(world);
    } else if (changed && cp_wifi_menu_visible()) {
        refresh(world);
    }
    if (changed && !connected && join_kind == JOIN_NONE) {
        cp_ui_notify(CP_NOTIFY_WARN, "WI-FI DISCONNECTED");
    }
    return changed;
}
