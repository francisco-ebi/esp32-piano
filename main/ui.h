/*
 * ui.h — LVGL touchscreen UI for chord selection
 *
 * Displays the current note/chord and provides a grid of
 * touchscreen buttons to select the chord quality.
 */
#pragma once

#include "esp_err.h"
#include "chord_engine.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Create the UI on the active LVGL display.
 *
 * MUST be called inside bsp_display_lock() / bsp_display_unlock().
 *
 * @param quality_queue  Queue to receive chord_quality_t values
 *                       when the user taps a chord button.
 */
esp_err_t ui_init(QueueHandle_t quality_queue, QueueHandle_t scale_queue, QueueHandle_t inversion_queue, QueueHandle_t arp_queue, QueueHandle_t key_queue);

/**
 * Update the displayed root note name (e.g. "C4").
 * Pass "---" to indicate no note is active.
 *
 * MUST be called inside bsp_display_lock() / bsp_display_unlock().
 */
void ui_update_note(const char *note_name);

/**
 * Update the full chord display (quality label + constituent notes).
 *
 * MUST be called inside bsp_display_lock() / bsp_display_unlock().
 */
void ui_update_chord(const chord_t *chord);

/**
 * Highlight a specific quality button (called when quality changes
 * from outside the UI, e.g. initial default).
 *
 * MUST be called inside bsp_display_lock() / bsp_display_unlock().
 */
void ui_set_active_quality(chord_quality_t quality);

/**
 * Update the status/error message display.
 *
 * MUST be called inside bsp_display_lock() / bsp_display_unlock().
 */
void ui_update_status(const char *status, bool is_error);

#ifdef __cplusplus
}
#endif
