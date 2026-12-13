#include "cp_audio_output.h"

#include "sdkconfig.h"

#ifndef CONFIG_CLAWPUTER_QEMU
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static i2s_chan_handle_t output;
static i2c_master_dev_handle_t codec;
static uint32_t sample_rate;
static bool output_enabled;

static void stop_channel(void) {
    if (codec) {
        const uint8_t mute[] = {0x32, 0x00};
        i2c_master_transmit(codec, mute, sizeof(mute), 5);
    }
    if (output) {
        if (output_enabled) {
            i2s_channel_disable(output);
        }
        i2s_del_channel(output);
        output = NULL;
    }
    output_enabled = false;
    sample_rate = 0;
}

void cp_audio_output_stop(void) {
    stop_channel();
    if (codec) {
        i2c_master_bus_rm_device(codec);
        codec = NULL;
    }
}

esp_err_t cp_audio_output_prepare(void) {
    i2c_master_bus_handle_t bus;
    esp_err_t err = i2c_master_get_bus_handle(I2C_NUM_0, &bus);
    if (err != ESP_OK) {
        return err;
    }
    const i2c_device_config_t dev = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = 0x18,
        .scl_speed_hz = 100000,
    };
    return i2c_master_bus_add_device(bus, &dev, &codec);
}

static esp_err_t open_output(uint32_t rate) {
    if (!codec) {
        return ESP_ERR_INVALID_STATE;
    }
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    channel.dma_desc_num = CP_AUDIO_OUTPUT_DMA_DESCRIPTORS;
    channel.dma_frame_num = CP_AUDIO_OUTPUT_DMA_FRAMES_PER_DESCRIPTOR;
    channel.auto_clear = true;
    esp_err_t err = i2s_new_channel(&channel, &output, NULL);
    if (err != ESP_OK) {
        return err;
    }
    const i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(rate),
        .slot_cfg =
            I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = I2S_GPIO_UNUSED,
                     .bclk = GPIO_NUM_41,
                     .ws = GPIO_NUM_43,
                     .dout = GPIO_NUM_42,
                     .din = I2S_GPIO_UNUSED},
    };
    err = i2s_channel_init_std_mode(output, &config);
    if (err != ESP_OK) {
        return err;
    }
    err = i2s_channel_enable(output);
    if (err != ESP_OK) {
        return err;
    }
    output_enabled = true;
    // Cardputer ADV ES8311 playback sequence, as used by the PocketJS board HAL.
    static const uint8_t registers[][2] = {
        {0x00, 0x80}, {0x01, 0xb5}, {0x02, 0x18}, {0x0d, 0x01},
        {0x12, 0x00}, {0x13, 0x10}, {0x32, 0xbf}, {0x37, 0x08},
    };
    for (size_t i = 0; i < sizeof(registers) / sizeof(registers[0]); i++) {
        err = i2c_master_transmit(codec, registers[i], sizeof(registers[i]), 10);
        if (err != ESP_OK) {
            return err;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    sample_rate = rate;
    return ESP_OK;
}

esp_err_t cp_audio_output_write(const int16_t *stereo, size_t frames, uint32_t rate) {
    if (rate != sample_rate) {
        if (output) {
            stop_channel();
        }
        esp_err_t err = open_output(rate);
        if (err != ESP_OK) {
            stop_channel();
            return err;
        }
    }
    size_t written;
    size_t bytes = frames * 2 * sizeof(*stereo);
    esp_err_t err = i2s_channel_write(output, stereo, bytes, &written, 80);
    return err == ESP_OK && written != bytes ? ESP_ERR_TIMEOUT : err;
}
#else
esp_err_t cp_audio_output_prepare(void) { return ESP_OK; }

esp_err_t cp_audio_output_write(const int16_t *stereo, size_t frames, uint32_t rate) {
    return stereo && frames && rate ? ESP_OK : ESP_ERR_INVALID_ARG;
}

void cp_audio_output_stop(void) {}
#endif
