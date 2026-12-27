/*
 * display.c
 *
 * See display.h. Static "enter" layout vs. per-tick "update" data is kept
 * deliberately separate: LCD_HANDLE is a bit-banged SPI (no local
 * framebuffer, see lcd.h LCD_LOCAL_FB), so a full-screen redraw every 100ms
 * tick would be slow and would flicker. Static chrome (labels, units,
 * footer) is drawn once on entry; only the numeric fields are redrawn each
 * tick, using fixed-width sprintf formatting so a shorter new value fully
 * overwrites a longer old one.
 */

#include "display.h"
#include "debug.h"
#include "menu.h"
#include "lcd.h"
#include "ugui_fonts.h"
#include "ctrl_main.h"
#include "ctrl_param.h"
#include "adc.h"
#include "bq76905.h"
#include "balancing.h"
#include "aux_io_ctrl.h"
#include "ui_ctrl.h"
#include "config_store.h"
#include "ext_range.h"
#include "icon_store.h"
#include "error_log.h"
#include "version.h"
#include "protection.h"
#include "protection_param.h"
#include "stopwatch.h"
#include "stm32g4xx_hal.h"
#ifdef EMI_DEBUG
#include "emc_monitor.h"
#endif
#include <stdio.h>
#include <string.h>

#define TEXT_PRIMARY C_WHITE
#define TEXT_SECONDARY C_LIGHT_GRAY /* ~85 % */

extern ctrl_main_t ctrl_main_handle;
extern ADC_MEAS_DATA adc_data;
extern BQ76905_handle bms;

static char text[48];

/* ---------------------------------------------------------------------- */
/* Layout                                                                  */
/* ---------------------------------------------------------------------- */

#define STATUS_Y0     0
#define STATUS_H      26
#define BIG_Y         40
#define SECOND_Y      130
#define SET_X         (LCD_WIDTH - 120)
#define UNIT_DX       (7 * 12 + 4) /* "%3d.%03d" in FONT_SMALL + gap */
#define FOOTER_H      24
#define FOOTER_Y      (LCD_HEIGHT - FOOTER_H)

#define FONT_HUGE     FONT_40X78
#define FONT_BIG      FONT_32X53
#define FONT_MED      FONT_16X26
// ISOMETER: below this leakage the MOhm value is noise -> OVER.
#define ISO_R_MIN_CURRENT_uA 2
// ISOMETER: display range limit (999.999 MOhm) in kOhm.
#define ISO_R_MAX_kOHM       999999
#define FONT_SMALL    FONT_12X16
#define FONT_TINY     FONT_8X12
// Ohm sign: glyph 0x7F in FONT_8X12/12X16/16X26/32X53 (CP850 has no Omega).
#define STR_OHM       "\x7F"
// Unit in FONT_BIG after an n-char FONT_BIG value, 8 px gap.
#define BIG_UNIT_X(n) (16 + (n) * 32 + 8)

/* ---------------------------------------------------------------------- */
/* Shared chrome helpers                                                   */
/* ---------------------------------------------------------------------- */

static void draw_battery_icon(int16_t x, int16_t y, uint8_t pct) {
	int16_t w = 28, h = 14;
	UG_COLOR fill = (pct < 20) ? C_RED : (pct < 50 ? C_ORANGE : C_GREEN);
	int16_t fill_w = (int16_t) ((w - 4) * pct / 100);

	UG_FillFrame(x, y, x + w + 3, y + h, C_BLACK);
	UG_DrawFrame(x, y, x + w, y + h, C_WHITE);
	UG_FillFrame(x + w + 1, y + h / 2 - 2, x + w + 3, y + h / 2 + 2, C_WHITE);
	UG_FillFrame(x + 2, y + 2, x + 2 + fill_w, y + h - 2, fill);
}

static void draw_status_bar(const char *title, UG_COLOR accent) {
	UG_FillFrame(0, STATUS_Y0, LCD_WIDTH - 1, STATUS_H - 1, C_BLACK);
	LCD_PutStr(4, 4, (char*) title, FONT_SMALL, TEXT_PRIMARY, C_BLACK);
	draw_battery_icon(LCD_WIDTH - 40, 6, bms.charge_percentage);
	UG_FillFrame(0, STATUS_H - 3, LCD_WIDTH - 1, STATUS_H - 1, accent);
}

static uint8_t battery_icon_last_pct = 0xFFu;
void display_refresh_battery_icon(void) {
	if (bms.charge_percentage == battery_icon_last_pct)
		return;
	battery_icon_last_pct = bms.charge_percentage;
	draw_battery_icon(LCD_WIDTH - 40, 6, bms.charge_percentage);
}

static void draw_footer(const char *left, const char *right) {
	UG_FillFrame(0, FOOTER_Y, LCD_WIDTH - 1, LCD_HEIGHT - 1, C_BLACK);
	LCD_PutStr(4, FOOTER_Y + 4, (char*) left, FONT_TINY, TEXT_SECONDARY, C_BLACK);
	if (right != 0) {
		int16_t w = (int16_t) (strlen(right) * UG_GetFontWidth(FONT_TINY));
		LCD_PutStr(LCD_WIDTH - 4 - w, FOOTER_Y + 4, (char*) right, FONT_TINY,
		TEXT_SECONDARY, C_BLACK);
	}
}

static void draw_output_border(UG_COLOR accent, uint8_t active) {
	UG_COLOR c = active ? accent : C_GRAY;
	UG_DrawFrame(0, STATUS_H, LCD_WIDTH - 1, FOOTER_Y - 1, c);
	UG_DrawFrame(1, STATUS_H + 1, LCD_WIDTH - 2, FOOTER_Y - 2, c);
}

/* ---------------------------------------------------------------------- */
/* Home / carousel                                                        */
/* ---------------------------------------------------------------------- */

static uint8_t wrap_index(int idx) {
	int m = idx % MENU_ORDER_LENGTH;
	if (m < 0)
		m += MENU_ORDER_LENGTH;
	return (uint8_t) m;
}

/* icon_seeds[]/the flash icon store are indexed in exactly the same order as
 * menu_order[] (see menu.c / icon_seed_data.c), so a carousel position's
 * index doubles as its icon_id -- no separate mapping table needed. Adding a
 * mode to menu_order[] therefore needs a matching bitmap in icon_seeds[] at
 * the same position (doc/icons/improved_icons/scripts), or every icon after
 * it shifts by one; the assert below catches a count mismatch.
 *
 * Bitmap icons are drawn at a fixed size regardless of position; the
 * selected one is distinguished by an accent-colored ring instead of being
 * physically larger (bitmaps don't scale as cleanly as the procedural
 * fallback icons do). If the flash store isn't available/seeded, falls back
 * to the original procedurally-drawn vector icon, which *does* still scale
 * with `selected`. */
_Static_assert(ICON_STORE_ICON_COUNT == MENU_TOTAL_LENGTH,
		"icon store must hold one icon per menu_order[] entry");

static void draw_menu_icon(uint8_t icon_id, const menu_entry_t *entry,
		int16_t cx, int16_t cy, UG_COLOR color, uint8_t selected) {
	static uint16_t pixel_buf[ICON_STORE_ICON_WIDTH * ICON_STORE_ICON_HEIGHT];

	if (icon_store_available()) {
		UG_BMP bmp = icon_store_load(icon_id, pixel_buf);
		if (bmp.width != 0) {
			LCD_DrawImage(cx - bmp.width / 2, cy - bmp.height / 2, &bmp);
			if (selected)
				UG_DrawCircle(cx - (bmp.width % 2 == 0),
						cy - (bmp.height % 2 == 0), bmp.width / 2 + 4, color);
			return;
		}
	}
	entry->draw_icon(cx, cy, selected ? 28 : 16, color);
}

#define IDLE_ICON_Y (STATUS_H + (FOOTER_Y - STATUS_H) / 2 - 10)

/** @brief Centred text line below the carousel icons. */
static void draw_idle_label(const char *label, UG_COLOR color) {
	int16_t y = IDLE_ICON_Y + 70;
	int16_t w = (int16_t) (strlen(label) * UG_GetFontWidth(FONT_SMALL));

	UG_FillFrame(0, y, LCD_WIDTH - 1, y + UG_GetFontHeight(FONT_SMALL), C_BLACK);
	LCD_PutStr(LCD_WIDTH / 2 - w / 2, y, (char*) label, FONT_SMALL, color, C_BLACK);
}

void display_show_idle(uint8_t menu_index) {
	uint8_t prev_idx = wrap_index((int) menu_index - 1);
	uint8_t next_idx = wrap_index((int) menu_index + 1);
	const menu_entry_t *prev = menu_entry_at(prev_idx);
	const menu_entry_t *cur = menu_entry_at(menu_index);
	const menu_entry_t *next = menu_entry_at(next_idx);
	int16_t cy = IDLE_ICON_Y;

	UG_FillFrame(0, STATUS_H, LCD_WIDTH - 1, FOOTER_Y - 1, C_BLACK);
	draw_status_bar("ScruTester", C_SILVER);
	draw_footer("ESC: Shutdown", "OK: Select");

	draw_menu_icon(prev_idx, prev, LCD_WIDTH / 2 - 110, cy, C_DIM_GRAY, 0);
	draw_menu_icon(next_idx, next, LCD_WIDTH / 2 + 110, cy, C_DIM_GRAY, 0);
	draw_menu_icon(menu_index, cur, LCD_WIDTH / 2, cy, cur->accent, 1);

	draw_idle_label(menu_name_for_mode(cur->mode), TEXT_PRIMARY);
}

void display_show_charge_prompt(void) {
	draw_idle_label("Charger: start charge?", C_ORANGE);
	draw_footer("ESC: No", "OK: Charge");
}

/* Transient error banner for the idle carousel, e.g. a mode entry refused
 * for a hardware-safety reason (see AMPMETER in statemachine.c). Drawn in
 * the black space between the status bar and the icons, so it doesn't
 * overlap the carousel or the mode-name label below it. No explicit "clear"
 * call is needed: display_show_idle() blacks out and redraws this whole
 * region the next time the encoder moves the carousel, and a repeat OK
 * press either succeeds (leaving the idle screen entirely) or re-triggers
 * this same call -- both remove any stale message on their own. */
void display_show_idle_error(const char *msg) {
	int16_t y = STATUS_H + 4;
	int16_t w = (int16_t) (strlen(msg) * UG_GetFontWidth(FONT_TINY));

	UG_FillFrame(0, y, LCD_WIDTH - 1, y + UG_GetFontHeight(FONT_TINY),
			C_BLACK);
	LCD_PutStr(LCD_WIDTH / 2 - w / 2, y, (char*) msg, FONT_TINY, C_RED,
	C_BLACK);
}

void display_show_mode_error(const char *msg) {
	int16_t w = (int16_t) (strlen(msg) * UG_GetFontWidth(FONT_TINY));

	UG_FillFrame(0, FOOTER_Y, LCD_WIDTH - 1, LCD_HEIGHT - 1, C_BLACK);
	LCD_PutStr(LCD_WIDTH / 2 - w / 2, FOOTER_Y + 4, (char*) msg, FONT_TINY,
			C_RED, C_BLACK);
}

/* ---------------------------------------------------------------------- */
/* Active-output template (60V / 10A): big measured value, secondary row,  */
/* setpoint row, hold-to-enable border.                                    */
/* ---------------------------------------------------------------------- */

static void enter_active_output(statemachine_modes_t mode, const char *big_unit,
		const char *secondary_label, const char *secondary_unit,
		const char *setpoint_unit) {
	const menu_entry_t *entry = menu_entry_for_mode(mode);
	if (entry == NULL)
		return;

	draw_status_bar(menu_name_for_mode(mode), entry->accent);
	draw_output_border(entry->accent, 0);
	draw_footer("ESC: Back", "Turn: set  Hold OUT: on");

	LCD_PutStr(BIG_UNIT_X(6), BIG_Y, (char*) big_unit, FONT_BIG, TEXT_PRIMARY,
	C_BLACK);
	LCD_PutStr(16, SECOND_Y, (char*) secondary_label, FONT_TINY, TEXT_SECONDARY,
	C_BLACK);
	LCD_PutStr(16 + UNIT_DX, SECOND_Y + 18, (char*) secondary_unit, FONT_SMALL,
	TEXT_PRIMARY, C_BLACK);
	LCD_PutStr(SET_X, SECOND_Y, "SET", FONT_TINY, TEXT_SECONDARY, C_BLACK);
	LCD_PutStr(SET_X + UNIT_DX, SECOND_Y + 18, (char*) setpoint_unit,
	FONT_SMALL, TEXT_PRIMARY, C_BLACK);
}

static void update_active_output(statemachine_modes_t mode,
		uint8_t output_active, int32_t big_value_x100,
		int32_t secondary_value_x1000, uint32_t setpoint_value_x1000) {
	const menu_entry_t *entry = menu_entry_for_mode(mode);
	if (entry == NULL)
		return;

	draw_output_border(entry->accent, output_active);

	snprintf(text, sizeof(text), "%3d.%02d", (int) (big_value_x100 / 100),
			(int) ((big_value_x100 < 0 ? -big_value_x100 : big_value_x100) % 100));
	LCD_PutStr(16, BIG_Y, text, FONT_BIG, TEXT_PRIMARY, C_BLACK);

	snprintf(text, sizeof(text), "%3d.%03d", (int) (secondary_value_x1000 / 1000),
			(int) ((secondary_value_x1000 < 0 ?
					-secondary_value_x1000 : secondary_value_x1000) % 1000));
	LCD_PutStr(16, SECOND_Y + 18, text, FONT_SMALL, TEXT_PRIMARY, C_BLACK);

#ifdef UI_DEBUG
	snprintf(text, sizeof(text), "duty %3d.%03d",
			(int) (ctrl_main_handle.duty / 1000),
			(int) ((ctrl_main_handle.duty < 0 ?
					-ctrl_main_handle.duty : ctrl_main_handle.duty) % 1000));
	LCD_PutStr(16, SECOND_Y + 40, text, FONT_TINY, TEXT_SECONDARY, C_BLACK);
#endif

	snprintf(text, sizeof(text), "%3u.%03u", (unsigned) (setpoint_value_x1000 / 1000),
			(unsigned) (setpoint_value_x1000 % 1000));
	LCD_PutStr(SET_X, SECOND_Y + 18, text, FONT_SMALL, TEXT_PRIMARY, C_BLACK);
}

#ifdef EMI_DEBUG
/* ---------------------------------------------------------------------- */
/* EMI: EMC monitor list, see emc_monitor.h                                */
/* ---------------------------------------------------------------------- */

// 14 rows + info line end at FOOTER_Y + 4, above the footer text.
#define EMI_LIST_Y    (STATUS_H + 13)
#define EMI_ROW_H     12
#define EMI_X         4
#define EMI_STATE_X   (EMI_X + (EMC_ROW_LEN + 1) * 8)

static uint8_t emi_item;
static char emi_title[24];

static void enter_emi(statemachine_modes_t mode) {
	const menu_entry_t *entry = menu_entry_for_mode(mode);
	if (entry == NULL)
		return;

	draw_status_bar(menu_name_for_mode(mode), entry->accent);
	draw_footer("ESC: Back", "OUT: Start/Stop  OK: Reset");
	LCD_PutStr(EMI_X, STATUS_H + 1, "Channel      Value     Min     Max State",
			FONT_TINY, TEXT_SECONDARY, C_BLACK);
	emi_title[0] = 0;
	emi_item = 0;
}

/* Draws one item per call (rows, then title + info line) to keep the tick short. */
static void update_emi(void) {
	uint8_t n = emc_monitor_channel_count();

	if (emi_item < n) {
		emc_monitor_row_text(emi_item, text, sizeof(text));
		uint8_t fail = emc_monitor_row_failed(emi_item);
		int16_t y = EMI_LIST_Y + emi_item * EMI_ROW_H;
		LCD_PutStr(EMI_X, y, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);
		LCD_PutStr(EMI_STATE_X, y, fail ? "FAIL" : "OK  ", FONT_TINY,
				fail ? C_RED : C_GREEN, C_BLACK);
	} else {
		emc_status_t st;
		char title[sizeof(emi_title)];
		emc_monitor_get_status(&st);

		if (st.failed)
			snprintf(title, sizeof(title), "EMI FAIL %02lu:%02lu",
					(unsigned long) (st.first_fail_ms / 60000),
					(unsigned long) (st.first_fail_ms / 1000 % 60));
		else
			snprintf(title, sizeof(title), st.started ? "EMI PASS" : "EMI");
		if (strcmp(title, emi_title) != 0) {
			strcpy(emi_title, title);
			draw_status_bar(title, st.failed ? C_RED : (st.started ? C_GREEN : C_GRAY));
		}

		uint32_t s = st.elapsed_ms / 1000;
		uint32_t set = ctrl_main_handle.voltage_reference_mV / 100;
		snprintf(text, sizeof(text), "SET %2lu.%luV  %-4s %02lu:%02lu   ",
				(unsigned long) (set / 10), (unsigned long) (set % 10),
				st.running ? "RUN" : "STOP", (unsigned long) (s / 60),
				(unsigned long) (s % 60));
		LCD_PutStr(EMI_X, EMI_LIST_Y + n * EMI_ROW_H, text, FONT_TINY,
				TEXT_PRIMARY, C_BLACK);
	}
	if (++emi_item > n)
		emi_item = 0;
}
#endif /* EMI_DEBUG */

/* ---------------------------------------------------------------------- */
/* Passive-readout template (Voltmeter / Ampmeter): big value only.        */
/* Value + unit are centered as a group in the output window, since this   */
/* template has no secondary/setpoint fields competing for space.          */
/* ---------------------------------------------------------------------- */

#define PASSIVE_VALUE_CHARS  6  /* fixed width of "%3d.%02d" */
#define PASSIVE_GAP_PX       12

static int16_t passive_readout_x;
static int16_t passive_readout_y;
// Range label state last drawn (0xFF = redraw), see draw_range_label().
static uint8_t passive_range_key;

static void enter_passive_readout(statemachine_modes_t mode, const char *unit) {
	const menu_entry_t *entry = menu_entry_for_mode(mode);
	if (entry == NULL)
		return;
	int16_t value_w = PASSIVE_VALUE_CHARS * UG_GetFontWidth(FONT_HUGE);
	int16_t unit_w = (int16_t) (strlen(unit) * UG_GetFontWidth(FONT_BIG));
	int16_t total_w = value_w + PASSIVE_GAP_PX + unit_w;
	int16_t value_h = UG_GetFontHeight(FONT_HUGE);

	draw_status_bar(menu_name_for_mode(mode), entry->accent);
	draw_output_border(entry->accent, 1);
	draw_footer("ESC: Back",
			mode == STATEMACHINE_MODE_VOLTMETER ? "OK: Stopwatch" : 0);

	passive_range_key = 0xFF;
	passive_readout_x = (LCD_WIDTH - total_w) / 2;
	passive_readout_y = STATUS_H + ((FOOTER_Y - STATUS_H) - value_h) / 2;

	LCD_PutStr(passive_readout_x + value_w + PASSIVE_GAP_PX,
			passive_readout_y + (value_h - UG_GetFontHeight(FONT_BIG)) / 2,
			(char*) unit, FONT_BIG, TEXT_PRIMARY, C_BLACK);
}

/**
 * @brief Range label under the readout: "AUTO 100 V" or "HOLD 100 V", red
 * on overrange. Redrawn on change only.
 * @param ch Ext channel (ext_range_ch_t).
 */
static void draw_range_label(uint8_t ch) {
	uint8_t over = ext_range_is_over(ch);
	uint8_t key = (uint8_t) (ext_range_is_auto(ch) | ext_range_active(ch) << 1 | over << 3);

	if (key == passive_range_key)
		return;
	passive_range_key = key;
	snprintf(text, sizeof(text), "%s %-6s", ext_range_is_auto(ch) ? "AUTO" : "HOLD",
			ext_range_label(ch, ext_range_active(ch)));
	LCD_PutStr(passive_readout_x,
			passive_readout_y + UG_GetFontHeight(FONT_HUGE) + 6, text, FONT_SMALL,
			over ? C_RED : TEXT_SECONDARY, C_BLACK);
}

/**
 * @brief Passive readout value (OL on overrange) and range label.
 * @param value_x100 Value in 0.01 of the display unit.
 * @param ch Ext channel (ext_range_ch_t) it was measured on.
 */
static void update_passive_readout(int32_t value_x100, uint8_t ch) {
	if (ext_range_is_over(ch))
		snprintf(text, sizeof(text), "    OL");
	else {
		int32_t a = value_x100 < 0 ? -value_x100 : value_x100;
		char num[12];

		// Sign separate: -0.50 would print as " 0.50" with %d of the integer part.
		snprintf(num, sizeof(num), "%s%d.%02d", value_x100 < 0 ? "-" : "",
				(int) (a / 100), (int) (a % 100));
		snprintf(text, sizeof(text), "%6s", num);
	}
	LCD_PutStr(passive_readout_x, passive_readout_y, text, FONT_HUGE, TEXT_PRIMARY,
	C_BLACK);
	draw_range_label(ch);
}

/* ---------------------------------------------------------------------- */
/* Stopwatch mode: mm:ss.cc and state                                      */
/* ---------------------------------------------------------------------- */

#define SW_TIME_CHARS 8 /* "mm:ss.cc" */
#define SW_TIME_X     ((LCD_WIDTH - SW_TIME_CHARS * 32 - 8 - 32) / 2) /* + gap + "s" */
#define SW_TIME_Y     (STATUS_H + 70)

static uint8_t sw_footer_key;

static void enter_stopwatch(statemachine_modes_t mode) {
	const menu_entry_t *entry = menu_entry_for_mode(mode);
	if (entry == NULL)
		return;

	draw_status_bar(menu_name_for_mode(mode), entry->accent);
	LCD_PutStr(SW_TIME_X + SW_TIME_CHARS * 32 + 8, SW_TIME_Y, "s", FONT_BIG,
			TEXT_PRIMARY, C_BLACK);
	sw_footer_key = 0xFF;
}

static void update_stopwatch(void) {
	uint32_t ms = stopwatch_elapsed_ms(HAL_GetTick());
	uint8_t running = stopwatch_running();
	uint8_t key = running | ((ms != 0) << 1);

	if (key != sw_footer_key) {
		sw_footer_key = key;
		draw_footer(running ? "ESC: Stop" : (ms ? "ESC: Reset" : "ESC: Back"),
				running ? "OK: Stop" : "OK: Start");
	}
	LCD_PutStr(SW_TIME_X, STATUS_H + 30, running ? "RUNNING" : "STOPPED",
			FONT_MED, running ? C_GREEN : TEXT_SECONDARY, C_BLACK);
	snprintf(text, sizeof(text), "%02u:%02u.%02u", (unsigned) (ms / 60000 % 100),
			(unsigned) (ms / 1000 % 60), (unsigned) (ms / 10 % 100));
	LCD_PutStr(SW_TIME_X, SW_TIME_Y, text, FONT_BIG, TEXT_PRIMARY, C_BLACK);
}

/* ---------------------------------------------------------------------- */
/* VOLTMETER timing views                                                  */
/* ---------------------------------------------------------------------- */

#define VT_MAX_MS 999999u
#define VT_TIME_Y (STATUS_H + 62)

static const char *const VT_KIND_TEXT[VT_KIND_COUNT] = {
	[VT_KIND_IMD] = "IMD: start with OK    ",
	[VT_KIND_DISCHARGE] = "Discharge: start -5 % ",
};
static uint8_t vt_last_state;

/* Voltage in 0.1 V steps; the sign is not shown below 1 V (as the readout). */
static void vt_put_volt(int16_t x, int16_t y, const UG_FONT *font, int32_t mV) {
	int32_t dV = mV / 100;

	snprintf(text, sizeof(text), "%4d.%d V", (int) (dV / 10),
			(int) ((dV < 0 ? -dV : dV) % 10));
	LCD_PutStr(x, y, text, (UG_FONT*) font, TEXT_PRIMARY, C_BLACK);
}

void display_vtimer_enter(display_vt_view_t view, stopwatch_vt_kind_t kind) {
	UG_FillFrame(0, STATUS_H, LCD_WIDTH - 1, FOOTER_Y - 1, C_BLACK);
	draw_status_bar(menu_name_for_mode(STATEMACHINE_MODE_VOLTMETER),
			menu_entry_for_mode(STATEMACHINE_MODE_VOLTMETER)->accent);
	vt_last_state = 0xFF;

	switch (view) {
	case VT_VIEW_KIND:
		draw_footer("ESC: Back", "Turn: pick  OK: Next");
		LCD_PutStr(16, STATUS_H + 40, "Timing mode:", FONT_SMALL, TEXT_SECONDARY, C_BLACK);
		break;
	case VT_VIEW_LEVEL:
		draw_footer("ESC: Back", kind == VT_KIND_IMD ? "Turn: level  OK: Start" : "Turn: level  OK: Arm");
		LCD_PutStr(16, STATUS_H + 40, "Stop when below:", FONT_SMALL, TEXT_SECONDARY, C_BLACK);
		break;
	case VT_VIEW_RUN:
		LCD_PutStr(BIG_UNIT_X(7), VT_TIME_Y, "s", FONT_BIG, TEXT_PRIMARY, C_BLACK);
		break;
	default:
		break;
	}
}

void display_vtimer_update(display_vt_view_t view, stopwatch_vt_kind_t kind,
		int32_t level_mV) {
	vt_put_volt((LCD_WIDTH - 8 * 16) / 2, STATUS_H + 6, FONT_MED,
			adc_data.converted.v_term_ext_mv_filt); // "%4d.%d V", centred

	if (view == VT_VIEW_KIND) {
		for (int i = 0; i < VT_KIND_COUNT; i++) {
			snprintf(text, sizeof(text), "%c %s", i == kind ? '>' : ' ', VT_KIND_TEXT[i]);
			LCD_PutStr(16, STATUS_H + 70 + i * 30, text, FONT_SMALL, TEXT_PRIMARY, C_BLACK);
		}
	} else if (view == VT_VIEW_LEVEL) {
		vt_put_volt(16, STATUS_H + 70, FONT_BIG, level_mV);
	} else if (view == VT_VIEW_RUN) {
		stopwatch_vt_state_t s = stopwatch_vt_state();
		uint32_t ms = stopwatch_vt_elapsed_ms(HAL_GetTick());

		if (s != vt_last_state) {
			vt_last_state = s;
			draw_footer(s == VT_DONE ? "ESC: Back" : "ESC: Cancel", s == VT_DONE ? "OK: Again" : 0);
			LCD_PutStr(16, STATUS_H + 32, s == VT_ARMED ? "ARMED  " : (s == VT_RUNNING ? "RUNNING" : "DONE   "),
					FONT_SMALL, s == VT_DONE ? C_GREEN : C_ORANGE, C_BLACK);
			UG_FillFrame(0, STATUS_H + 130, LCD_WIDTH - 1, FOOTER_Y - 1, C_BLACK);
			if (s == VT_DONE) {
				LCD_PutStr(16, STATUS_H + 130, "Start", FONT_SMALL, TEXT_SECONDARY, C_BLACK);
				vt_put_volt(100, STATUS_H + 130, FONT_SMALL, stopwatch_vt_start_mV());
				LCD_PutStr(16, STATUS_H + 156, "Stop", FONT_SMALL, TEXT_SECONDARY, C_BLACK);
				vt_put_volt(100, STATUS_H + 156, FONT_SMALL, stopwatch_vt_stop_mV());
			}
		}
		if (ms > VT_MAX_MS)
			ms = VT_MAX_MS;
		snprintf(text, sizeof(text), "%3u.%03u", (unsigned) (ms / 1000), (unsigned) (ms % 1000));
		LCD_PutStr(16, VT_TIME_Y, text, FONT_BIG, TEXT_PRIMARY, C_BLACK);
	}
}

/* ---------------------------------------------------------------------- */
/* Resistance 1A / 1mA                                                     */
/* ---------------------------------------------------------------------- */

#define RES_UPDATE_MS 500 // 2 Hz display update
static uint32_t res_last_ms;

static void enter_resistance(statemachine_modes_t mode) {
	const menu_entry_t *entry = menu_entry_for_mode(mode);
	if (entry == NULL)
		return;
	const char *excitation =
			(mode == STATEMACHINE_MODE_RESISTANCE_1A) ?
					"I_set  = 1.000 A" : "I_set  = 1.000 mA";
	const char *unit =
			(mode == STATEMACHINE_MODE_RESISTANCE_1A) ? "m" STR_OHM : STR_OHM;

	res_last_ms = HAL_GetTick() - RES_UPDATE_MS; // draw on the first update
	draw_status_bar(menu_name_for_mode(mode), entry->accent);
	draw_output_border(entry->accent, 1);
	draw_footer("ESC: Back", 0);
	LCD_PutStr(16, SECOND_Y, (char*) excitation, FONT_TINY, TEXT_SECONDARY,
	C_BLACK);
	LCD_PutStr(BIG_UNIT_X(6), BIG_Y, (char*) unit, FONT_BIG, TEXT_PRIMARY,
	C_BLACK);
}

static void update_resistance(statemachine_modes_t mode) {
	if (HAL_GetTick() - res_last_ms < RES_UPDATE_MS)
		return;
	res_last_ms = HAL_GetTick();
	/* The two modes read different fields with different over-range
	 * semantics (see adc_convert_data() in adc.c):
	 *  - RESISTANCE_1A/Milliohmmeter: r_mOhmx10 is UINT32_MAX when the
	 *    measured current is zero, and is additionally clamped to
	 *    UINT32_MAX once it exceeds ADC_R_MOHMX10_MAX_VALUE. That clamp is
	 *    keyed on adc.c's adc_injected_mode, not on the statemachine mode
	 *    tested here, and the two can diverge (calibration.c retargets the
	 *    ADCs without changing the statemachine mode), so the threshold
	 *    test below is load-bearing rather than merely defensive - do not
	 *    drop it as redundant with the clamp.
	 *  - RESISTANCE_1mA/Ohmmeter: r_Ohmx10 is UINT32_MAX without current or
	 *    above ADC_R_1mA_MAX_OHMX10 (9999.9 kOhm); it must not be gated by
	 *    the milliohm threshold/value, which belongs to the other mode. */
	uint8_t over_range = (mode == STATEMACHINE_MODE_RESISTANCE_1A) ?
			(adc_data.r_mOhmx10 > ADC_R_MOHMX10_MAX_VALUE || adc_data.r_mOhmx10 == UINT32_MAX) :
			(adc_data.r_Ohmx10 > ADC_R_1mA_MAX_OHMX10);
	uint8_t kohm = !over_range && mode == STATEMACHINE_MODE_RESISTANCE_1mA
			&& adc_data.r_Ohmx10 > 99999; // above 9999.9 Ohm
	if (mode == STATEMACHINE_MODE_RESISTANCE_1mA)
		LCD_PutStr(BIG_UNIT_X(6), BIG_Y, kohm ? "k" STR_OHM : STR_OHM " ",
				FONT_BIG, TEXT_PRIMARY, C_BLACK);
	if (over_range) {
		snprintf(text, sizeof(text), " OVER ");
	} else if (mode == STATEMACHINE_MODE_RESISTANCE_1A) {
		/* Milliohmmeter: r_mOhmx10 is already mOhm*10. */
		snprintf(text, sizeof(text), "%4u.%01u", (unsigned) (adc_data.r_mOhmx10 / 10),
				(unsigned) (adc_data.r_mOhmx10 % 10));
	} else {
		/* Ohmmeter: Ohm or kOhm, one decimal digit. */
		uint32_t ohm_x10 = kohm ? adc_data.r_Ohmx10 / 1000 : adc_data.r_Ohmx10;
		snprintf(text, sizeof(text), "%4u.%01u", (unsigned) (ohm_x10 / 10),
				(unsigned) (ohm_x10 % 10));
	}
	LCD_PutStr(16, BIG_Y, text, FONT_BIG, TEXT_PRIMARY, C_BLACK);
#ifdef UI_DEBUG
	if (mode == STATEMACHINE_MODE_RESISTANCE_1A) {
		/* Milliohmmeter: Take V_sense */
		snprintf(text, sizeof(text), "V_sense = %d uV     ",
				(int) adc_data.converted.v_sens_ext_uv_filt);
	} else {
		/* Ohmmeter: take V_term*/
		snprintf(text, sizeof(text), "V_term = %d mV     ",
				(int) adc_data.converted.v_term_ext_mv_filt);
	}
	LCD_PutStr(16, SECOND_Y + 36, text, FONT_TINY, TEXT_SECONDARY, C_BLACK);

	if (mode == STATEMACHINE_MODE_RESISTANCE_1A) {
		/* Milliohmmeter: Take V_sense */
		snprintf(text, sizeof(text), "I_meas = %d mA    ",
				(int) adc_data.converted.i_out_ext_mA_filt);
	} else {
		/* Ohmmeter: take V_term*/
		snprintf(text, sizeof(text), "I_meas= %d mA     ",
				(int) adc_data.converted.i_out_ext_mA_filt);
	}
	LCD_PutStr(16, SECOND_Y + 18, text, FONT_TINY, TEXT_SECONDARY, C_BLACK);
#endif
}

/* ---------------------------------------------------------------------- */
/* Isolation test                                                          */
/* ---------------------------------------------------------------------- */

static void enter_isometer(void) {
	const menu_entry_t *entry = menu_entry_for_mode(STATEMACHINE_MODE_ISOMETER);
	if (entry == NULL)
		return;

	draw_status_bar("Isolation Test", entry->accent);
	draw_output_border(entry->accent, 0);
	draw_footer("ESC: Back", "Turn: test V  Hold OUT: test");
	LCD_PutStr(BIG_UNIT_X(7), BIG_Y, "M" STR_OHM, FONT_BIG, TEXT_PRIMARY,
	C_BLACK);
}

static void update_isometer(uint8_t output_active) {
	const menu_entry_t *entry = menu_entry_for_mode(STATEMACHINE_MODE_ISOMETER);
	draw_output_border(entry->accent, output_active);

	snprintf(text, sizeof(text), "Test Voltage: %4u V   ",
			ctrl_main_handle.voltage_iso_reference_V);
	LCD_PutStr(16, SECOND_Y, text, FONT_TINY, TEXT_SECONDARY, C_BLACK);

	/* Every string is exactly 7 chars (FONT_BIG is monospace), so it fully
	 * overwrites the last one and never reaches the unit. */
	int32_t v_mv = adc_data.converted.v_term_ext_mv_filt;
	int32_t i_ua = adc_data.converted.i_iso_ext_uA_filt;
	if (i_ua < ISO_R_MIN_CURRENT_uA) {
		snprintf(text, sizeof(text), " OVER  ");
	} else if (v_mv <= 0) {
		snprintf(text, sizeof(text), "  -.---"); // no test voltage: invalid
	} else {
		int32_t r_kohm = v_mv / i_ua; // mV / uA = kOhm
		if (r_kohm > ISO_R_MAX_kOHM)
			snprintf(text, sizeof(text), " OVER  ");
		else
			snprintf(text, sizeof(text), "%3d.%03d", (int) (r_kohm / 1000),
					(int) (r_kohm % 1000));
	}
	LCD_PutStr(16, BIG_Y, text, FONT_BIG, TEXT_PRIMARY, C_BLACK);

	snprintf(text, sizeof(text), "Ileak = %d uA     ", (int) adc_data.converted.i_iso_ext_uA_filt);
	LCD_PutStr(16, SECOND_Y + 18, text, FONT_TINY, TEXT_SECONDARY, C_BLACK);

	snprintf(text, sizeof(text), "Vterm = %d V     ", (int) adc_data.converted.v_term_ext_mv_filt/1000);
	LCD_PutStr(16, SECOND_Y + 36, text, FONT_TINY, TEXT_SECONDARY, C_BLACK);

	snprintf(text, sizeof(text), "Duty = %3d.%01d  ", (int) ( ctrl_main_handle.duty/ 10),
			(int) ((ctrl_main_handle.duty < 0 ?
					-ctrl_main_handle.duty : ctrl_main_handle.duty) % 10));
	LCD_PutStr(16, SECOND_Y + 54, text, FONT_TINY, TEXT_SECONDARY, C_BLACK);
}

/* ---------------------------------------------------------------------- */
/* Charge                                                                  */
/* ---------------------------------------------------------------------- */

static void enter_charge(void) {
	const menu_entry_t *entry = menu_entry_for_mode(STATEMACHINE_MODE_CHARGE);
	if (entry == NULL)
		return;

	draw_status_bar("Charge", entry->accent);
	draw_output_border(entry->accent, 0);
	draw_footer("ESC: Stop", 0);
	LCD_PutStr(BIG_UNIT_X(6), BIG_Y, "V", FONT_BIG, TEXT_PRIMARY, C_BLACK);
	LCD_PutStr(16, SECOND_Y + 36, "Cells", FONT_TINY, TEXT_SECONDARY, C_BLACK);
}

void display_show_charge_done(const char *msg, uint8_t error) {
	const menu_entry_t *entry = menu_entry_for_mode(STATEMACHINE_MODE_CHARGE);
	if (entry == NULL)
		return;
	UG_COLOR color = error ? C_RED : entry->accent;
	int16_t cx = LCD_WIDTH / 2;
	int16_t cy = STATUS_H + 12 + ICON_STORE_ICON_HEIGHT / 2;
	int16_t y = cy + ICON_STORE_ICON_HEIGHT / 2 + 8;

	UG_FillFrame(0, STATUS_H, LCD_WIDTH - 1, FOOTER_Y - 1, C_BLACK);
	draw_output_border(C_GREEN, !error);
	draw_menu_icon((uint8_t) (entry - menu_order), entry, cx, cy, color, 0);
	int16_t w = (int16_t) (strlen(msg) * UG_GetFontWidth(FONT_SMALL));
	LCD_PutStr(cx - w / 2, y, (char*) msg, FONT_SMALL, error ? C_RED : TEXT_PRIMARY,
			C_BLACK);
	snprintf(text, sizeof(text), "%u.%03u V   %u%%",
			bms.VoltageRegisters.StackVoltage / 1000,
			bms.VoltageRegisters.StackVoltage % 1000, bms.charge_percentage);
	w = (int16_t) (strlen(text) * UG_GetFontWidth(FONT_TINY));
	LCD_PutStr(cx - w / 2, y + 22, text, FONT_TINY, TEXT_SECONDARY, C_BLACK);
	draw_footer("ESC: Back", 0);
}

static void update_charge(uint8_t output_active) {
	static uint8_t downsample = 0;
	if (downsample++ < 10)
		return;
	downsample = 0;
	const menu_entry_t *entry = menu_entry_for_mode(STATEMACHINE_MODE_CHARGE);
	if (entry == NULL)
		return;
	uint32_t elapsed_s = bms.Accumulator.passedTime / 4;

	draw_output_border(C_RED, output_active);

	snprintf(text, sizeof(text), "%2u.%03u", bms.VoltageRegisters.StackVoltage / 1000,
			bms.VoltageRegisters.StackVoltage % 1000);
	LCD_PutStr(16, BIG_Y, text, FONT_BIG, TEXT_PRIMARY, C_BLACK);

	snprintf(text, sizeof(text), "I %4d mA   %3u%%   %02u:%02u:%02u    ",
			bms.CurrentRegisters.CC1Current, bms.charge_percentage,
			(unsigned) (elapsed_s / 3600), (unsigned) ((elapsed_s / 60) % 60),
			(unsigned) (elapsed_s % 60));
	LCD_PutStr(16, SECOND_Y + 18, text, FONT_TINY, TEXT_SECONDARY, C_BLACK);

	/* One fixed-width segment per cell so each can be colored independently
	 * (balancing_get_active_mask() -- attention color while that cell's
	 * bleed FET is commanded on, dim white otherwise) without leaving
	 * stale pixels from a differently-colored previous draw. Fixed x
	 * offsets, evenly spaced after the static "Cells" label drawn once in
	 * enter_charge(). */
	static const int16_t CELL_SEGMENT_X[4] = { 64, 124, 184, 244 };
	uint8_t balancing_mask = balancing_get_active_mask();
	for (int i = 0; i < 4; i++) {
		UG_COLOR color = (balancing_mask & (1u << i)) ? C_ORANGE : TEXT_SECONDARY;
		snprintf(text, sizeof(text), "%u.%03uV",
				bms.CellVoltageRegisters.CellVoltages[i] / 1000,
				bms.CellVoltageRegisters.CellVoltages[i] % 1000);
		LCD_PutStr(CELL_SEGMENT_X[i], SECOND_Y + 36, text, FONT_TINY, color, C_BLACK);
	}

	// Fixed width so a shorter label ("CC") fully overwrites a longer one ("CLOSE").
	snprintf(text, sizeof(text), "Phase: %-5s",
			charge_seq_phase_name(ctrl_main_handle.charge_phase));
	LCD_PutStr(16, SECOND_Y + 54, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);

}

/* ---------------------------------------------------------------------- */
/* Public API: mode dispatch                                              */
/* ---------------------------------------------------------------------- */

void display_enter_mode(statemachine_modes_t mode) {
	UG_FillFrame(0, STATUS_H, LCD_WIDTH - 1, FOOTER_Y - 1, C_BLACK);

	switch (mode) {
	case STATEMACHINE_MODE_60V_OUT:
		enter_active_output(mode, "V", "IOUT", "A", "V");
		break;
	case STATEMACHINE_MODE_10A_OUT:
		enter_active_output(mode, "A", "VOUT", "V", "A");
		break;
	case STATEMACHINE_MODE_RESISTANCE_1A:
	case STATEMACHINE_MODE_RESISTANCE_1mA:
		enter_resistance(mode);
		break;
	case STATEMACHINE_MODE_ISOMETER:
		enter_isometer();
		break;
	case STATEMACHINE_MODE_VOLTMETER:
		enter_passive_readout(mode, "V");
		break;
	case STATEMACHINE_MODE_AMPMETER:
		enter_passive_readout(mode, "A");
		break;
	case STATEMACHINE_MODE_CHARGE:
		enter_charge();
		break;
	case STATEMACHINE_MODE_STOPWATCH:
		enter_stopwatch(mode);
		break;
#ifdef EMI_DEBUG
	case STATEMACHINE_MODE_EMI:
		enter_emi(mode);
		break;
#endif
	default:
		break;
	}
}

void display_update_mode(statemachine_modes_t mode, uint8_t output_active) {
	switch (mode) {
	case STATEMACHINE_MODE_60V_OUT:
		update_active_output(mode, output_active,
				adc_data.converted.v_term_ext_mv_filt / 10,
				adc_data.converted.i_out_ext_mA_filt,
				ctrl_main_handle.voltage_reference_mV);
		break;
	case STATEMACHINE_MODE_10A_OUT:
		update_active_output(mode, output_active,
				adc_data.converted.i_out_ext_mA_filt / 10,
				adc_data.converted.v_term_ext_mv_filt,
				ctrl_main_handle.current_reference_mA);
		break;
	case STATEMACHINE_MODE_RESISTANCE_1A:
	case STATEMACHINE_MODE_RESISTANCE_1mA:
		update_resistance(mode);
		break;
	case STATEMACHINE_MODE_ISOMETER:
		update_isometer(output_active);
		break;
	case STATEMACHINE_MODE_VOLTMETER:
		update_passive_readout(adc_data.converted.v_term_ext_mv_filt / 10, EXT_CH_V_TERM);
		break;
	case STATEMACHINE_MODE_AMPMETER:
		update_passive_readout(adc_data.converted.i_out_ext_mA_filt / 10, EXT_CH_I_OUT);
		break;
	case STATEMACHINE_MODE_CHARGE:
		update_charge(output_active);
		break;
	case STATEMACHINE_MODE_STOPWATCH:
		update_stopwatch();
		break;
#ifdef EMI_DEBUG
	case STATEMACHINE_MODE_EMI:
		update_emi();
		break;
#endif
	default:
		break;
	}
}

/* ---------------------------------------------------------------------- */
/* Settings                                                                */
/* ---------------------------------------------------------------------- */

static const char *const SETTINGS_ITEMS[STATEMACHINE_SETTINGS_MODE_LENGTH] = {
		[STATEMACHINE_SETTINGS_MODE_MENU] = "(list)",
		[STATEMACHINE_SETTINGS_MODE_BMS] = "BMS Diagnostics",
		[STATEMACHINE_SETTINGS_MODE_DISPLAY] = "Display Brightness",
		[STATEMACHINE_SETTINGS_MODE_CALIBRATION] = "Calibration",
		[STATEMACHINE_SETTINGS_MODE_ADC1] = "ADC Readings 1",
		[STATEMACHINE_SETTINGS_MODE_ADC2] = "ADC Readings 2",
		[STATEMACHINE_SETTINGS_MODE_PROTECTION] = "Protection",
		[STATEMACHINE_SETTINGS_MODE_ABOUT] = "About",
		[STATEMACHINE_SETTINGS_MODE_SERVICE] = "Service",
		[STATEMACHINE_SETTINGS_MODE_STORAGE] = "Storage mode",
		[STATEMACHINE_SETTINGS_MODE_ERROR_LOG] = "Error log", };

/**
 * @brief Draws the visible Settings list.
 * @param submenu_index Selected position in the visible list.
 */
void display_show_settings_list(uint8_t submenu_index) {
	statemachine_settings_modes_t list[STATEMACHINE_SETTINGS_MODE_LENGTH];
	uint8_t n = statemachine_settings_list(list);

	UG_FillFrame(0, STATUS_H, LCD_WIDTH - 1, FOOTER_Y - 1, C_BLACK);
	draw_status_bar("Settings", C_SILVER);
	draw_footer("ESC: Back", "OK: Open");

	for (int i = 0; i < n; i++) {
		int16_t y = STATUS_H + 8 + i * 20;
		uint8_t selected = (i == submenu_index);

		LCD_PutStr(selected ? 26 : 16, y, (char*) SETTINGS_ITEMS[list[i]], FONT_SMALL,
		TEXT_PRIMARY, C_BLACK);
		if (selected)
			LCD_PutStr(6, y, ">", FONT_SMALL, TEXT_PRIMARY, C_BLACK);
	}
}

void display_enter_settings_detail(uint8_t submenu_index) {
	UG_FillFrame(0, STATUS_H, LCD_WIDTH - 1, FOOTER_Y - 1, C_BLACK);
	draw_status_bar(SETTINGS_ITEMS[submenu_index], C_SILVER);
	draw_footer("ESC: Back",
			submenu_index == STATEMACHINE_SETTINGS_MODE_BMS ? "OK: Balance" :
			submenu_index == STATEMACHINE_SETTINGS_MODE_STORAGE ? "OK: Switch off" : 0);

	if (submenu_index == STATEMACHINE_SETTINGS_MODE_STORAGE) {
		LCD_PutStr(16, STATUS_H + 12, "Device turns off fully.", FONT_SMALL, TEXT_PRIMARY, C_BLACK);
		LCD_PutStr(16, STATUS_H + 34, "Wake: connect charger.", FONT_SMALL, TEXT_PRIMARY, C_BLACK);
	}

	if (submenu_index == STATEMACHINE_SETTINGS_MODE_ABOUT) {
		LCD_PutStr(16, STATUS_H + 12, "ScruTester Firmware", FONT_SMALL, TEXT_PRIMARY, C_BLACK);
		snprintf(text, sizeof(text), "Serial number: %04d", config_store.hardware_data.serial_number);
		LCD_PutStr(16, STATUS_H + 34, text, FONT_TINY, TEXT_SECONDARY, C_BLACK);
		snprintf(text, sizeof(text), "Commit date: %s", GIT_DATE);
		LCD_PutStr(16, STATUS_H + 52, text, FONT_TINY, TEXT_SECONDARY, C_BLACK);
		snprintf(text, sizeof(text), "HW revision: %u", aux_io_ctrl_readHW_Revision());
		LCD_PutStr(16, STATUS_H + 70, text, FONT_TINY, TEXT_SECONDARY, C_BLACK);
		LCD_PutStr(16, STATUS_H + 88, "MCU: STM32G474VET6", FONT_TINY, TEXT_SECONDARY, C_BLACK);
		snprintf(text, sizeof(text), "FW version: %d.%d (%s)", FW_VERSION_MAJOR, FW_VERSION_MINOR, GIT_HASH);
		LCD_PutStr(16, STATUS_H + 106, text, FONT_TINY, TEXT_SECONDARY, C_BLACK);
		LCD_PutStr(16, STATUS_H + 124, "Designed by daniw & ahorat", FONT_TINY, TEXT_SECONDARY, C_BLACK);
		LCD_PutStr(16, STATUS_H + 142, "Repository: ", FONT_TINY, TEXT_SECONDARY, C_BLACK);
		LCD_PutStr(16, STATUS_H + 160, "    github.com/daniw/scrutester", FONT_TINY, TEXT_SECONDARY, C_BLACK);
	}
}

static void update_settings_bms(void) {
	snprintf(text, sizeof(text), "Safety Alert  AB = 0x%04X",
			(bms.SafetyRegisters.safetyAlertA << 8)
					| bms.SafetyRegisters.safetyAlertB);
	LCD_PutStr(16, STATUS_H + 8, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);

	snprintf(text, sizeof(text), "Safety Status AB = 0x%04X",
			(bms.SafetyRegisters.safetyStatusA << 8)
					| bms.SafetyRegisters.safetyStatusB);
	LCD_PutStr(16, STATUS_H + 24, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);

	LCD_PutStr(16, STATUS_H + 40, "Cell = ", FONT_TINY, TEXT_PRIMARY, C_BLACK);
	{
		/* Fixed-width segment per cell, colored orange while that cell's
		 * bleed FET is commanded on (balancing_get_active_mask()) -- same
		 * convention as the charge screen's cell-voltage line, needed
		 * because this LCD has no local framebuffer (see file header). */
		uint8_t balancing_mask = balancing_get_active_mask();
		for (int i = 0; i < 4; i++) {
			UG_COLOR color = (balancing_mask & (1u << i)) ? C_ORANGE : C_WHITE;
			snprintf(text, sizeof(text), "%4u", bms.CellVoltageRegisters.CellVoltages[i]);
			LCD_PutStr(72 + i * 40, STATUS_H + 40, text, FONT_TINY, color, C_BLACK);
		}
	}
	LCD_PutStr(232, STATUS_H + 40, "mV", FONT_TINY, TEXT_PRIMARY, C_BLACK);

	snprintf(text, sizeof(text), "Current  = %d mA    ", bms.CurrentRegisters.CC2Current);
	LCD_PutStr(16, STATUS_H + 56, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);

//	snprintf(text, sizeof(text), "Passed Q = %d mAs    ",
//			(int) (bms.Accumulator.accumulatedCharge & 0xFFFFFFFF) / 4);
	snprintf(text, sizeof(text), "Passed Q = %d.%03d Ah    ",
			((((int) (bms.Accumulator.accumulatedCharge & 0xFFFFFFFF))>=0?1:-1) * abs((int) (bms.Accumulator.accumulatedCharge & 0xFFFFFFFF) / 4) / 3600000),
			(abs((int) (bms.Accumulator.accumulatedCharge & 0xFFFFFFFF) / 4) / 3600 % 1000));
	LCD_PutStr(16, STATUS_H + 72, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);

	snprintf(text, sizeof(text), "Passed T = %u s    ",
			(unsigned) (bms.Accumulator.passedTime / 4));
	LCD_PutStr(16, STATUS_H + 88, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);

	if (balancing_is_manual_override_active())
		snprintf(text, sizeof(text), "Balancing: ON  (mask=0x%X)   ",
				balancing_get_active_mask());
	else
		snprintf(text, sizeof(text), "Balancing: OFF               ");
	LCD_PutStr(16, STATUS_H + 104, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);
}

static void update_settings_display(void) {
	snprintf(text, sizeof(text), "Ambient: %4u.%02u lux  ",
			(unsigned) ui_ctrl_readBrightness() / 100, (unsigned) ui_ctrl_readBrightness() % 100);
	LCD_PutStr(16, STATUS_H + 12, text, FONT_SMALL, TEXT_PRIMARY, C_BLACK);
	snprintf(text, sizeof(text), "Display brightness: %u%%    ",
			(unsigned) ui_ctrl_readBacklightPercent());
	LCD_PutStr(16, STATUS_H + 40, text, FONT_SMALL, TEXT_PRIMARY, C_BLACK);
}

static void update_settings_adc1(void) {
	static uint8_t downsample = 0;
	if(downsample++<10)
		return;
	downsample = 0;
	adc_convert_data();
	snprintf(text, sizeof(text),"v_in       : %8u : %7ld mV", adc_data.raw.v_in   , adc_data.converted.v_in  );
	LCD_PutStr(16, STATUS_H + 8, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);
	snprintf(text, sizeof(text),"v_out      : %8u : %7ld mV", adc_data.raw.v_out  , adc_data.converted.v_out );
	LCD_PutStr(16, STATUS_H + 23, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);
	snprintf(text, sizeof(text),"v_term     : %8u : %7ld mV", adc_data.raw.v_term , adc_data.converted.v_term);
	LCD_PutStr(16, STATUS_H + 38, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);
	snprintf(text, sizeof(text),"v_hv       : %8u : %7ld mV", adc_data.raw.v_hv   , adc_data.converted.v_hv  );
	LCD_PutStr(16, STATUS_H + 53, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);
	snprintf(text, sizeof(text),"i_bat      : %8u : %7d mA",  adc_data.raw.i_bat  , adc_data.converted.i_bat );
	LCD_PutStr(16, STATUS_H + 68, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);
	snprintf(text, sizeof(text),"i_out      : %8u : %7d mA",  adc_data.raw.i_out  , adc_data.converted.i_out );
	LCD_PutStr(16, STATUS_H + 83, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);
	snprintf(text, sizeof(text),"i_iso      : %8u : %7d uA",  adc_data.raw.i_iso  , adc_data.converted.i_iso );
	LCD_PutStr(16, STATUS_H + 98, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);

	snprintf(text, sizeof(text),"Ext V_Term : %8li : %7li mV", adc_data.ext_adc_data[0], adc_data.converted.v_term_ext_mv_filt);
	LCD_PutStr(16, STATUS_H + 128, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);
	snprintf(text, sizeof(text),"Ext I_Out  : %8li : %7li mA", adc_data.ext_adc_data[1], adc_data.converted.i_out_ext_mA_filt );
	LCD_PutStr(16, STATUS_H + 143, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);
	snprintf(text, sizeof(text),"Ext V_Sns  : %8li : %7li uV", adc_data.ext_adc_data[2], adc_data.converted.v_sens_ext_uv_filt);
	LCD_PutStr(16, STATUS_H + 158, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);
	snprintf(text, sizeof(text),"Ext I_Iso  : %8li : %7li uA", adc_data.ext_adc_data[3], adc_data.converted.i_iso_ext_uA_filt );
	LCD_PutStr(16, STATUS_H + 173, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);
}

/**
 * @brief Colour for a protection level.
 * @param level Protection level.
 * @param ok_color Colour used for OK.
 */
static UG_COLOR level_color(protection_level_t level, UG_COLOR ok_color) {
	if (level == PROTECTION_LEVEL_ERROR)
		return C_RED;
	if (level == PROTECTION_LEVEL_WARNING)
		return C_YELLOW;
	return ok_color;
}

/**
 * @brief Draws one NTC row: value or OPEN, coloured by protection level.
 * @param y Row position.
 * @param name Row label.
 * @param raw Raw ADC value.
 * @param temp Converted temperature in degC.
 * @param src Matching protection source.
 */
static void draw_temp_row(int16_t y, const char *name, uint16_t raw,
		int16_t temp, protection_source_t src) {
	if (temp <= PROTECTION_TEMP_ERROR_OPEN_NTC)
		snprintf(text, sizeof(text), "%-14s: %8u : %7s   ", name, raw, "OPEN");
	else
		snprintf(text, sizeof(text), "%-14s: %8u : %7i \260C", name, raw, temp);
	LCD_PutStr(16, y, text, FONT_TINY, level_color(protection_get_level(src), C_WHITE), C_BLACK);
}

static void update_settings_adc2(void) {
	static uint8_t downsample = 0;
	if(downsample++<10)
		return;
	downsample = 0;
	adc_convert_data();
	snprintf(text, sizeof(text), "v_3v3         : %8u : %7u mV",			adc_data.raw.v_3v3, adc_data.converted.v_3v3);
	LCD_PutStr(16, STATUS_H + 8, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);
	draw_temp_row(STATUS_H + 23, "temp_sec", adc_data.raw.temp_sec, adc_data.converted.temp_sec, PROTECTION_SRC_TEMP_SEC);
	snprintf(text, sizeof(text), "v_3v3a        : %8u : %7u mV",			adc_data.raw.v_3v3a, adc_data.converted.v_3v3a);
	LCD_PutStr(16, STATUS_H + 38, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);
	draw_temp_row(STATUS_H + 53, "temp_inductor", adc_data.raw.temp_trafo, adc_data.converted.temp_trafo, PROTECTION_SRC_TEMP_TRAFO);
	draw_temp_row(STATUS_H + 68, "temp_current", adc_data.raw.temp_current, adc_data.converted.temp_current, PROTECTION_SRC_TEMP_CURRENT);
	draw_temp_row(STATUS_H + 83, "temp_prim", adc_data.raw.temp_prim, adc_data.converted.temp_prim, PROTECTION_SRC_TEMP_PRIM);
	snprintf(text, sizeof(text), "v_15v         : %8u : %7u mV",			adc_data.raw.v_15v, adc_data.converted.v_15v);
	LCD_PutStr(16, STATUS_H + 98, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);
	snprintf(text, sizeof(text), "v_vcc         : %8u : %7u mV",			adc_data.raw.v_vcc, adc_data.converted.v_vcc);
	LCD_PutStr(16, STATUS_H + 113, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);
	snprintf(text, sizeof(text), "v_5v          : %8u : %7u mV",			adc_data.raw.v_5v, adc_data.converted.v_5v);
	LCD_PutStr(16, STATUS_H + 128, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);
	snprintf(text, sizeof(text), "int_temp      : %8u : %7i \260C",			adc_data.raw.int_temp, adc_data.converted.int_temp);
	LCD_PutStr(16, STATUS_H + 143, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);
	snprintf(text, sizeof(text), "v_bat         : %8u : %7u mV",			adc_data.raw.v_bat, adc_data.converted.v_bat);
	LCD_PutStr(16, STATUS_H + 158, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);
	snprintf(text, sizeof(text), "v_ref_int     : %8u : %7u mV",			adc_data.raw.v_ref_int, adc_data.converted.v_ref_int);
	LCD_PutStr(16, STATUS_H + 173, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);

}

static void update_settings_protection(void) {
	static const protection_source_t sources[] = {
		PROTECTION_SRC_TEMP_SEC, PROTECTION_SRC_TEMP_TRAFO,
		PROTECTION_SRC_TEMP_CURRENT, PROTECTION_SRC_TEMP_PRIM,
		PROTECTION_SRC_OVP, PROTECTION_SRC_OCP,
		PROTECTION_SRC_LIMIT_V, PROTECTION_SRC_LIMIT_I,
		PROTECTION_SRC_BMS_STALE, PROTECTION_SRC_EXT_ADC,
	};
	static const char *const level_text[] = { "OK", "WARN", "ERROR" };
	const int16_t temps[] = {
		adc_data.converted.temp_sec, adc_data.converted.temp_trafo,
		adc_data.converted.temp_current, adc_data.converted.temp_prim,
	};
	static uint8_t downsample = 0;
	if (downsample++ < 10)
		return;
	downsample = 0;
	adc_convert_data();

	for (unsigned i = 0; i < sizeof(sources) / sizeof(sources[0]); i++) {
		protection_level_t level = protection_get_level(sources[i]);
		int n = snprintf(text, sizeof(text), "%-13s %-6s", protection_source_name(sources[i]), level_text[level]);
		if (i < 4 && n > 0) {
			if (temps[i] <= PROTECTION_TEMP_ERROR_OPEN_NTC)
				snprintf(text + n, sizeof(text) - n, "  OPEN  ");
			else
				snprintf(text + n, sizeof(text) - n, "%4i \260C", temps[i]);
		}
		LCD_PutStr(16, STATUS_H + 8 + i * 15, text, FONT_TINY, level_color(level, C_GREEN), C_BLACK);
	}
}

/**
 * @brief Draws the error log, newest entry first.
 * @param first Entry in the top row, 0 = newest.
 */
void display_error_log(uint8_t first) {
	char line2[sizeof(text)];

	UG_FillFrame(0, STATUS_H, LCD_WIDTH - 1, FOOTER_Y - 1, C_BLACK);
	if (error_log_count() == 0)
		LCD_PutStr(16, STATUS_H + 12, "No entries", FONT_SMALL, TEXT_PRIMARY, C_BLACK);
	for (uint8_t i = 0; i < DISPLAY_ERROR_LOG_ROWS && first + i < error_log_count(); i++) {
		int16_t y = STATUS_H + 5 + i * 31;

		if (!error_log_format(first + i, text, line2, 39)) { // 39: width of the screen
			strcpy(text, "(unreadable)");
			line2[0] = '\0';
		}
		LCD_PutStr(6, y, text, FONT_TINY, TEXT_PRIMARY, C_BLACK);
		LCD_PutStr(14, y + 14, line2, FONT_TINY, TEXT_SECONDARY, C_BLACK);
	}
}

/**
 * @brief Draws the service PIN entry.
 * @param digits Entered digits (digits[pos] is the one being dialed).
 * @param pos Current digit, 0..3.
 */
void display_service_pin(const uint8_t *digits, uint8_t pos) {
	UG_FillFrame(0, STATUS_H, LCD_WIDTH - 1, FOOTER_Y - 1, C_BLACK);
	draw_status_bar(SETTINGS_ITEMS[STATEMACHINE_SETTINGS_MODE_SERVICE], C_SILVER);
	draw_footer("ESC: Back", "OK: Next");
	LCD_PutStr(16, STATUS_H + 16, "Enter PIN", FONT_SMALL, TEXT_PRIMARY, C_BLACK);

	for (uint8_t i = 0; i < 4; i++) {
		char c[2] = { (i < pos) ? '*' : (i == pos ? (char) ('0' + digits[i]) : '-'), 0 };
		int16_t x = LCD_WIDTH / 2 - 2 * 40 - 12 + i * 40;

		if (i == pos)
			UG_FillFrame(x - 4, STATUS_H + 60, x + 36, STATUS_H + 120, C_DIM_GRAY);
		LCD_PutStr(x, STATUS_H + 70, c, FONT_BIG, TEXT_PRIMARY,
				i == pos ? C_DIM_GRAY : C_BLACK);
	}
}

/** @brief Shows the wrong-PIN message in place of the PIN digits. */
void display_service_pin_wrong(void) {
	UG_FillFrame(0, STATUS_H + 60, LCD_WIDTH - 1, STATUS_H + 120, C_BLACK);
	LCD_PutStr(LCD_WIDTH / 2 - 54, STATUS_H + 80, "Wrong PIN", FONT_SMALL,
	C_RED, C_BLACK);
}

static void update_settings_storage(void) {
	snprintf(text, sizeof(text), "Battery: %u%% (ideal 50%%)", bms.charge_percentage);
	LCD_PutStr(16, STATUS_H + 70, text, FONT_SMALL, TEXT_SECONDARY, C_BLACK);
}

/** @brief Red status line on the Storage mode screen. */
void display_storage_message(const char *msg) {
	UG_FillFrame(0, STATUS_H + 100, LCD_WIDTH - 1, STATUS_H + 120, C_BLACK);
	LCD_PutStr(16, STATUS_H + 100, (char*) msg, FONT_SMALL, C_RED, C_BLACK);
}

void display_update_settings_detail(uint8_t submenu_index) {
	switch (submenu_index) {
	case STATEMACHINE_SETTINGS_MODE_BMS:
		update_settings_bms();
		break;
	case STATEMACHINE_SETTINGS_MODE_DISPLAY:
		update_settings_display();
		break;
	case STATEMACHINE_SETTINGS_MODE_ADC1:
		update_settings_adc1();
		break;
	case STATEMACHINE_SETTINGS_MODE_ADC2:
		update_settings_adc2();
		break;
	case STATEMACHINE_SETTINGS_MODE_PROTECTION:
		update_settings_protection();
		break;
	case STATEMACHINE_SETTINGS_MODE_STORAGE:
		update_settings_storage();
		break;
	default:
		break;
	}
}

/* ---------------------------------------------------------------------- */
/* Calibration (Settings > Calibration)                                   */
/* ---------------------------------------------------------------------- */

/* Non-blocking: called every statemachine tick (see display_calibration_update()),
 * so this must never sample/reconfigure the ADC itself -- it just reads
 * whatever calibration_peek_*() finds in adc_data right now. The ADC is
 * pointed at the right mode for ch once, when ch is armed (see
 * display_calibration_enter()/statemachine_step_calibration()), not here. */
static void draw_calibration_live(calibration_channel_t ch, int16_t y) {
	snprintf(text, sizeof(text), "Raw: %-8ld  %ld %s          ", (long) calibration_peek_raw(ch),
			(long) calibration_peek_converted(ch), calibration_channel_unit(ch));
	LCD_PutStr(16, y, text, FONT_SMALL, TEXT_PRIMARY, C_BLACK);

	if (calibration_has_ext(ch)) {
		snprintf(text, sizeof(text), "Ext: %ld %s          ",
				(long) calibration_peek_ext_converted(ch), calibration_channel_unit(ch));
	} else {
		snprintf(text, sizeof(text), "                        ");
	}
	LCD_PutStr(16, y + 16, text, FONT_SMALL, TEXT_PRIMARY, C_BLACK);

	int8_t e = calibration_ext_index(ch);
	snprintf(text, sizeof(text), e >= 0 ? "Range: %-6s       " : "                        ",
			e >= 0 ? ext_range_label((uint8_t) e, ext_range_active((uint8_t) e)) : "");
	LCD_PutStr(16, y + 32, text, FONT_SMALL, TEXT_PRIMARY, C_BLACK);
}

void display_calibration_enter(calibration_channel_t ch, uint8_t ui_state) {
	UG_FillFrame(0, STATUS_H, LCD_WIDTH - 1, FOOTER_Y - 1, C_BLACK);

	switch (ui_state) {
	case 0:
		draw_status_bar("Calibration", C_SILVER);
		draw_footer("ESC: Back", "OK: Select");
		break;
	case 1:
		snprintf(text, sizeof(text), "Calibration: %s", calibration_channel_name(ch));
		draw_status_bar(text, C_SILVER);
		LCD_PutStr(16, STATUS_H + 8, "Set input to 0", FONT_SMALL, TEXT_PRIMARY,
		C_BLACK);
		LCD_PutStr(16, STATUS_H + 28, "(short/disconnect as needed)",
		FONT_TINY, TEXT_SECONDARY, C_BLACK);
		draw_footer("ESC: Cancel", "OK: Zero");
		break;
	case 2:
		snprintf(text, sizeof(text), "Calibration: %s", calibration_channel_name(ch));
		draw_status_bar(text, C_SILVER);
		LCD_PutStr(16, STATUS_H + 8, "Apply known reference,", FONT_SMALL,
		TEXT_PRIMARY, C_BLACK);
		LCD_PutStr(16, STATUS_H + 28, "dial in its value:", FONT_SMALL,
		TEXT_PRIMARY, C_BLACK);
		draw_footer("ESC: Skip", "OK: Set gain");
		break;
	case 3:
		snprintf(text, sizeof(text), "Calibration: %s", calibration_channel_name(ch));
		draw_status_bar(text, C_SILVER);
		LCD_PutStr(16, STATUS_H + 8, "Gain calibration failed!", FONT_SMALL,
		C_RED, C_BLACK);
		LCD_PutStr(16, STATUS_H + 28, "Check reference value & retry",
		FONT_TINY, TEXT_SECONDARY, C_BLACK);
		draw_footer("ESC: Skip", "OK: Retry");
		break;
	case 4:
		snprintf(text, sizeof(text), "Calibration: %s", calibration_channel_name(ch));
		draw_status_bar(text, C_SILVER);
		LCD_PutStr(16, STATUS_H + 8, "Interpolate skipped", FONT_SMALL,
		TEXT_PRIMARY, C_BLACK);
		LCD_PutStr(16, STATUS_H + 28, "ranges?", FONT_SMALL, TEXT_PRIMARY,
		C_BLACK);
		draw_footer("ESC: Keep", "OK: Interpolate");
		break;
	case 5: { // reference outside 10..100 % of the active range
		int8_t e = calibration_ext_index(ch);

		snprintf(text, sizeof(text), "Calibration: %s", calibration_channel_name(ch));
		draw_status_bar(text, C_SILVER);
		LCD_PutStr(16, STATUS_H + 8, "Reference out of range!", FONT_SMALL,
		C_RED, C_BLACK);
		LCD_PutStr(16, STATUS_H + 28, "Use 10..100 % of a range:", FONT_TINY,
		TEXT_SECONDARY, C_BLACK);
		if (e >= 0) {
			snprintf(text, sizeof(text), "%s, %s, %s, %s",
					ext_range_label((uint8_t) e, 0), ext_range_label((uint8_t) e, 1),
					ext_range_label((uint8_t) e, 2), ext_range_label((uint8_t) e, 3));
			LCD_PutStr(16, STATUS_H + 40, text, FONT_TINY, TEXT_SECONDARY, C_BLACK);
		}
		draw_footer("ESC: Skip", "OK: Retry");
		break;
	}
	case 6: // gain stored, next range
		snprintf(text, sizeof(text), "Calibration: %s", calibration_channel_name(ch));
		draw_status_bar(text, C_SILVER);
		LCD_PutStr(16, STATUS_H + 8, "Apply known reference,", FONT_SMALL,
		TEXT_PRIMARY, C_BLACK);
		LCD_PutStr(16, STATUS_H + 28, "dial in its value:", FONT_SMALL,
		TEXT_PRIMARY, C_BLACK);
		draw_footer("ESC: Done", "OK: Set gain");
		snprintf(text, sizeof(text), "Gain stored, ranges done: %d/%d",
				__builtin_popcount(calibration_gain_ranges_done(ch)), EXT_RANGE_COUNT);
		LCD_PutStr(16, STATUS_H + 140, text, FONT_TINY, C_GREEN, C_BLACK);
		break;
	default:
		break;
	}
}

void display_calibration_update(calibration_channel_t ch, uint8_t ui_state,
		float reference_value) {
	switch (ui_state) {
	case 0:
		for (uint8_t i = 0; i < CAL_CH_COUNT; i++) {
			int16_t y = STATUS_H + 8 + i * 20;
			uint8_t selected = (i == ch);

			snprintf(text, sizeof(text), " %-6s (%s)                ",
					calibration_channel_name((calibration_channel_t) i),
					calibration_channel_unit((calibration_channel_t) i));
			LCD_PutStr(selected ? 14 : 6, y, text, FONT_TINY, TEXT_PRIMARY,
			C_BLACK);
			if (selected)
				LCD_PutStr(6, y, "> ", FONT_TINY, TEXT_PRIMARY, C_BLACK);
		}
		break;
	case 1:
		draw_calibration_live(ch, STATUS_H + 60);
		break;
	case 2:
		snprintf(text, sizeof(text), "Reference: %ld %s        ", (long) reference_value,
				calibration_channel_unit(ch));
		LCD_PutStr(16, STATUS_H + 52, text, FONT_SMALL, TEXT_PRIMARY, C_BLACK);
		draw_calibration_live(ch, STATUS_H + 76);
		break;
	default:
		break;
	}
}
