/*
 * chord_engine.c — Chord building implementation
 *
 * Pure logic: interval tables, note naming, chord construction.
 */

#include "chord_engine.h"
#include <stdio.h>
#include <stdbool.h>

/* ── Interval tables (semitones from root) ────────────────────── */

static const uint8_t s_intervals[CHORD_QUALITY_COUNT][CHORD_MAX_NOTES] = {
    [CHORD_MAJOR]      = { 0, 4, 7,  0 },
    [CHORD_MINOR]      = { 0, 3, 7,  0 },
    [CHORD_DIMINISHED] = { 0, 3, 6,  0 },
    [CHORD_AUGMENTED]  = { 0, 4, 8,  0 },
    [CHORD_DOM7]       = { 0, 4, 7, 10 },
    [CHORD_MAJ7]       = { 0, 4, 7, 11 },
    [CHORD_MIN7]       = { 0, 3, 7, 10 },
};

static const uint8_t s_note_counts[CHORD_QUALITY_COUNT] = {
    [CHORD_MAJOR]      = 3,
    [CHORD_MINOR]      = 3,
    [CHORD_DIMINISHED] = 3,
    [CHORD_AUGMENTED]  = 3,
    [CHORD_DOM7]       = 4,
    [CHORD_MAJ7]       = 4,
    [CHORD_MIN7]       = 4,
};

/* ── Name tables ──────────────────────────────────────────────── */

static const char *s_quality_names[CHORD_QUALITY_COUNT] = {
    "Major", "Minor", "Diminished", "Augmented",
    "Dominant 7th", "Major 7th", "Minor 7th",
};

static const char *s_quality_short[CHORD_QUALITY_COUNT] = {
    "Maj", "Min", "Dim", "Aug", "Dom7", "Maj7", "Min7",
};

static const bool s_use_flats[12] = {
    false, /* C */
    true,  /* Db */
    false, /* D */
    true,  /* Eb */
    false, /* E */
    true,  /* F */
    false, /* F# */
    false, /* G */
    true,  /* Ab */
    false, /* A */
    true,  /* Bb */
    false  /* B */
};

static const char *s_sharp_names[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
static const char *s_flat_names[12]  = { "C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B" };

/* ── Public API ───────────────────────────────────────────────── */

chord_t chord_build(uint8_t root_note, chord_quality_t quality)
{
    chord_t chord = { 0 };
    if (quality >= CHORD_QUALITY_COUNT) {
        quality = CHORD_MAJOR;
    }

    chord.root      = root_note;
    chord.quality   = quality;
    chord.scale_idx = 0; /* default Chromatic */
    chord.note_count = s_note_counts[quality];

    for (int i = 0; i < chord.note_count; i++) {
        chord.notes[i] = root_note + s_intervals[quality][i];
    }
    return chord;
}

const char *chord_quality_name(chord_quality_t quality)
{
    if (quality >= CHORD_QUALITY_COUNT) return "Unknown";
    return s_quality_names[quality];
}

const char *chord_quality_short_name(chord_quality_t quality)
{
    if (quality >= CHORD_QUALITY_COUNT) return "?";
    return s_quality_short[quality];
}

const char *midi_note_name(uint8_t midi_note, int scale_idx, uint8_t key_root)
{
    /* Rotating buffer — 4 slots so callers can use up to 4 results
       before the first one gets overwritten.                        */
    static char bufs[4][8];
    static int  idx = 0;
    char *buf  = bufs[idx];
    idx = (idx + 1) & 3;

    int note   = midi_note % 12;
    int octave = (midi_note / 12) - 1;          /* MIDI octave convention */

    int k_root = (key_root < 12) ? key_root : 0;
    const char *name = s_use_flats[k_root] ? s_flat_names[note] : s_sharp_names[note];

    snprintf(buf, sizeof(bufs[0]), "%s%d", name, octave);
    return buf;
}

/* ── Scales definition ─────────────────────────────────────────── */

const scale_def_t s_scales[SCALE_COUNT] = {
    { "Chromatic",         { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 }, 12 },
    { "Major",             { 0, 2, 4, 5, 7, 9, 11 }, 7 },
    { "Natural Minor",     { 0, 2, 3, 5, 7, 8, 10 }, 7 },
    { "Harmonic Minor",    { 0, 2, 3, 5, 7, 8, 11 }, 7 },
    { "Double Harmonic",   { 0, 1, 4, 5, 7, 8, 11 }, 7 },
    { "Neapolitan Min",    { 0, 1, 3, 5, 7, 8, 11 }, 7 },
    { "Pentatonic Maj",    { 0, 2, 4, 7, 9 }, 5 },
    { "Pentatonic Min",    { 0, 3, 5, 7, 10 }, 5 },
};

/* Helper: Snap a note to the nearest allowed note in the scale mask */
static uint8_t quantize_note_to_scale(uint8_t note, uint16_t scale_mask)
{
    /* Search outwards from the target note (distance 0 to 6 semitones) */
    for (int dist = 0; dist <= 6; dist++) {
        int note_down = note - dist;
        if (note_down >= 0 && ((1 << (note_down % 12)) & scale_mask)) {
            return note_down;
        }
        int note_up = note + dist;
        if (note_up <= 127 && ((1 << (note_up % 12)) & scale_mask)) {
            return note_up;
        }
    }
    return note;
}

/* Helper: Detect if the quantized chord notes match a standard chord quality */
static chord_quality_t chord_detect_quality(const chord_t *chord)
{
    if (chord->note_count < 3) return CHORD_MAJOR;

    uint8_t root = chord->notes[0];
    uint8_t int1 = chord->notes[1] - root;
    uint8_t int2 = chord->notes[2] - root;
    uint8_t int3 = (chord->note_count == 4) ? (chord->notes[3] - root) : 0;

    for (int q = 0; q < CHORD_QUALITY_COUNT; q++) {
        if (s_note_counts[q] == chord->note_count) {
            if (s_intervals[q][1] == int1 && s_intervals[q][2] == int2) {
                if (chord->note_count == 3 || s_intervals[q][3] == int3) {
                    return (chord_quality_t)q;
                }
            }
        }
    }
    return chord->quality; /* Return original quality if it is non-standard */
}

chord_t chord_build_quantized(uint8_t root_note, chord_quality_t quality, int scale_idx, uint8_t key_root)
{
    /* 1. Build the scale bitmask shifted by the key root */
    uint16_t scale_mask = 0xFFF; /* Default Chromatic (all notes allowed) */
    if (scale_idx >= 0 && scale_idx < SCALE_COUNT) {
        scale_mask = 0;
        for (int i = 0; i < s_scales[scale_idx].note_count; i++) {
            int note_val = (s_scales[scale_idx].intervals[i] + key_root) % 12;
            scale_mask |= (1 << note_val);
        }
    }

    /* 2. Quantize the root note first so we build on a valid scale degree */
    uint8_t quantized_root = quantize_note_to_scale(root_note, scale_mask);

    /* 3. Build the standard chord intervals on the quantized root */
    chord_t chord = chord_build(quantized_root, quality);

    /* 4. Snap each chord note to the nearest scale degree */
    for (int i = 0; i < chord.note_count; i++) {
        chord.notes[i] = quantize_note_to_scale(chord.notes[i], scale_mask);
    }

    /* 5. Readjust the chord's display quality to match the actual quantized intervals */
    chord.quality = chord_detect_quality(&chord);
    chord.scale_idx = scale_idx;
    chord.key_root = key_root;

    return chord;
}

void chord_apply_inversion(chord_t *chord, int inversion)
{
    if (chord == NULL || inversion <= 0 || chord->note_count == 0) return;

    /* Limit inversion to note_count - 1 */
    int inv_count = inversion % chord->note_count;
    if (inv_count == 0) return;

    /* Transpose the first inv_count notes up by 12 semitones */
    for (int i = 0; i < inv_count; i++) {
        chord->notes[i] += 12;
    }

    /* Sort notes in ascending order so they play from low to high */
    for (int i = 0; i < chord->note_count - 1; i++) {
        for (int j = i + 1; j < chord->note_count; j++) {
            if (chord->notes[i] > chord->notes[j]) {
                uint8_t temp = chord->notes[i];
                chord->notes[i] = chord->notes[j];
                chord->notes[j] = temp;
            }
        }
    }
}
