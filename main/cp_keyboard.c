#include "cp_keyboard.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"

enum {
    TCA8418_CFG = 0x01,
    TCA8418_INT_STAT = 0x02,
    TCA8418_EVENT_COUNT = 0x03,
    TCA8418_EVENT = 0x04,
    TCA8418_KP_GPIO1 = 0x1d,
    TCA8418_OVERFLOW = 0x08,
    TCA8418_TIMEOUT_MS = 5,
    KEYBOARD_INT = GPIO_NUM_11,
};

static i2c_master_dev_handle_t keyboard;
static bool opt_held;
static bool fn_held;
static bool shift_held;
static bool ctrl_held;
static unsigned quiet_polls;

static esp_err_t read_register(uint8_t reg, uint8_t *value) {
    return i2c_master_transmit_receive(keyboard, &reg, 1, value, 1, TCA8418_TIMEOUT_MS);
}

static esp_err_t write_register(uint8_t reg, uint8_t value) {
    const uint8_t tx[] = {reg, value};
    return i2c_master_transmit(keyboard, tx, sizeof(tx), TCA8418_TIMEOUT_MS);
}

esp_err_t cp_keyboard_init(void) {
    const gpio_config_t irq = {
        .pin_bit_mask = 1ULL << KEYBOARD_INT,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    esp_err_t err = gpio_config(&irq);
    if (err != ESP_OK) {
        return err;
    }
    const i2c_master_bus_config_t config = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = 8,
        .scl_io_num = 9,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    err = i2c_new_master_bus(&config, &bus);
    if (err != ESP_OK) {
        return err;
    }

    const i2c_device_config_t device = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = 0x34,
        .scl_speed_hz = 400000,
    };
    err = i2c_master_bus_add_device(bus, &device, &keyboard);
    if (err == ESP_OK) {
        // Register auto-increment, FIFO overflow reporting and active-low key IRQ.
        err = write_register(TCA8418_CFG, 0xa9);
    }
    if (err == ESP_OK) {
        // Seven electrical rows and eight columns, with hardware debounce enabled.
        const uint8_t matrix[] = {TCA8418_KP_GPIO1, 0x7f, 0xff, 0};
        err = i2c_master_transmit(keyboard, matrix, sizeof(matrix), TCA8418_TIMEOUT_MS);
    }
    if (err != ESP_OK) {
        if (keyboard) {
            i2c_master_bus_rm_device(keyboard);
            keyboard = NULL;
        }
        i2c_del_master_bus(bus);
        return err;
    }
    ESP_LOGI("keyboard", "TCA8418 ready");
    return ESP_OK;
}

static cp_key_event_t decode_key(uint8_t event) {
    static const char plain[4][15] = {
        "`1234567890-=\b",
        "\tqwertyuiop[]\\",
        "\0\0asdfghjkl;'\n",
        "\0\0\0zxcvbnm,./ ",
    };
    static const char shifted[4][15] = {
        "~!@#$%^&*()_+\b",
        "\tQWERTYUIOP{}|",
        "\0\0ASDFGHJKL:\"\n",
        "\0\0\0ZXCVBNM<>? ",
    };
    bool pressed = (event & 0x80) != 0;
    uint8_t code = event & 0x7f;
    if (code == 8) { // Opt
        opt_held = pressed;
    } else if (code == 3) { // Fn
        fn_held = pressed;
    } else if (code == 7) { // Shift
        shift_held = pressed;
    } else if (code == 4) { // Ctrl
        ctrl_held = pressed;
    }
    if (!pressed || code == 0 || code > 68) {
        return (cp_key_event_t){0};
    }
    unsigned electrical = code - 1u;
    unsigned electrical_col = electrical % 10u;
    if (electrical_col >= 8) {
        return (cp_key_event_t){0};
    }
    unsigned col = (electrical / 10u) * 2u + electrical_col / 4u;
    unsigned row = electrical_col % 4u;
    char ch = shift_held ? shifted[row][col] : plain[row][col];
    cp_key_t key = CP_KEY_NONE;
    // Electrical event numbers for the Cardputer ADV keycaps.
    switch (code) {
    case 1: // grave / Esc
        key = CP_KEY_BACK;
        break;
    case 2: // Tab
        key = CP_KEY_TAB;
        break;
    case 25: // 5 / F5
        key = fn_held ? CP_KEY_NOTE_RUN : CP_KEY_NONE;
        break;
    case 48: // M
        key = opt_held ? CP_KEY_MUSIC : CP_KEY_NONE;
        break;
    case 54: // comma / left
        key = ctrl_held ? CP_KEY_NOTE_HOME : CP_KEY_LEFT;
        break;
    case 57: // semicolon / up
        key = ctrl_held ? CP_KEY_NOTE_CELL_UP : CP_KEY_UP;
        break;
    case 58: // period / down
        key = ctrl_held ? CP_KEY_NOTE_CELL_DOWN : CP_KEY_DOWN;
        break;
    case 64: // slash / right
        key = ctrl_held ? CP_KEY_NOTE_END : CP_KEY_RIGHT;
        break;
    case 67: // Enter
        key = ctrl_held    ? CP_KEY_NOTE_RUN
              : fn_held    ? CP_KEY_FN_ENTER
              : shift_held ? CP_KEY_NOTE_RUN_NEXT
                           : CP_KEY_ENTER;
        break;
    case 65: // Backspace
        key = CP_KEY_ERASE;
        break;
    default:
        break;
    }
    if (opt_held && (ch == 'l' || ch == 'L')) {
        key = CP_KEY_EXT_LCD;
    }
    if (opt_held && (ch == 'p' || ch == 'P')) {
        key = CP_KEY_PC_NOTE;
    }
    if (opt_held && (ch == 'j' || ch == 'J')) {
        key = CP_KEY_NOTE_IME;
    }
    if (ctrl_held && (ch == 's' || ch == 'S')) {
        key = CP_KEY_NOTE_SAVE;
    }
    if (ctrl_held && (ch == 'n' || ch == 'N'))
        key = CP_KEY_NOTE_NEW;
    if (ctrl_held && (ch == 'i' || ch == 'I'))
        key = CP_KEY_NOTE_NAMES;
    if (ctrl_held && (ch == 'r' || ch == 'R'))
        key = CP_KEY_NOTE_RESET;
    char text = !fn_held && !opt_held && !ctrl_held && ch >= 32 && ch <= 126 ? ch : '\0';
    return (cp_key_event_t){key, text};
}

size_t cp_keyboard_poll(cp_key_event_t keys[CP_KEYBOARD_FIFO_SIZE]) {
    if (!keyboard || (gpio_get_level(KEYBOARD_INT) && ++quiet_polls < 10)) {
        return 0;
    }
    quiet_polls = 0;
    uint8_t status;
    uint8_t count;
    if (read_register(TCA8418_INT_STAT, &status) != ESP_OK ||
        read_register(TCA8418_EVENT_COUNT, &count) != ESP_OK) {
        return 0;
    }
    count &= 0x0f;
    bool overflow = (status & TCA8418_OVERFLOW) != 0;
    size_t used = 0;
    for (unsigned i = 0; i < count && i < CP_KEYBOARD_FIFO_SIZE; i++) {
        uint8_t event;
        if (read_register(TCA8418_EVENT, &event) != ESP_OK) {
            break;
        }
        if (!overflow) {
            cp_key_event_t key = decode_key(event);
            if (key.key != CP_KEY_NONE || key.text) {
                keys[used++] = key;
            }
        }
    }
    if (overflow) {
        opt_held = false;
        fn_held = false;
        shift_held = false;
        ctrl_held = false;
    }
    if (status) {
        write_register(TCA8418_INT_STAT, status);
    }
    return used;
}
