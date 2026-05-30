/*
 * usb_midi_host.h — USB Host MIDI driver
 *
 * Enumerates a USB MIDI device connected to the ESP32-S3's USB-C
 * port (OTG Host mode) and forwards Note On / Note Off events to
 * a FreeRTOS queue.
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── MIDI note event ──────────────────────────────────────────── */

typedef struct {
    uint8_t note;       /* MIDI note number 0-127                 */
    uint8_t velocity;   /* 0 = note-off, 1-127 = note-on          */
    uint8_t channel;    /* MIDI channel 0-15                       */
} midi_note_event_t;

/* ── API ──────────────────────────────────────────────────────── */

/**
 * Start the USB Host stack and begin scanning for MIDI devices.
 *
 * When a Note On/Off message is received from the keyboard, a
 * midi_note_event_t is pushed to @p note_event_queue.
 *
 * Creates two FreeRTOS tasks (daemon + client) on Core 0.
 */
esp_err_t usb_midi_host_init(QueueHandle_t note_event_queue);

#ifdef __cplusplus
}
#endif
