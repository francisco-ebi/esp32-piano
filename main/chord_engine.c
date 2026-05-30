/*
 * chord_engine.c — Chord building implementation
 *
 * Pure logic: interval tables, note naming, chord construction.
 */

#include "chord_engine.h"
#include <stdio.h>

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

static const char *s_note_names[12] = {
    "C", "C#", "D", "D#", "E", "F",
    "F#", "G", "G#", "A", "A#", "B",
};

/* ── Public API ───────────────────────────────────────────────── */

chord_t chord_build(uint8_t root_note, chord_quality_t quality)
{
    chord_t chord = { 0 };
    if (quality >= CHORD_QUALITY_COUNT) {
        quality = CHORD_MAJOR;
    }

    chord.root      = root_note;
    chord.quality   = quality;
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

const char *midi_note_name(uint8_t midi_note)
{
    /* Rotating buffer — 4 slots so callers can use up to 4 results
       before the first one gets overwritten.                        */
    static char bufs[4][8];
    static int  idx = 0;

    char *buf  = bufs[idx];
    idx = (idx + 1) & 3;

    int note   = midi_note % 12;
    int octave = (midi_note / 12) - 1;          /* MIDI octave convention */

    snprintf(buf, sizeof(bufs[0]), "%s%d", s_note_names[note], octave);
    return buf;
}
