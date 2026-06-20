/*
 * chord_engine.h — Chord building logic
 *
 * Pure data / logic — no hardware dependencies.
 * Given a MIDI root note and a chord quality, produces the list of
 * MIDI note numbers that form the chord.
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Chord qualities ──────────────────────────────────────────── */

typedef enum {
    CHORD_MAJOR = 0,    /* Root  +4  +7           */
    CHORD_MINOR,        /* Root  +3  +7           */
    CHORD_DIMINISHED,   /* Root  +3  +6           */
    CHORD_AUGMENTED,    /* Root  +4  +8           */
    CHORD_DOM7,         /* Root  +4  +7  +10      */
    CHORD_MAJ7,         /* Root  +4  +7  +11      */
    CHORD_MIN7,         /* Root  +3  +7  +10      */
    CHORD_QUALITY_COUNT
} chord_quality_t;

/* ── Chord descriptor ─────────────────────────────────────────── */

#define CHORD_MAX_NOTES 4

typedef struct {
    uint8_t         notes[CHORD_MAX_NOTES]; /* MIDI note numbers         */
    uint8_t         note_count;             /* 3 for triads, 4 for 7ths  */
    chord_quality_t quality;
    uint8_t         root;                   /* root MIDI note            */
    int             scale_idx;              /* scale used to build chord */
    uint8_t         key_root;               /* root key of the scale     */
} chord_t;

/* ── Scale descriptor ─────────────────────────────────────────── */

#define SCALE_COUNT 8

typedef struct {
    const char *name;
    uint8_t     intervals[12];
    uint8_t     note_count;
} scale_def_t;

extern const scale_def_t s_scales[SCALE_COUNT];

/* ── API ──────────────────────────────────────────────────────── */

/** Build a chord from a root MIDI note and a quality. */
chord_t chord_build(uint8_t root_note, chord_quality_t quality);

/** Build a chord from a root MIDI note, a quality, and a scale index. */
chord_t chord_build_quantized(uint8_t root_note, chord_quality_t quality, int scale_idx, uint8_t key_root);

/** Apply inversion to a chord in-place (Root, 1st, 2nd, 3rd). */
void chord_apply_inversion(chord_t *chord, int inversion);

/** Human-readable full name, e.g. "Major", "Dominant 7th". */
const char *chord_quality_name(chord_quality_t quality);

/** Short label for buttons, e.g. "Maj", "Dom7". */
const char *chord_quality_short_name(chord_quality_t quality);

/**
 * Note name with octave, e.g. "C4", "F#5", or "Db3".
 * Uses the scale index to resolve correct flats or sharps.
 */
const char *midi_note_name(uint8_t midi_note, int scale_idx, uint8_t key_root);

#ifdef __cplusplus
}
#endif
