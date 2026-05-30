/*
 * audio_hal.h — Audio hardware abstraction
 *
 * Initialises the ES8311 codec + I2S via the BSP and exposes a
 * codec-dev handle for raw PCM writes.
 */
#pragma once

#include "esp_err.h"
#include "esp_codec_dev.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Initialise I2S + ES8311 codec via the Box-3 BSP. */
esp_err_t audio_hal_init(void);

/** Get the codec device handle (for esp_codec_dev_write). */
esp_codec_dev_handle_t audio_hal_get_codec(void);

/** Set speaker volume (0–100). */
esp_err_t audio_hal_set_volume(int volume_percent);

#ifdef __cplusplus
}
#endif
