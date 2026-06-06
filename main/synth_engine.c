/*
 * synth_engine.c — Sine-wave additive synthesiser
 *
 * Architecture
 * ────────────
 *  • 1024-sample sine wavetable (pre-computed at init)
 *  • 32-bit fixed-point phase accumulators (one per voice)
 *  • Simple linear attack / release envelope to avoid clicks
 *  • Dedicated render task on Core 1 fills 256-sample buffers
 *    and pushes them to the codec via esp_codec_dev_write()
 *
 * Thread safety
 * ─────────────
 *  synth_set_chord / synth_note_off are called from Core 0.
 *  The render task runs on Core 1.  A portMUX spinlock protects
 *  the "pending state" hand-off so the critical section is just
 *  a struct copy — no blocking.
 */

#include "synth_engine.h"

#include <math.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

static const char *TAG = "synth";

/* ── Tuning constants ─────────────────────────────────────────── */

#define TABLE_SIZE      1024
#define TABLE_BITS      10          /* log2(TABLE_SIZE)           */
#define BUFFER_SAMPLES  256         /* ≈ 5.8 ms @ 44.1 kHz       */

/* Envelope timings (in samples) */
#define ATTACK_MS       20
#define RELEASE_MS      150

/* ── Wavetable ────────────────────────────────────────────────── */

static int16_t s_sine_table[TABLE_SIZE];

/* Pre-computed phase increments for every MIDI note (0-127).
   increment = (freq / SAMPLE_RATE) * 2^32                       */
static uint32_t s_phase_inc[128];

/* ── Voice / state structures ─────────────────────────────────── */

typedef struct {
    uint32_t phase;             /* 32-bit phase accumulator       */
    uint32_t phase_increment;   /* per-sample phase step          */
    bool     active;
} voice_t;

typedef enum {
    ENV_IDLE,
    ENV_ATTACK,
    ENV_SUSTAIN,
    ENV_RELEASE,
} env_state_t;

/* "Current" state — only touched by the render task.             */
static voice_t      s_voices[SYNTH_MAX_VOICES];
static int          s_voice_count    = 0;
static env_state_t  s_env_state      = ENV_IDLE;
static uint32_t     s_env_level      = 0;          /* 0 … 65536  */

/* Envelope increments (computed once at init) */
static uint32_t     s_attack_inc;
static uint32_t     s_release_dec;

/* "Pending" state — written by the API, read by the render task. */
typedef struct {
    voice_t  voices[SYNTH_MAX_VOICES];
    int      voice_count;
    bool     note_on;       /* true = start attack,  false = start release */
} pending_state_t;

static pending_state_t s_pending;
static volatile bool   s_pending_flag = false;
static portMUX_TYPE    s_spinlock     = portMUX_INITIALIZER_UNLOCKED;

/* Codec handle */
static esp_codec_dev_handle_t s_codec = NULL;

/* ── Init helpers ─────────────────────────────────────────────── */

static void init_wavetable(synth_tone_t tone)
{
    for (int i = 0; i < TABLE_SIZE; i++) {
        float phase = (float)i / TABLE_SIZE;
        float val = 0.0f;
        
        switch (tone) {
        case SYNTH_TONE_E_PIANO: {
            /* Electric Piano (Rhodes/FM style):
               Fundamental + 2nd harmonic + 3rd harmonic + 8th harmonic (bell/tine) */
            float sin_1 = sinf(2.0f * (float)M_PI * phase);
            float sin_2 = sinf(4.0f * (float)M_PI * phase);
            float sin_3 = sinf(6.0f * (float)M_PI * phase);
            float sin_8 = sinf(16.0f * (float)M_PI * phase);
            val = 0.60f * sin_1 + 0.22f * sin_2 + 0.10f * sin_3 + 0.08f * sin_8;
            break;
        }
        case SYNTH_TONE_SINE:
            val = sinf(2.0f * (float)M_PI * phase);
            break;
            
        case SYNTH_TONE_TRIANGLE:
            if (phase < 0.25f) {
                val = 4.0f * phase;
            } else if (phase < 0.75f) {
                val = 2.0f - 4.0f * phase;
            } else {
                val = -4.0f + 4.0f * phase;
            }
            break;
            
        case SYNTH_TONE_SAWTOOTH:
            val = 2.0f * phase - 1.0f;
            break;
            
        case SYNTH_TONE_WARM_SYNTH:
        default: {
            float tri_val;
            if (phase < 0.25f) {
                tri_val = 4.0f * phase;
            } else if (phase < 0.75f) {
                tri_val = 2.0f - 4.0f * phase;
            } else {
                tri_val = -4.0f + 4.0f * phase;
            }
            float sin_val1 = sinf(2.0f * (float)M_PI * phase);
            float sin_val2 = sinf(4.0f * (float)M_PI * phase); /* 2nd harmonic */
            val = 0.45f * sin_val1 + 0.40f * tri_val + 0.15f * sin_val2;
            break;
        }
        }
        
        s_sine_table[i] = (int16_t)(val * 32767.0f);
    }
}

void synth_set_tone(synth_tone_t tone)
{
    if (tone >= SYNTH_TONE_COUNT) return;
    portENTER_CRITICAL(&s_spinlock);
    init_wavetable(tone);
    portEXIT_CRITICAL(&s_spinlock);
    ESP_LOGI(TAG, "Synth tone changed to: %d", tone);
}

static void init_phase_increments(void)
{
    for (int note = 0; note < 128; note++) {
        float freq = 440.0f * powf(2.0f, (note - 69) / 12.0f);
        /* phase_inc = (freq / fs) * 2^32 */
        s_phase_inc[note] = (uint32_t)((double)freq / SYNTH_SAMPLE_RATE
                                        * 4294967296.0);
    }
}

static void init_envelope(void)
{
    uint32_t attack_samples  = (SYNTH_SAMPLE_RATE * ATTACK_MS)  / 1000;
    uint32_t release_samples = (SYNTH_SAMPLE_RATE * RELEASE_MS) / 1000;

    s_attack_inc  = 65536 / (attack_samples  ? attack_samples  : 1);
    s_release_dec = 65536 / (release_samples ? release_samples : 1);
}

/* ── Render ───────────────────────────────────────────────────── */

static void render_buffer(int16_t *buf, int n)
{
    /* ---- Apply any pending state change ---- */
    if (s_pending_flag) {
        portENTER_CRITICAL(&s_spinlock);
        memcpy(s_voices, s_pending.voices, sizeof(s_voices));
        s_voice_count = s_pending.voice_count;
        bool note_on  = s_pending.note_on;
        s_pending_flag = false;
        portEXIT_CRITICAL(&s_spinlock);

        if (note_on) {
            s_env_state = ENV_ATTACK;
            s_env_level = 0;
        } else {
            s_env_state = ENV_RELEASE;
        }
    }

    /* Count active voices for the mixer divisor */
    int active = 0;
    for (int v = 0; v < SYNTH_MAX_VOICES; v++) {
        if (s_voices[v].active) active++;
    }

    for (int i = 0; i < n; i++) {

        /* ---- Envelope update ---- */
        switch (s_env_state) {
        case ENV_ATTACK:
            s_env_level += s_attack_inc;
            if (s_env_level >= 65536) {
                s_env_level = 65536;
                s_env_state = ENV_SUSTAIN;
            }
            break;
        case ENV_RELEASE:
            if (s_env_level > s_release_dec) {
                s_env_level -= s_release_dec;
            } else {
                s_env_level = 0;
                s_env_state = ENV_IDLE;
            }
            break;
        case ENV_SUSTAIN:
        case ENV_IDLE:
        default:
            break;
        }

        /* ---- Silence when nothing to play ---- */
        if (active == 0 || s_env_level == 0) {
            buf[i] = 0;
            continue;
        }

        /* ---- Mix oscillators ---- */
        int32_t mix = 0;
        for (int v = 0; v < SYNTH_MAX_VOICES; v++) {
            if (!s_voices[v].active) continue;
            uint32_t idx = s_voices[v].phase >> (32 - TABLE_BITS);
            mix += s_sine_table[idx];
            s_voices[v].phase += s_voices[v].phase_increment;
        }

        /* Divide by voice count to avoid clipping, apply envelope */
        mix /= active;
        mix = (mix * (int32_t)s_env_level) >> 16;

        /* Clamp (shouldn't be needed, but safety first) */
        if (mix >  32767) mix =  32767;
        if (mix < -32768) mix = -32768;

        buf[i] = (int16_t)mix;
    }
}

/* ── Audio render task (pinned to Core 1) ─────────────────────── */

static void synth_task(void *arg)
{
    int16_t buffer[BUFFER_SAMPLES];

    ESP_LOGI(TAG, "Render task started on core %d", xPortGetCoreID());

    while (true) {
        render_buffer(buffer, BUFFER_SAMPLES);

        /* esp_codec_dev_write blocks until the I2S DMA buffer has space,
           which provides our sample-rate-accurate timing.               */
        esp_codec_dev_write(s_codec, buffer,
                            BUFFER_SAMPLES * sizeof(int16_t));
    }
}

/* ── Public API ───────────────────────────────────────────────── */

esp_err_t synth_init(esp_codec_dev_handle_t codec)
{
    if (codec == NULL) {
        ESP_LOGE(TAG, "Codec handle is NULL");
        return ESP_ERR_INVALID_ARG;
    }
    s_codec = codec;

    init_wavetable(SYNTH_TONE_E_PIANO); /* Default to Electric Piano */
    init_phase_increments();
    init_envelope();

    memset(s_voices, 0, sizeof(s_voices));

    /* Priority 5 — highest user task, avoids audio glitches */
    BaseType_t ret = xTaskCreatePinnedToCore(
        synth_task, "synth", 4096, NULL, 5, NULL, 1 /* Core 1 */);

    if (ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create synth task");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Synth engine initialised (%d Hz, %d-sample buffer)",
             SYNTH_SAMPLE_RATE, BUFFER_SAMPLES);
    return ESP_OK;
}

void synth_set_chord(const chord_t *chord)
{
    if (chord == NULL) return;

    pending_state_t p = { 0 };
    p.note_on     = true;
    p.voice_count = chord->note_count;

    for (int i = 0; i < chord->note_count && i < SYNTH_MAX_VOICES; i++) {
        uint8_t note = chord->notes[i];
        if (note > 127) note = 127;
        p.voices[i].active          = true;
        p.voices[i].phase           = 0;
        p.voices[i].phase_increment = s_phase_inc[note];
    }

    portENTER_CRITICAL(&s_spinlock);
    s_pending      = p;
    s_pending_flag = true;
    portEXIT_CRITICAL(&s_spinlock);
}

void synth_note_off(void)
{
    pending_state_t p = { 0 };
    p.note_on = false;
    /* Keep the current voices alive so the release envelope works;
       the render task will copy these but the note_on=false flag
       tells it to start ENV_RELEASE rather than resetting voices.  */
    portENTER_CRITICAL(&s_spinlock);
    /* Only update the flag, don't overwrite voices */
    s_pending.note_on = false;
    s_pending_flag    = true;
    portEXIT_CRITICAL(&s_spinlock);
}
