/*
 * ui.c — LVGL touchscreen UI (320 × 240, ESP32-S3-Box-3)
 *
 * Layout
 * ──────
 *  ┌──────────────────────────────────────┐
 *  │  ♪  MIDI Chord Generator             │  title (24 px)
 *  ├──────────────────────────────────────┤
 *  │           C4                         │  root note  (36 px font)
 *  │       C4 Major                       │  chord name (20 px)
 *  │     C4 · E4 · G4                    │  note list  (18 px)
 *  ├──────┬──────┬──────┬─────────────────┤
 *  │ Maj  │ Min  │ Dim  │ Aug             │  button row 1
 *  ├──────┼──────┼──────┼─────────────────┤
 *  │ Dom7 │ Maj7 │ Min7 │                 │  button row 2
 *  └──────┴──────┴──────┴─────────────────┘
 *
 * Theme: dark background, teal accent on active button.
 */

#include "ui.h"

#include <stdio.h>
#include <string.h>

#include "lvgl.h"
#include "esp_log.h"
#include "audio_hal.h"
#include "synth_engine.h"

static const char *TAG = "ui";

/* ── Colour palette ───────────────────────────────────────────── */

#define COL_BG          lv_color_hex(0x0a0a1a)
#define COL_PANEL       lv_color_hex(0x151528)
#define COL_BTN         lv_color_hex(0x2d2d44)
#define COL_BTN_BORDER  lv_color_hex(0x3d3d54)
#define COL_BTN_ACTIVE  lv_color_hex(0x00d4aa)
#define COL_TEXT        lv_color_hex(0xffffff)
#define COL_TEXT_SEC    lv_color_hex(0x9090b0)
#define COL_NOTE        lv_color_hex(0x00b4d8)
#define COL_DARK_TEXT   lv_color_hex(0x0a0a1a)

/* ── Widget handles ───────────────────────────────────────────── */

static lv_obj_t *s_lbl_note       = NULL;   /* big root note        */
static lv_obj_t *s_lbl_chord_name = NULL;   /* "C4 Major"           */
static lv_obj_t *s_lbl_chord_notes = NULL;  /* "C4 · E4 · G4"      */
static lv_obj_t *s_lbl_status      = NULL;  /* status/error text    */
static lv_obj_t *s_btnmatrix      = NULL;   /* quality buttons      */

static QueueHandle_t s_quality_queue = NULL;
static QueueHandle_t s_scale_queue   = NULL;

/* ── Button matrix map ────────────────────────────────────────── */

static const char *s_btn_map[] = {
    "Maj",  "Min",  "Dim",  "Aug",  "\n",
    "Dom7", "Maj7", "Min7", ""
};

/* ── Styles ───────────────────────────────────────────────────── */

static lv_style_t s_style_bg;
static lv_style_t s_style_panel;
static lv_style_t s_style_btn;
static lv_style_t s_style_btn_chk;

static void init_styles(void)
{
    /* Screen background */
    lv_style_init(&s_style_bg);
    lv_style_set_bg_color(&s_style_bg, COL_BG);
    lv_style_set_bg_opa(&s_style_bg, LV_OPA_COVER);

    /* Info panel */
    lv_style_init(&s_style_panel);
    lv_style_set_bg_color(&s_style_panel, COL_PANEL);
    lv_style_set_bg_opa(&s_style_panel, LV_OPA_COVER);
    lv_style_set_radius(&s_style_panel, 12);
    lv_style_set_pad_all(&s_style_panel, 8);
    lv_style_set_border_width(&s_style_panel, 1);
    lv_style_set_border_color(&s_style_panel, COL_BTN_BORDER);

    /* Normal button item */
    lv_style_init(&s_style_btn);
    lv_style_set_bg_color(&s_style_btn, COL_BTN);
    lv_style_set_bg_opa(&s_style_btn, LV_OPA_COVER);
    lv_style_set_text_color(&s_style_btn, COL_TEXT);
    lv_style_set_border_width(&s_style_btn, 1);
    lv_style_set_border_color(&s_style_btn, COL_BTN_BORDER);
    lv_style_set_radius(&s_style_btn, 8);
    lv_style_set_text_font(&s_style_btn, &lv_font_montserrat_18);

    /* Checked (active) button item */
    lv_style_init(&s_style_btn_chk);
    lv_style_set_bg_color(&s_style_btn_chk, COL_BTN_ACTIVE);
    lv_style_set_bg_opa(&s_style_btn_chk, LV_OPA_COVER);
    lv_style_set_text_color(&s_style_btn_chk, COL_DARK_TEXT);
    lv_style_set_border_width(&s_style_btn_chk, 0);
}

/* ── Button event handler ─────────────────────────────────────── */

static void btnmatrix_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    uint32_t id   = lv_btnmatrix_get_selected_btn(obj);

    if (id == LV_BTNMATRIX_BTN_NONE || id >= CHORD_QUALITY_COUNT) return;

    chord_quality_t quality = (chord_quality_t)id;
    xQueueSend(s_quality_queue, &quality, 0);

    ESP_LOGI(TAG, "Quality selected: %s", chord_quality_name(quality));
}

static void volume_slider_cb(lv_event_t *e)
{
    lv_obj_t *slider = lv_event_get_target(e);
    int volume = lv_slider_get_value(slider);
    audio_hal_set_volume(volume);
    ESP_LOGI(TAG, "Volume set to %d%%", volume);
}

static void title_click_cb(lv_event_t *e)
{
    lv_obj_t *lbl = lv_event_get_target(e);
    static synth_tone_t s_tone = SYNTH_TONE_E_PIANO;
    
    s_tone = (s_tone + 1) % SYNTH_TONE_COUNT;
    synth_set_tone(s_tone);
    
    switch (s_tone) {
    case SYNTH_TONE_E_PIANO:
        lv_label_set_text(lbl, LV_SYMBOL_AUDIO "  Electric Piano");
        break;
    case SYNTH_TONE_WARM_SYNTH:
        lv_label_set_text(lbl, LV_SYMBOL_AUDIO "  Warm Analog");
        break;
    case SYNTH_TONE_SINE:
        lv_label_set_text(lbl, LV_SYMBOL_AUDIO "  Pure Sine");
        break;
    case SYNTH_TONE_TRIANGLE:
        lv_label_set_text(lbl, LV_SYMBOL_AUDIO "  Warm Triangle");
        break;
    case SYNTH_TONE_SAWTOOTH:
        lv_label_set_text(lbl, LV_SYMBOL_AUDIO "  Bright Sawtooth");
        break;
    default:
        break;
    }
}

static void scale_click_cb(lv_event_t *e)
{
    lv_obj_t *lbl = lv_event_get_target(e);
    static int s_scale_idx = 0;
    
    s_scale_idx = (s_scale_idx + 1) % SCALE_COUNT;
    xQueueSend(s_scale_queue, &s_scale_idx, 0);
    
    char buf[32];
    snprintf(buf, sizeof(buf), LV_SYMBOL_SETTINGS "  %s", s_scales[s_scale_idx].name);
    lv_label_set_text(lbl, buf);
}

/* ── Public API ───────────────────────────────────────────────── */

esp_err_t ui_init(QueueHandle_t quality_queue, QueueHandle_t scale_queue)
{
    if (quality_queue == NULL || scale_queue == NULL) return ESP_ERR_INVALID_ARG;
    s_quality_queue = quality_queue;
    s_scale_queue   = scale_queue;

    init_styles();

    /* ---- Screen ---- */
    lv_obj_t *scr = lv_scr_act();
    lv_obj_add_style(scr, &s_style_bg, 0);

    /* ---- Left Title: Tone Selector ---- */
    lv_obj_t *lbl_tone = lv_label_create(scr);
    lv_label_set_text(lbl_tone, LV_SYMBOL_AUDIO "  Electric Piano");
    lv_obj_set_style_text_color(lbl_tone, COL_TEXT, 0);
    lv_obj_set_style_text_font(lbl_tone, &lv_font_montserrat_14, 0);
    lv_obj_align(lbl_tone, LV_ALIGN_TOP_LEFT, 12, 6);
    lv_obj_add_flag(lbl_tone, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(lbl_tone, title_click_cb, LV_EVENT_CLICKED, NULL);

    /* ---- Right Title: Scale Selector ---- */
    lv_obj_t *lbl_scale = lv_label_create(scr);
    lv_label_set_text(lbl_scale, LV_SYMBOL_SETTINGS "  Chromatic");
    lv_obj_set_style_text_color(lbl_scale, COL_TEXT, 0);
    lv_obj_set_style_text_font(lbl_scale, &lv_font_montserrat_14, 0);
    lv_obj_align(lbl_scale, LV_ALIGN_TOP_RIGHT, -12, 6);
    lv_obj_add_flag(lbl_scale, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(lbl_scale, scale_click_cb, LV_EVENT_CLICKED, NULL);

    /* ---- Info panel (note + chord info) ---- */
    lv_obj_t *panel = lv_obj_create(scr);
    lv_obj_add_style(panel, &s_style_panel, 0);
    lv_obj_set_size(panel, 268, 96);
    lv_obj_align(panel, LV_ALIGN_TOP_LEFT, 12, 32);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(panel, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(panel, 2, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    /* Big root note */
    s_lbl_note = lv_label_create(panel);
    lv_label_set_text(s_lbl_note, "---");
    lv_obj_set_style_text_color(s_lbl_note, COL_NOTE, 0);
    lv_obj_set_style_text_font(s_lbl_note, &lv_font_montserrat_36, 0);

    /* Chord name (e.g. "C4 Major") */
    s_lbl_chord_name = lv_label_create(panel);
    lv_label_set_text(s_lbl_chord_name, "Play a note…");
    lv_obj_set_style_text_color(s_lbl_chord_name, COL_TEXT, 0);
    lv_obj_set_style_text_font(s_lbl_chord_name, &lv_font_montserrat_18, 0);

    /* Chord constituent notes (e.g. "C4 · E4 · G4") */
    s_lbl_chord_notes = lv_label_create(panel);
    lv_label_set_text(s_lbl_chord_notes, "");
    lv_obj_set_style_text_color(s_lbl_chord_notes, COL_TEXT_SEC, 0);
    lv_obj_set_style_text_font(s_lbl_chord_notes,
                               &lv_font_montserrat_14, 0);

    /* Status label */
    s_lbl_status = lv_label_create(panel);
    lv_label_set_text(s_lbl_status, "USB: Idle");
    lv_obj_set_style_text_color(s_lbl_status, COL_TEXT_SEC, 0);
    lv_obj_set_style_text_font(s_lbl_status, &lv_font_montserrat_14, 0);

    /* ---- Volume Slider ---- */
    lv_obj_t *slider = lv_slider_create(scr);
    lv_obj_set_size(slider, 16, 96);
    lv_obj_align(slider, LV_ALIGN_TOP_RIGHT, -12, 32);
    lv_slider_set_range(slider, 0, 100);
    lv_slider_set_value(slider, 70, LV_ANIM_OFF); /* default vol 70% matching audio_hal */
    
    /* Apply styling to the slider */
    lv_obj_set_style_bg_color(slider, COL_PANEL, LV_PART_MAIN);
    lv_obj_set_style_border_width(slider, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(slider, COL_BTN_BORDER, LV_PART_MAIN);
    
    lv_obj_set_style_bg_color(slider, COL_BTN_ACTIVE, LV_PART_INDICATOR);
    
    lv_obj_set_style_bg_color(slider, COL_TEXT, LV_PART_KNOB);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 1, LV_PART_KNOB); /* make knob slightly smaller */

    lv_obj_add_event_cb(slider, volume_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);

    /* ---- Chord quality button matrix ---- */
    s_btnmatrix = lv_btnmatrix_create(scr);
    lv_btnmatrix_set_map(s_btnmatrix, s_btn_map);
    lv_obj_set_size(s_btnmatrix, 310, 100);
    lv_obj_align(s_btnmatrix, LV_ALIGN_BOTTOM_MID, 0, -6);

    /* Make buttons checkable with single-select */
    lv_btnmatrix_set_btn_ctrl_all(s_btnmatrix, LV_BTNMATRIX_CTRL_CHECKABLE);
    lv_btnmatrix_set_one_checked(s_btnmatrix, true);
    lv_btnmatrix_set_btn_ctrl(s_btnmatrix, 0,
                              LV_BTNMATRIX_CTRL_CHECKED);  /* default Maj */

    /* Apply styles */
    lv_obj_add_style(s_btnmatrix, &s_style_btn,
                     LV_PART_ITEMS);
    lv_obj_add_style(s_btnmatrix, &s_style_btn_chk,
                     LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_bg_opa(s_btnmatrix, LV_OPA_TRANSP,
                            LV_PART_MAIN);
    lv_obj_set_style_border_width(s_btnmatrix, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_gap(s_btnmatrix, 6, LV_PART_MAIN);

    /* Register event */
    lv_obj_add_event_cb(s_btnmatrix, btnmatrix_cb,
                        LV_EVENT_VALUE_CHANGED, NULL);

    ESP_LOGI(TAG, "UI initialised");
    return ESP_OK;
}

void ui_update_note(const char *note_name)
{
    if (s_lbl_note == NULL) return;
    lv_label_set_text(s_lbl_note, note_name ? note_name : "---");
}

void ui_update_chord(const chord_t *chord)
{
    if (chord == NULL) return;

    /* Chord name: "C4 Major" */
    if (s_lbl_chord_name) {
        char buf[32];
        snprintf(buf, sizeof(buf), "%s %s",
                 midi_note_name(chord->root, chord->scale_idx),
                 chord_quality_name(chord->quality));
        lv_label_set_text(s_lbl_chord_name, buf);
    }

    /* Note list: "C4 | E4 | G4" */
    if (s_lbl_chord_notes) {
        char buf[48] = { 0 };
        int  off     = 0;
        for (int i = 0; i < chord->note_count; i++) {
            if (i > 0) {
                off += snprintf(buf + off, sizeof(buf) - off, " | ");
            }
            off += snprintf(buf + off, sizeof(buf) - off, "%s",
                            midi_note_name(chord->notes[i], chord->scale_idx));
        }
        lv_label_set_text(s_lbl_chord_notes, buf);
    }
}

void ui_set_active_quality(chord_quality_t quality)
{
    if (s_btnmatrix == NULL || quality >= CHORD_QUALITY_COUNT) return;

    /* Clear all, then check the target button */
    for (int i = 0; i < CHORD_QUALITY_COUNT; i++) {
        lv_btnmatrix_clear_btn_ctrl(s_btnmatrix, i,
                                    LV_BTNMATRIX_CTRL_CHECKED);
    }
    lv_btnmatrix_set_btn_ctrl(s_btnmatrix, (uint16_t)quality,
                              LV_BTNMATRIX_CTRL_CHECKED);
}

void ui_update_status(const char *status, bool is_error)
{
    if (s_lbl_status == NULL) return;
    lv_label_set_text(s_lbl_status, status ? status : "");
    if (is_error) {
        lv_obj_set_style_text_color(s_lbl_status, lv_color_hex(0xff3b30), 0); /* Soft red */
    } else {
        lv_obj_set_style_text_color(s_lbl_status, COL_TEXT_SEC, 0); /* Slate gray */
    }
}
