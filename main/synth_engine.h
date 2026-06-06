/*
 * synth_engine.h — Sine-wave additive synthesiser
 *
 * Generates chords by summing sine oscillators (one per chord note)
 * and streams the result to an esp_codec_dev handle via a dedicated
 * FreeRTOS task pinned to Core 1.
 */
#pragma once

#include "esp_err.h"
#include "esp_codec_dev.h"
#include "chord_engine.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SYNTH_SAMPLE_RATE   44100
#define SYNTH_MAX_VOICES    4       /* max notes in any chord (7th = 4) */

typedef enum {
    SYNTH_TONE_E_PIANO = 0,
    SYNTH_TONE_WARM_SYNTH,
    SYNTH_TONE_SINE,
    SYNTH_TONE_TRIANGLE,
    SYNTH_TONE_SAWTOOTH,
    SYNTH_TONE_COUNT
} synth_tone_t;

/** Change the active oscillator waveform. */
void synth_set_tone(synth_tone_t tone);

/**
 * Initialise the synth engine and start the audio render task.
 * @param codec  Codec handle from audio_hal_get_codec().
 */
esp_err_t synth_init(esp_codec_dev_handle_t codec);

/** Set the chord to play — takes effect on the next render buffer. */
void synth_set_chord(const chord_t *chord);

/** Silence all voices (note-off with release envelope). */
void synth_note_off(void);

#ifdef __cplusplus
}
#endif
