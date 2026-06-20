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

static lv_obj_t *s_lbl_note        = NULL;   /* big root note        */
static lv_obj_t *s_lbl_chord_name  = NULL;   /* "C4 Major"           */
static lv_obj_t *s_lbl_chord_notes = NULL;   /* "C4 · E4 · G4"       */
static lv_obj_t *s_lbl_status      = NULL;   /* status/error text    */
static lv_obj_t *s_btnmatrix       = NULL;   /* quality/type buttons */
static lv_obj_t *s_btnmatrix_inv   = NULL;   /* inversion buttons    */
static lv_obj_t *s_btnmatrix_time_sig = NULL;/* time signature button matrix */
static lv_obj_t *s_lbl_volume      = NULL;   /* volume percentage label */
static lv_obj_t *s_lbl_bpm         = NULL;   /* BPM text label */

static QueueHandle_t s_quality_queue   = NULL;
static QueueHandle_t s_scale_queue     = NULL;
static QueueHandle_t s_inversion_queue = NULL;
static QueueHandle_t s_arp_queue       = NULL;
static QueueHandle_t s_key_queue       = NULL;

static int s_current_scale_idx = 0;
static uint8_t s_current_key = 0;
static arp_config_t s_current_arp = { .mode = ARP_OFF, .bpm = 120, .time_sig = ARP_TIME_SIG_4_4 };

/* ── Button matrix maps ───────────────────────────────────────── */

static const char *s_btn_map_chromatic[] = {
    "Maj", "Min", "Dim", "Aug", "Dom7", "Maj7", "Min7", ""
};

static const char *s_btn_map_scale[] = {
    "Triad", "Maj7", "Min7", ""
};

static const char *s_btn_map_inv[] = {
    "Root", "1st", "2nd", "3rd", ""
};

static const char *s_btn_map_arp[] = {
    "Off", "Up", "Down", "U/D", "Rnd", ""
};

static const char *s_btn_map_time_sig[] = {
    "4/4", "3/4", "6/8", ""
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

    if (id == LV_BTNMATRIX_BTN_NONE) return;

    if (s_current_scale_idx == 0) {
        /* Chromatic mode: id maps directly to chord_quality_t (0 to 6) */
        if (id >= CHORD_QUALITY_COUNT) return;
        chord_quality_t quality = (chord_quality_t)id;
        xQueueSend(s_quality_queue, &quality, 0);
        ESP_LOGI(TAG, "Quality selected (chromatic): %s", chord_quality_name(quality));
    } else {
        /* Scale mode:
           We have 3 buttons: Triad (id=0), Maj7 (id=1), and Min7 (id=2).
           Since one_checked is true, clicking a button checks it and unchecks others automatically. */
        chord_quality_t quality;
        if (id == 0) {
            quality = CHORD_MAJOR;
            ESP_LOGI(TAG, "Triad selected (scale)");
        } else if (id == 1) {
            quality = CHORD_MAJ7;
            ESP_LOGI(TAG, "Maj7 selected (scale)");
        } else {
            quality = CHORD_MIN7;
            ESP_LOGI(TAG, "Min7 selected (scale)");
        }
        xQueueSend(s_quality_queue, &quality, 0);
    }
}

static void volume_slider_cb(lv_event_t *e)
{
    lv_obj_t *slider = lv_event_get_target(e);
    int volume = lv_slider_get_value(slider);
    audio_hal_set_volume(volume);
    ESP_LOGI(TAG, "Volume set to %d%%", volume);

    if (s_lbl_volume) {
        char buf[32];
        snprintf(buf, sizeof(buf), "Vol: %d%%", volume);
        lv_label_set_text(s_lbl_volume, buf);
    }
}

static void btnmatrix_inv_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    uint32_t id   = lv_btnmatrix_get_selected_btn(obj);

    if (id == LV_BTNMATRIX_BTN_NONE || id >= 4) return;

    xQueueSend(s_inversion_queue, &id, 0);
    ESP_LOGI(TAG, "Inversion selected: %ld", (long)id);
}

static void arp_btnmatrix_cb(lv_event_t *e) {
    lv_obj_t *obj = lv_event_get_target(e);
    uint32_t id   = lv_btnmatrix_get_selected_btn(obj);
    if (id == LV_BTNMATRIX_BTN_NONE) return;
    
    s_current_arp.mode = (arp_mode_t)id;
    if (s_arp_queue) xQueueSend(s_arp_queue, &s_current_arp, 0);
}

static void arp_time_sig_cb(lv_event_t *e) {
    lv_obj_t *obj = lv_event_get_target(e);
    uint32_t id   = lv_btnmatrix_get_selected_btn(obj);
    if (id == LV_BTNMATRIX_BTN_NONE) return;
    
    s_current_arp.time_sig = (arp_time_sig_t)id;
    if (s_arp_queue) xQueueSend(s_arp_queue, &s_current_arp, 0);
}

static void arp_bpm_slider_cb(lv_event_t *e) {
    lv_obj_t *slider = lv_event_get_target(e);
    int bpm = lv_slider_get_value(slider);
    s_current_arp.bpm = bpm;
    
    if (s_lbl_bpm) {
        char buf[32];
        snprintf(buf, sizeof(buf), "BPM: %d", bpm);
        lv_label_set_text(s_lbl_bpm, buf);
    }
    if (s_arp_queue) xQueueSend(s_arp_queue, &s_current_arp, 0);
}

static void tone_dropdown_cb(lv_event_t *e) {
    lv_obj_t *dropdown = lv_event_get_target(e);
    uint16_t selected = lv_dropdown_get_selected(dropdown);
    synth_set_tone((synth_tone_t)selected);
    ESP_LOGI(TAG, "Tone selected via dropdown: %d", selected);
}

static void scale_dropdown_cb(lv_event_t *e) {
    lv_obj_t *dropdown = lv_event_get_target(e);
    uint16_t selected = lv_dropdown_get_selected(dropdown);
    s_current_scale_idx = selected;
    xQueueSend(s_scale_queue, &s_current_scale_idx, 0);
    
    /* Dynamically swap button matrix mapping based on active scale */
    if (s_btnmatrix) {
        if (s_current_scale_idx == 0) {
            lv_btnmatrix_set_map(s_btnmatrix, s_btn_map_chromatic);
            lv_btnmatrix_set_btn_ctrl_all(s_btnmatrix, LV_BTNMATRIX_CTRL_CHECKABLE);
            lv_btnmatrix_set_one_checked(s_btnmatrix, true);
            lv_btnmatrix_set_btn_ctrl(s_btnmatrix, 0, LV_BTNMATRIX_CTRL_CHECKED); /* Default Maj */
            chord_quality_t quality = CHORD_MAJOR;
            xQueueSend(s_quality_queue, &quality, 0);
        } else {
            lv_btnmatrix_set_map(s_btnmatrix, s_btn_map_scale);
            lv_btnmatrix_set_btn_ctrl_all(s_btnmatrix, LV_BTNMATRIX_CTRL_CHECKABLE);
            lv_btnmatrix_set_one_checked(s_btnmatrix, true);
            /* Default to Triad (button 0 checked) */
            lv_btnmatrix_clear_btn_ctrl(s_btnmatrix, 1, LV_BTNMATRIX_CTRL_CHECKED);
            lv_btnmatrix_clear_btn_ctrl(s_btnmatrix, 2, LV_BTNMATRIX_CTRL_CHECKED);
            lv_btnmatrix_set_btn_ctrl(s_btnmatrix, 0, LV_BTNMATRIX_CTRL_CHECKED);
            chord_quality_t quality = CHORD_MAJOR;
            xQueueSend(s_quality_queue, &quality, 0);
        }
    }
}

static void key_dropdown_cb(lv_event_t *e) {
    lv_obj_t *dropdown = lv_event_get_target(e);
    uint16_t selected = lv_dropdown_get_selected(dropdown);
    s_current_key = selected;
    if (s_key_queue) xQueueSend(s_key_queue, &s_current_key, 0);
    ESP_LOGI(TAG, "Key selected via dropdown: %d", selected);
}

/* ── Public API ───────────────────────────────────────────────── */

esp_err_t ui_init(QueueHandle_t quality_queue, QueueHandle_t scale_queue, QueueHandle_t inversion_queue, QueueHandle_t arp_queue, QueueHandle_t key_queue)
{
    if (quality_queue == NULL || scale_queue == NULL || inversion_queue == NULL || arp_queue == NULL || key_queue == NULL) return ESP_ERR_INVALID_ARG;
    s_quality_queue   = quality_queue;
    s_scale_queue     = scale_queue;
    s_inversion_queue = inversion_queue;
    s_arp_queue       = arp_queue;
    s_key_queue       = key_queue;

    init_styles();

    /* ---- Screen ---- */
    lv_obj_t *scr = lv_scr_act();
    lv_obj_add_style(scr, &s_style_bg, 0);

    /* ---- Tabview ---- */
    lv_obj_t *tv = lv_tabview_create(scr);
    lv_tabview_set_tab_bar_position(tv, LV_DIR_TOP);
    lv_tabview_set_tab_bar_size(tv, 40);
    lv_obj_add_style(tv, &s_style_bg, 0);

    /* Add tabs */
    lv_obj_t *tab_chord = lv_tabview_add_tab(tv, "Chord");
    lv_obj_t *tab_arp = lv_tabview_add_tab(tv, "Arpeggiator");
    lv_obj_t *tab_settings = lv_tabview_add_tab(tv, "Settings");

    /* Clear scrollbars and apply backgrounds */
    lv_obj_clear_flag(tab_chord, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(tab_arp, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(tab_settings, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_add_style(tab_chord, &s_style_bg, 0);
    lv_obj_add_style(tab_arp, &s_style_bg, 0);
    lv_obj_add_style(tab_settings, &s_style_bg, 0);

    /* Set standard tab padding */
    lv_obj_set_style_pad_all(tab_chord, 8, 0);
    lv_obj_set_style_pad_all(tab_arp, 8, 0);
    lv_obj_set_style_pad_all(tab_settings, 8, 0);

    /* Style the tab bar buttons */
    lv_obj_t *tab_bar = lv_tabview_get_tab_bar(tv);
    if (tab_bar) {
        lv_obj_set_style_bg_color(tab_bar, COL_PANEL, 0);
        lv_obj_set_style_bg_opa(tab_bar, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(tab_bar, 1, 0);
        lv_obj_set_style_border_color(tab_bar, COL_BTN_BORDER, 0);
        lv_obj_set_style_border_side(tab_bar, LV_BORDER_SIDE_BOTTOM, 0);
        
        uint32_t tab_cnt = lv_obj_get_child_count(tab_bar);
        for(uint32_t i = 0; i < tab_cnt; i++) {
            lv_obj_t *btn = lv_obj_get_child(tab_bar, i);
            lv_obj_set_style_text_font(btn, &lv_font_montserrat_14, 0);
            lv_obj_set_style_text_color(btn, COL_TEXT_SEC, 0);
            lv_obj_set_style_text_color(btn, COL_BTN_ACTIVE, LV_STATE_CHECKED);
            lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, LV_STATE_CHECKED);
            lv_obj_set_style_bg_color(btn, COL_BG, LV_STATE_CHECKED);
            lv_obj_set_style_border_width(btn, 0, 0);
            lv_obj_set_style_shadow_width(btn, 0, 0);
        }
    }

    /* ==========================================
       TAB 1: CHORD INFO
       ========================================== */
    /* Info panel (note + chord info) */
    lv_obj_t *panel = lv_obj_create(tab_chord);
    lv_obj_add_style(panel, &s_style_panel, 0);
    lv_obj_set_size(panel, 304, 85);
    lv_obj_align(panel, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(panel, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(panel, 1, 0);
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

    /* Inversion Button Matrix */
    s_btnmatrix_inv = lv_btnmatrix_create(tab_chord);
    lv_btnmatrix_set_map(s_btnmatrix_inv, s_btn_map_inv);
    lv_obj_set_size(s_btnmatrix_inv, 304, 30);
    lv_obj_align(s_btnmatrix_inv, LV_ALIGN_TOP_MID, 0, 90);

    lv_btnmatrix_set_btn_ctrl_all(s_btnmatrix_inv, LV_BTNMATRIX_CTRL_CHECKABLE);
    lv_btnmatrix_set_one_checked(s_btnmatrix_inv, true);
    lv_btnmatrix_set_btn_ctrl(s_btnmatrix_inv, 0, LV_BTNMATRIX_CTRL_CHECKED);

    lv_obj_add_style(s_btnmatrix_inv, &s_style_btn, LV_PART_ITEMS);
    lv_obj_add_style(s_btnmatrix_inv, &s_style_btn_chk, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_bg_opa(s_btnmatrix_inv, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_btnmatrix_inv, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_gap(s_btnmatrix_inv, 6, LV_PART_MAIN);
    lv_obj_set_style_text_font(s_btnmatrix_inv, &lv_font_montserrat_14, LV_PART_ITEMS);
    lv_obj_add_event_cb(s_btnmatrix_inv, btnmatrix_inv_cb, LV_EVENT_VALUE_CHANGED, NULL);

    /* Chord quality/type button matrix */
    s_btnmatrix = lv_btnmatrix_create(tab_chord);
    lv_btnmatrix_set_map(s_btnmatrix, s_btn_map_chromatic);
    lv_obj_set_size(s_btnmatrix, 304, 38);
    lv_obj_align(s_btnmatrix, LV_ALIGN_BOTTOM_MID, 0, 0);

    lv_btnmatrix_set_btn_ctrl_all(s_btnmatrix, LV_BTNMATRIX_CTRL_CHECKABLE);
    lv_btnmatrix_set_one_checked(s_btnmatrix, true);
    lv_btnmatrix_set_btn_ctrl(s_btnmatrix, 0, LV_BTNMATRIX_CTRL_CHECKED);

    lv_obj_add_style(s_btnmatrix, &s_style_btn, LV_PART_ITEMS);
    lv_obj_add_style(s_btnmatrix, &s_style_btn_chk, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_bg_opa(s_btnmatrix, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_btnmatrix, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_gap(s_btnmatrix, 6, LV_PART_MAIN);
    lv_obj_set_style_text_font(s_btnmatrix, &lv_font_montserrat_14, LV_PART_ITEMS);
    lv_obj_add_event_cb(s_btnmatrix, btnmatrix_cb, LV_EVENT_VALUE_CHANGED, NULL);

    /* ==========================================
       TAB 2: ARPEGGIATOR
       ========================================== */
    lv_obj_set_flex_flow(tab_arp, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(tab_arp, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(tab_arp, 6, 0);
    lv_obj_set_style_pad_all(tab_arp, 10, 0);

    /* Mode Label */
    lv_obj_t *lbl_arp_mode = lv_label_create(tab_arp);
    lv_label_set_text(lbl_arp_mode, "Arpeggiator Mode");
    lv_obj_set_style_text_color(lbl_arp_mode, COL_TEXT_SEC, 0);
    lv_obj_set_style_text_font(lbl_arp_mode, &lv_font_montserrat_14, 0);

    /* Mode Button Matrix */
    lv_obj_t *btnm_arp = lv_btnmatrix_create(tab_arp);
    lv_btnmatrix_set_map(btnm_arp, s_btn_map_arp);
    lv_obj_set_size(btnm_arp, 300, 32);
    lv_btnmatrix_set_btn_ctrl_all(btnm_arp, LV_BTNMATRIX_CTRL_CHECKABLE);
    lv_btnmatrix_set_one_checked(btnm_arp, true);
    lv_btnmatrix_set_btn_ctrl(btnm_arp, 0, LV_BTNMATRIX_CTRL_CHECKED);
    lv_obj_add_style(btnm_arp, &s_style_btn, LV_PART_ITEMS);
    lv_obj_add_style(btnm_arp, &s_style_btn_chk, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_bg_opa(btnm_arp, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(btnm_arp, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(btnm_arp, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_gap(btnm_arp, 4, LV_PART_MAIN);
    lv_obj_set_style_text_font(btnm_arp, &lv_font_montserrat_14, LV_PART_ITEMS);
    lv_obj_add_event_cb(btnm_arp, arp_btnmatrix_cb, LV_EVENT_VALUE_CHANGED, NULL);

    /* Time Signature Label */
    lv_obj_t *lbl_time_sig = lv_label_create(tab_arp);
    lv_label_set_text(lbl_time_sig, "Time Signature");
    lv_obj_set_style_text_color(lbl_time_sig, COL_TEXT_SEC, 0);
    lv_obj_set_style_text_font(lbl_time_sig, &lv_font_montserrat_14, 0);

    /* Time Signature Button Matrix */
    s_btnmatrix_time_sig = lv_btnmatrix_create(tab_arp);
    lv_btnmatrix_set_map(s_btnmatrix_time_sig, s_btn_map_time_sig);
    lv_obj_set_size(s_btnmatrix_time_sig, 300, 32);
    lv_btnmatrix_set_btn_ctrl_all(s_btnmatrix_time_sig, LV_BTNMATRIX_CTRL_CHECKABLE);
    lv_btnmatrix_set_one_checked(s_btnmatrix_time_sig, true);
    lv_btnmatrix_set_btn_ctrl(s_btnmatrix_time_sig, 0, LV_BTNMATRIX_CTRL_CHECKED); /* Default 4/4 */
    lv_obj_add_style(s_btnmatrix_time_sig, &s_style_btn, LV_PART_ITEMS);
    lv_obj_add_style(s_btnmatrix_time_sig, &s_style_btn_chk, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_bg_opa(s_btnmatrix_time_sig, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_btnmatrix_time_sig, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_btnmatrix_time_sig, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_gap(s_btnmatrix_time_sig, 4, LV_PART_MAIN);
    lv_obj_set_style_text_font(s_btnmatrix_time_sig, &lv_font_montserrat_14, LV_PART_ITEMS);
    lv_obj_add_event_cb(s_btnmatrix_time_sig, arp_time_sig_cb, LV_EVENT_VALUE_CHANGED, NULL);

    /* BPM Slider Row */
    lv_obj_t *bpm_row = lv_obj_create(tab_arp);
    lv_obj_set_size(bpm_row, 300, 38);
    lv_obj_set_flex_flow(bpm_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bpm_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(bpm_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bpm_row, 0, 0);
    lv_obj_set_style_pad_all(bpm_row, 0, 0);

    s_lbl_bpm = lv_label_create(bpm_row);
    lv_label_set_text(s_lbl_bpm, "BPM: 120");
    lv_obj_set_style_text_color(s_lbl_bpm, COL_TEXT, 0);
    lv_obj_set_style_text_font(s_lbl_bpm, &lv_font_montserrat_14, 0);

    lv_obj_t *slider_bpm = lv_slider_create(bpm_row);
    lv_obj_set_size(slider_bpm, 200, 12);
    lv_slider_set_range(slider_bpm, 40, 240);
    lv_slider_set_value(slider_bpm, 120, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(slider_bpm, COL_BTN, LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider_bpm, COL_BTN_ACTIVE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider_bpm, COL_TEXT, LV_PART_KNOB);
    lv_obj_add_event_cb(slider_bpm, arp_bpm_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);

    /* ==========================================
       TAB 3: SETTINGS
       ========================================== */
    lv_obj_set_flex_flow(tab_settings, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(tab_settings, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(tab_settings, 5, 0);
    lv_obj_set_style_pad_all(tab_settings, 10, 0);

    /* Tone Row */
    lv_obj_t *tone_row = lv_obj_create(tab_settings);
    lv_obj_set_size(tone_row, 300, 36);
    lv_obj_set_flex_flow(tone_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(tone_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(tone_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(tone_row, 0, 0);
    lv_obj_set_style_pad_all(tone_row, 0, 0);

    lv_obj_t *lbl_tone_title = lv_label_create(tone_row);
    lv_label_set_text(lbl_tone_title, "Synth Tone:");
    lv_obj_set_style_text_color(lbl_tone_title, COL_TEXT_SEC, 0);
    lv_obj_set_style_text_font(lbl_tone_title, &lv_font_montserrat_14, 0);

    lv_obj_t *dropdown_tone = lv_dropdown_create(tone_row);
    lv_obj_set_size(dropdown_tone, 180, LV_SIZE_CONTENT);
    lv_dropdown_set_options(dropdown_tone,
        "Electric Piano\n"
        "Warm Analog\n"
        "Pure Sine\n"
        "Warm Triangle\n"
        "Bright Sawtooth");
    lv_dropdown_set_selected(dropdown_tone, 0);
    lv_obj_set_style_bg_color(dropdown_tone, COL_BTN, 0);
    lv_obj_set_style_border_color(dropdown_tone, COL_BTN_BORDER, 0);
    lv_obj_set_style_text_color(dropdown_tone, COL_TEXT, 0);
    lv_obj_set_style_text_font(dropdown_tone, &lv_font_montserrat_14, 0);
    lv_obj_add_event_cb(dropdown_tone, tone_dropdown_cb, LV_EVENT_VALUE_CHANGED, NULL);

    /* Scale Row */
    lv_obj_t *scale_row = lv_obj_create(tab_settings);
    lv_obj_set_size(scale_row, 300, 36);
    lv_obj_set_flex_flow(scale_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(scale_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(scale_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(scale_row, 0, 0);
    lv_obj_set_style_pad_all(scale_row, 0, 0);

    lv_obj_t *lbl_scale_title = lv_label_create(scale_row);
    lv_label_set_text(lbl_scale_title, "Scale Snap:");
    lv_obj_set_style_text_color(lbl_scale_title, COL_TEXT_SEC, 0);
    lv_obj_set_style_text_font(lbl_scale_title, &lv_font_montserrat_14, 0);

    lv_obj_t *dropdown_scale = lv_dropdown_create(scale_row);
    lv_obj_set_size(dropdown_scale, 180, LV_SIZE_CONTENT);
    char scale_opts[256] = {0};
    int scale_opts_len = 0;
    for (int i = 0; i < SCALE_COUNT; i++) {
        if (i > 0) {
            scale_opts_len += snprintf(scale_opts + scale_opts_len, sizeof(scale_opts) - scale_opts_len, "\n");
        }
        scale_opts_len += snprintf(scale_opts + scale_opts_len, sizeof(scale_opts) - scale_opts_len, "%s", s_scales[i].name);
    }
    lv_dropdown_set_options(dropdown_scale, scale_opts);
    lv_dropdown_set_selected(dropdown_scale, 0);
    lv_obj_set_style_bg_color(dropdown_scale, COL_BTN, 0);
    lv_obj_set_style_border_color(dropdown_scale, COL_BTN_BORDER, 0);
    lv_obj_set_style_text_color(dropdown_scale, COL_TEXT, 0);
    lv_obj_set_style_text_font(dropdown_scale, &lv_font_montserrat_14, 0);
    lv_obj_add_event_cb(dropdown_scale, scale_dropdown_cb, LV_EVENT_VALUE_CHANGED, NULL);

    /* Key Row */
    lv_obj_t *key_row = lv_obj_create(tab_settings);
    lv_obj_set_size(key_row, 300, 36);
    lv_obj_set_flex_flow(key_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(key_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(key_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(key_row, 0, 0);
    lv_obj_set_style_pad_all(key_row, 0, 0);

    lv_obj_t *lbl_key_title = lv_label_create(key_row);
    lv_label_set_text(lbl_key_title, "Key Root:");
    lv_obj_set_style_text_color(lbl_key_title, COL_TEXT_SEC, 0);
    lv_obj_set_style_text_font(lbl_key_title, &lv_font_montserrat_14, 0);

    lv_obj_t *dropdown_key = lv_dropdown_create(key_row);
    lv_obj_set_size(dropdown_key, 180, LV_SIZE_CONTENT);
    lv_dropdown_set_options(dropdown_key, "C\nC#\nD\nEb\nE\nF\nF#\nG\nAb\nA\nBb\nB");
    lv_dropdown_set_selected(dropdown_key, 0);
    lv_obj_set_style_bg_color(dropdown_key, COL_BTN, 0);
    lv_obj_set_style_border_color(dropdown_key, COL_BTN_BORDER, 0);
    lv_obj_set_style_text_color(dropdown_key, COL_TEXT, 0);
    lv_obj_set_style_text_font(dropdown_key, &lv_font_montserrat_14, 0);
    lv_obj_add_event_cb(dropdown_key, key_dropdown_cb, LV_EVENT_VALUE_CHANGED, NULL);

    /* Volume Row */
    lv_obj_t *volume_row = lv_obj_create(tab_settings);
    lv_obj_set_size(volume_row, 300, 36);
    lv_obj_set_flex_flow(volume_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(volume_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(volume_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(volume_row, 0, 0);
    lv_obj_set_style_pad_all(volume_row, 0, 0);

    s_lbl_volume = lv_label_create(volume_row);
    lv_label_set_text(s_lbl_volume, "Vol: 70%");
    lv_obj_set_style_text_color(s_lbl_volume, COL_TEXT_SEC, 0);
    lv_obj_set_style_text_font(s_lbl_volume, &lv_font_montserrat_14, 0);

    lv_obj_t *slider_vol = lv_slider_create(volume_row);
    lv_obj_set_size(slider_vol, 180, 12);
    lv_slider_set_range(slider_vol, 0, 100);
    lv_slider_set_value(slider_vol, 70, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(slider_vol, COL_BTN, LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider_vol, COL_BTN_ACTIVE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider_vol, COL_TEXT, LV_PART_KNOB);
    lv_obj_add_event_cb(slider_vol, volume_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);

    /* Floating Status Label */
    s_lbl_status = lv_label_create(tab_settings);
    lv_label_set_text(s_lbl_status, "USB Host: Ready. Connect Keyboard");
    lv_obj_set_style_text_color(s_lbl_status, COL_TEXT_SEC, 0);
    lv_obj_set_style_text_font(s_lbl_status, &lv_font_montserrat_14, 0);
    lv_obj_add_flag(s_lbl_status, LV_OBJ_FLAG_FLOATING);
    lv_obj_align(s_lbl_status, LV_ALIGN_BOTTOM_MID, 0, -8);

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
                 midi_note_name(chord->root, chord->scale_idx, chord->key_root),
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
                            midi_note_name(chord->notes[i], chord->scale_idx, chord->key_root));
        }
        lv_label_set_text(s_lbl_chord_notes, buf);
    }
}

void ui_set_active_quality(chord_quality_t quality)
{
    if (s_btnmatrix == NULL) return;

    if (s_current_scale_idx == 0) {
        if (quality >= CHORD_QUALITY_COUNT) return;
        /* Clear all, then check the target button */
        for (int i = 0; i < CHORD_QUALITY_COUNT; i++) {
            lv_btnmatrix_clear_btn_ctrl(s_btnmatrix, i,
                                        LV_BTNMATRIX_CTRL_CHECKED);
        }
        lv_btnmatrix_set_btn_ctrl(s_btnmatrix, (uint16_t)quality,
                                  LV_BTNMATRIX_CTRL_CHECKED);
    } else {
        /* Scale mode: 3 buttons (Triad at 0, Maj7 at 1, Min7 at 2) */
        lv_btnmatrix_clear_btn_ctrl(s_btnmatrix, 0, LV_BTNMATRIX_CTRL_CHECKED);
        lv_btnmatrix_clear_btn_ctrl(s_btnmatrix, 1, LV_BTNMATRIX_CTRL_CHECKED);
        lv_btnmatrix_clear_btn_ctrl(s_btnmatrix, 2, LV_BTNMATRIX_CTRL_CHECKED);
        if (quality == CHORD_MAJ7) {
            lv_btnmatrix_set_btn_ctrl(s_btnmatrix, 1, LV_BTNMATRIX_CTRL_CHECKED);
        } else if (quality == CHORD_MIN7) {
            lv_btnmatrix_set_btn_ctrl(s_btnmatrix, 2, LV_BTNMATRIX_CTRL_CHECKED);
        } else {
            /* Default to Triad (button 0) for other qualities */
            lv_btnmatrix_set_btn_ctrl(s_btnmatrix, 0, LV_BTNMATRIX_CTRL_CHECKED);
        }
    }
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
