/*
 * main.c — ESP32-S3-Box-3 MIDI Chord Generator
 *
 * Orchestrates all subsystems:
 *   1. BSP init (I2C, display, touch, LVGL)
 *   2. Audio HAL init (ES8311 codec)
 *   3. Synth engine init (wavetable, render task on Core 1)
 *   4. UI init (LVGL chord-selector screen)
 *   5. USB MIDI Host init (device enumeration + parsing)
 *   6. Main event loop (MIDI note queue + quality change queue)
 *
 * MIDI notes outside C4-B4 (60-71) are ignored.
 * A new note replaces the current chord (single-root polyphony).
 */

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_system.h"


#include "bsp/esp-box-3.h"

#include "chord_engine.h"
#include "audio_hal.h"
#include "synth_engine.h"
#include "usb_midi_host.h"
#include "ui.h"

static const char *TAG = "main";

/* ── Configuration ────────────────────────────────────────────── */

#define MIDI_NOTE_MIN   48      /* C3 */
#define MIDI_NOTE_MAX   83      /* B5 */
#define MIDI_QUEUE_LEN  16
#define QUALITY_QUEUE_LEN 4
#define SCALE_QUEUE_LEN   4

/* ── Application state ────────────────────────────────────────── */

static chord_quality_t s_current_quality   = CHORD_MAJOR;
static int             s_current_scale     = 0;   /* 0 = Chromatic */
static int             s_current_inversion = 0;   /* 0 = Root, 1 = 1st, 2 = 2nd, 3 = 3rd */
static uint8_t         s_current_root      = 0;
static uint8_t         s_current_key       = 0;   /* 0 = C, 1 = C#, etc. */
static bool            s_note_active       = false;

static QueueHandle_t   s_midi_queue        = NULL;
static QueueHandle_t   s_quality_queue     = NULL;
static QueueHandle_t   s_scale_queue       = NULL;
static QueueHandle_t   s_inversion_queue   = NULL;
static QueueHandle_t   s_arp_queue         = NULL;
static QueueHandle_t   s_key_queue         = NULL;

/* ── Event handlers ───────────────────────────────────────────── */

static void handle_note_on(uint8_t note)
{
    s_current_root = note;
    s_note_active  = true;

    chord_t chord = chord_build_quantized(note, s_current_quality, s_current_scale, s_current_key);
    chord_apply_inversion(&chord, s_current_inversion);
    synth_set_chord(&chord);

    bsp_display_lock(0);
    ui_update_note(midi_note_name(note, s_current_scale, s_current_key));
    ui_update_chord(&chord);
    bsp_display_unlock();

    ESP_LOGI(TAG, "Note ON: %s  → %s %s (Scale: %s)",
             midi_note_name(note, s_current_scale, s_current_key),
             midi_note_name(chord.notes[0], chord.scale_idx, s_current_key),
             chord_quality_name(chord.quality),
             s_scales[s_current_scale].name);
}

static void handle_note_off(uint8_t note)
{
    /* Only silence if the released note is the active root */
    if (note != s_current_root) return;

    s_note_active = false;
    synth_note_off();

    bsp_display_lock(0);
    ui_update_note("---");
    bsp_display_unlock();

    ESP_LOGI(TAG, "Note OFF: %s", midi_note_name(note, s_current_scale, s_current_key));
}

static void handle_quality_change(chord_quality_t quality)
{
    s_current_quality = quality;
    ESP_LOGI(TAG, "Quality → %s", chord_quality_name(quality));

    /* If a note is currently held, rebuild the chord immediately */
    if (s_note_active) {
        chord_t chord = chord_build_quantized(s_current_root, quality, s_current_scale, s_current_key);
        chord_apply_inversion(&chord, s_current_inversion);
        synth_set_chord(&chord);

        bsp_display_lock(0);
        ui_update_chord(&chord);
        bsp_display_unlock();
    }
}

static void handle_scale_change(int scale_idx)
{
    if (scale_idx < 0 || scale_idx >= SCALE_COUNT) return;
    s_current_scale = scale_idx;
    ESP_LOGI(TAG, "Scale → %s", s_scales[scale_idx].name);

    /* If a note is currently held, rebuild the chord immediately */
    if (s_note_active) {
        chord_t chord = chord_build_quantized(s_current_root, s_current_quality, s_current_scale, s_current_key);
        chord_apply_inversion(&chord, s_current_inversion);
        synth_set_chord(&chord);

        bsp_display_lock(0);
        ui_update_chord(&chord);
        bsp_display_unlock();
    }
}

static void handle_inversion_change(int inversion)
{
    s_current_inversion = inversion;
    ESP_LOGI(TAG, "Inversion → %d", inversion);

    /* If a note is currently held, rebuild the chord immediately */
    if (s_note_active) {
        chord_t chord = chord_build_quantized(s_current_root, s_current_quality, s_current_scale, s_current_key);
        chord_apply_inversion(&chord, s_current_inversion);
        synth_set_chord(&chord);

        bsp_display_lock(0);
        ui_update_chord(&chord);
        bsp_display_unlock();
    }
}

static void handle_key_change(uint8_t key_root)
{
    s_current_key = key_root;
    ESP_LOGI(TAG, "Key → %d", key_root);

    /* If a note is currently held, rebuild the chord immediately */
    if (s_note_active) {
        chord_t chord = chord_build_quantized(s_current_root, s_current_quality, s_current_scale, key_root);
        chord_apply_inversion(&chord, s_current_inversion);
        synth_set_chord(&chord);

        bsp_display_lock(0);
        ui_update_chord(&chord);
        bsp_display_unlock();
    }
}

/* ── App entry point ──────────────────────────────────────────── */

#define INVERSION_QUEUE_LEN 4
#define ARP_QUEUE_LEN       4

void app_main(void)
{

    ESP_LOGI(TAG, "═══ ESP32-S3-Box-3 MIDI Chord Generator ═══");

    /* ──── 1. Queues & USB Host early (secures Level 1 interrupts first) ──── */
    s_midi_queue      = xQueueCreate(MIDI_QUEUE_LEN,
                                     sizeof(midi_note_event_t));
    s_quality_queue   = xQueueCreate(QUALITY_QUEUE_LEN,
                                     sizeof(chord_quality_t));
    s_scale_queue     = xQueueCreate(SCALE_QUEUE_LEN,
                                     sizeof(int));
    s_inversion_queue = xQueueCreate(INVERSION_QUEUE_LEN,
                                     sizeof(int));
    s_arp_queue       = xQueueCreate(ARP_QUEUE_LEN,
                                     sizeof(arp_config_t));
    s_key_queue       = xQueueCreate(4, sizeof(uint8_t));
    assert(s_midi_queue && s_quality_queue && s_scale_queue && s_inversion_queue && s_arp_queue && s_key_queue);

    esp_err_t usb_err = usb_midi_host_init(s_midi_queue);
    if (usb_err != ESP_OK) {
        ESP_LOGE(TAG, "USB Host failed to start: %s", esp_err_to_name(usb_err));
    }

    /* ──── 2. BSP: I2C bus (needed by display, touch, codec) ──── */
    ESP_ERROR_CHECK(bsp_i2c_init());
    ESP_LOGI(TAG, "I2C initialised");

    /* ──── 3. BSP: Display + LVGL ──── */
    bsp_display_start();
    bsp_display_brightness_set(100);
    ESP_LOGI(TAG, "Display + LVGL started");

    /* ──── 4. Audio HAL (ES8311 codec) ──── */
    ESP_ERROR_CHECK(audio_hal_init());

    /* ──── 5. Synth engine (starts render task on Core 1) ──── */
    ESP_ERROR_CHECK(synth_init(audio_hal_get_codec()));

    /* ──── 6. LVGL UI ──── */
    bsp_display_lock(0);
    ESP_ERROR_CHECK(ui_init(s_quality_queue, s_scale_queue, s_inversion_queue, s_arp_queue, s_key_queue));
    
    /* Check last reset reason and show on UI if it was anomalous, else show USB status */
    esp_reset_reason_t reason = esp_reset_reason();
    if (reason == ESP_RST_PANIC) {
        ui_update_status("Reset: Hardware Panic!", true);
    } else if (reason == ESP_RST_INT_WDT || reason == ESP_RST_TASK_WDT) {
        ui_update_status("Reset: Watchdog Timeout!", true);
    } else if (reason == ESP_RST_BROWNOUT) {
        ui_update_status("Reset: Brownout (Low Power)", true);
    } else {
        if (usb_err != ESP_OK) {
            ui_update_note("USB ERR");
            char buf[64];
            snprintf(buf, sizeof(buf), "USB Init Failed: %s", esp_err_to_name(usb_err));
            ui_update_status(buf, true);
        } else {
            ui_update_status("USB Host: Ready. Connect Keyboard", false);
        }
    }
    bsp_display_unlock();
    ESP_LOGI(TAG, "UI ready");

    ESP_LOGI(TAG, "All systems go — connect a MIDI keyboard!");
    ESP_LOGI(TAG, "Listening for notes C3–B5 (MIDI 48–83)");

    /* ──── 8. Main event loop ──── */
    while (true) {

        /* --- Check for chord quality changes (non-blocking) --- */
        chord_quality_t new_quality;
        while (xQueueReceive(s_quality_queue, &new_quality, 0) == pdTRUE) {
            handle_quality_change(new_quality);
        }

        /* --- Check for scale changes (non-blocking) --- */
        int new_scale_idx;
        while (xQueueReceive(s_scale_queue, &new_scale_idx, 0) == pdTRUE) {
            handle_scale_change(new_scale_idx);
        }

        /* --- Check for inversion changes (non-blocking) --- */
        int new_inversion;
        while (xQueueReceive(s_inversion_queue, &new_inversion, 0) == pdTRUE) {
            handle_inversion_change(new_inversion);
        }

        /* --- Check for arp config changes (non-blocking) --- */
        arp_config_t new_arp_cfg;
        while (xQueueReceive(s_arp_queue, &new_arp_cfg, 0) == pdTRUE) {
            synth_set_arp_config(new_arp_cfg);
        }

        /* --- Check for key changes (non-blocking) --- */
        uint8_t new_key_root;
        while (xQueueReceive(s_key_queue, &new_key_root, 0) == pdTRUE) {
            handle_key_change(new_key_root);
        }

        /* --- Wait for MIDI note events (blocks up to 50 ms) --- */
        midi_note_event_t midi_ev;
        if (xQueueReceive(s_midi_queue, &midi_ev,
                          pdMS_TO_TICKS(50)) == pdTRUE) {

            /* Filter to the accepted octave range */
            if (midi_ev.note < MIDI_NOTE_MIN ||
                midi_ev.note > MIDI_NOTE_MAX) {
                continue;
            }

            if (midi_ev.velocity > 0) {
                handle_note_on(midi_ev.note);
            } else {
                handle_note_off(midi_ev.note);
            }
        }
    }
}
