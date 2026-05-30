/*
 * audio_hal.c — Audio hardware abstraction (ESP32-S3-Box-3)
 *
 * Uses the BSP to bring up the ES8311 codec over I2C and the I2S
 * channel.  After init the synth engine can write raw PCM via
 * esp_codec_dev_write().
 */

#include "audio_hal.h"
#include "bsp/esp-box-3.h"
#include "esp_log.h"
#include "esp_check.h"

static const char *TAG = "audio_hal";

static esp_codec_dev_handle_t s_codec_dev = NULL;

/* ── Public API ───────────────────────────────────────────────── */

esp_err_t audio_hal_init(void)
{
    if (s_codec_dev != NULL) {
        ESP_LOGW(TAG, "Audio already initialised");
        return ESP_OK;
    }

    /*
     * The BSP function initialises:
     *   - I2C communication with the ES8311
     *   - I2S channel (std mode, Philips format)
     *   - Power-amplifier enable GPIO (PA_CTRL / GPIO 46)
     *
     * NOTE: If this function signature differs in your BSP version,
     *       check the header  bsp/esp-box-3.h  for the correct API.
     *       Some versions use  bsp_audio_codec_speaker_init(void)
     *       without a config argument.
     */
    s_codec_dev = bsp_audio_codec_speaker_init();
    ESP_RETURN_ON_FALSE(s_codec_dev != NULL, ESP_FAIL, TAG,
                        "Failed to init speaker codec");

    /* Open the codec for playback: 44.1 kHz / 16-bit / mono */
    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .channel         = 1,
        .sample_rate     = 44100,
    };
    ESP_RETURN_ON_ERROR(esp_codec_dev_open(s_codec_dev, &fs),
                        TAG, "Failed to open codec");

    /* Default volume — keep moderate to protect the small speaker */
    ESP_RETURN_ON_ERROR(esp_codec_dev_set_out_vol(s_codec_dev, 70),
                        TAG, "Failed to set volume");

    ESP_LOGI(TAG, "Audio initialised: 44100 Hz / 16-bit / mono, vol 70%%");
    return ESP_OK;
}

esp_codec_dev_handle_t audio_hal_get_codec(void)
{
    return s_codec_dev;
}

esp_err_t audio_hal_set_volume(int volume_percent)
{
    if (s_codec_dev == NULL) return ESP_ERR_INVALID_STATE;
    if (volume_percent < 0)   volume_percent = 0;
    if (volume_percent > 100) volume_percent = 100;
    return esp_codec_dev_set_out_vol(s_codec_dev, volume_percent);
}
