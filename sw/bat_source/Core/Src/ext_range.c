/*
 * ext_range.c
 *
 * See ext_range.h.
 *
 *  Created on: Nov 21, 2026
 *      Author: ahorat
 */

#include "ext_range.h"
#include "adc.h"
#include "config_store.h"
#include "mode_table.h"
#include "stm32g4xx_hal.h"
#include <stdlib.h>

extern ADS131M04_handle ext_adc;

// Raw magnitude from which a channel counts as overranged (95 % of 2^23).
#define OVERRANGE_COUNTS (ADC_EXT_FS_COUNTS / 100 * 95)
// Auto-ranging: down at 95 % of the range's full scale ...
#define DOWN_PERCENT 95
// ... up below 90 % of the next range's label for UP_TICKS ticks (0.5 s).
#define UP_PERCENT   90
#define UP_TICKS     25

static const uint8_t RANGE_GAIN[EXT_RANGE_COUNT] = { 1, 4, 8, 32 };
static const uint8_t RANGE_LOG2[EXT_RANGE_COUNT] = { 0, 2, 3, 5 };
static const uint16_t RANGE_CODE[EXT_RANGE_COUNT] = { ADS131M04_FLAG_GAIN_1,
		ADS131M04_FLAG_GAIN_4, ADS131M04_FLAG_GAIN_8, ADS131M04_FLAG_GAIN_32 };

// Unit per count at gain 1.
static const float NOMINAL[EXT_RANGE_CH_COUNT] = { ADC_EXT_VTERM_GAIN_MV,
		ADC_EXT_IOUT_GAIN_mA, ADC_EXT_VSENS_GAIN_UV, ADC_EXT_IISO_GAIN_UA };

static const int32_t LABEL_VALUE[EXT_RANGE_CH_COUNT][EXT_RANGE_COUNT] = {
	[EXT_CH_V_TERM] = { 1000000, 300000, 100000, 30000 }, // mV
	[EXT_CH_I_OUT]  = { 10000, 3000, 1000, 300 },         // mA
	[EXT_CH_V_SENS] = { 5000000, 1000000, 500000, 100000 }, // uV
	[EXT_CH_I_ISO]  = { 10000, 3000, 1000, 300 },         // uA
};

static const char *const LABEL_TEXT[EXT_RANGE_CH_COUNT][EXT_RANGE_COUNT] = {
	[EXT_CH_V_TERM] = { "1000 V", "300 V", "100 V", "30 V" },
	[EXT_CH_I_OUT]  = { "10 A", "3 A", "1 A", "300 mA" },
	[EXT_CH_V_SENS] = { "5 V", "1 V", "500 mV", "100 mV" },
	[EXT_CH_I_ISO]  = { "10 mA", "3 mA", "1 mA", "300 uA" },
};

typedef struct {
	// Main context.
	uint8_t policy;   // EXT_RANGE_AUTO or fixed range
	uint8_t target;   // range requested from the ADC
	uint8_t hold;     // auto-ranging suspended
	uint8_t up_ticks; // consecutive ticks below the up threshold
	// ISR (read by main).
	volatile uint8_t active;  // range of value[]
	volatile uint8_t settle;  // frames still to discard
	volatile uint8_t over;
	uint8_t pending;          // range after the settling
} ch_state_t;

static ch_state_t st[EXT_RANGE_CH_COUNT];
static volatile int32_t value[EXT_RANGE_CH_COUNT];
static volatile float value_f[EXT_RANGE_CH_COUNT]; // same, unrounded
// Conversion tables, updated in a critical section (read by the ISR).
static int32_t offset_counts[EXT_RANGE_CH_COUNT][EXT_RANGE_COUNT];
static float gain[EXT_RANGE_CH_COUNT][EXT_RANGE_COUNT];
// GAIN register value last requested (main) / last seen on a WREG (ISR).
static uint16_t reg_requested;
static uint16_t reg_applied;

static uint8_t clamp_range(uint8_t range) {
	return range < EXT_RANGE_COUNT ? range : EXT_RANGE_COUNT - 1;
}

int32_t ext_range_counts_to_uv(uint8_t range, int32_t counts) {
	int64_t den = (int64_t) RANGE_GAIN[range] * ADC_EXT_FS_COUNTS;
	int64_t num = (int64_t) counts * ADC_EXT_VREF_UV;
	return (int32_t) ((num + (num < 0 ? -den / 2 : den / 2)) / den);
}

int32_t ext_range_uv_to_counts(uint8_t range, int32_t uv) {
	int64_t num = (int64_t) uv * RANGE_GAIN[range] * ADC_EXT_FS_COUNTS;
	return (int32_t) ((num + (num < 0 ? -ADC_EXT_VREF_UV / 2 : ADC_EXT_VREF_UV / 2))
			/ ADC_EXT_VREF_UV);
}

float ext_range_nominal_gain(uint8_t ch, uint8_t range) {
	return NOMINAL[ch] / (float) RANGE_GAIN[range];
}

uint8_t ext_range_log2_gain(uint8_t range) {
	return RANGE_LOG2[range];
}

const char *ext_range_label(uint8_t ch, uint8_t range) {
	return LABEL_TEXT[ch][range];
}

int32_t ext_range_label_value(uint8_t ch, uint8_t range) {
	return LABEL_VALUE[ch][range];
}

int32_t ext_range_offset_counts(uint8_t ch, uint8_t range) {
	return offset_counts[ch][range];
}

void ext_range_reload(uint8_t ch, uint8_t range) {
	const ext_range_cal_t *k = &config_store.calibration.ext_cal[ch][range];
	int32_t off = ext_range_uv_to_counts(range, k->offset_uv);
	float g = ext_range_nominal_gain(ch, range) * (1.0f + (float) k->gain_trim * 1e-5f);
	uint32_t primask = __get_PRIMASK();

	__disable_irq();
	offset_counts[ch][range] = off;
	gain[ch][range] = g;
	__set_PRIMASK(primask);
}

void ext_range_init(void) {
	for (uint8_t c = 0; c < EXT_RANGE_CH_COUNT; c++) {
		st[c] = (ch_state_t) { 0 };
		for (uint8_t r = 0; r < EXT_RANGE_COUNT; r++)
			ext_range_reload(c, r);
	}
	reg_requested = 0;
	reg_applied = 0;
}

/**
 * @brief Starts the settling of the channels whose PGA field differs from
 * the last GAIN value seen. The WREG frame itself still carries a valid
 * conversion of the old range.
 * @param reg GAIN register value carried by the frame just received.
 */
static void start_settling(uint16_t reg) {
	for (uint8_t c = 0; c < EXT_RANGE_CH_COUNT; c++) {
		uint16_t code = (reg >> (4 * c)) & 0x7;

		if (code == ((reg_applied >> (4 * c)) & 0x7))
			continue;
		for (uint8_t r = 0; r < EXT_RANGE_COUNT; r++) {
			if (RANGE_CODE[r] == code)
				st[c].pending = r;
		}
		st[c].settle = EXT_RANGE_SETTLE_FRAMES;
	}
	reg_applied = reg;
}

void ext_range_on_frame(ADS131M04_handle *handle) {
	for (uint8_t c = 0; c < EXT_RANGE_CH_COUNT; c++) {
		ch_state_t *s = &st[c];

		if (s->settle) { // value and cal stay as they were
			s->settle--;
			continue;
		}
		if (!handle->frame_ok)
			continue;
		s->active = s->pending; // first settled frame: cal switches here
		int32_t raw = handle->channelData[c];
		s->over = labs(raw) >= OVERRANGE_COUNTS;
		value_f[c] = (float) (raw - offset_counts[c][s->active])
				* gain[c][s->active];
		value[c] = (int32_t) value_f[c];
	}
	if (handle->gain_sent_flag) {
		handle->gain_sent_flag = 0;
		start_settling(handle->gain_sent);
	}
}

int32_t ext_range_value(uint8_t ch) {
	return value[ch];
}

float ext_range_value_f(uint8_t ch) {
	return value_f[ch];
}

/** @brief Requests the GAIN register for the current targets, if changed. */
static void send_gain(void) {
	uint16_t reg = 0;

	for (uint8_t c = 0; c < EXT_RANGE_CH_COUNT; c++)
		reg |= (uint16_t) (RANGE_CODE[st[c].target] << (4 * c));
	if (reg != reg_requested) {
		reg_requested = reg;
		ADS131M04_requestGain(&ext_adc, reg);
	}
}

void ext_range_apply_mode(statemachine_modes_t mode) {
	const mode_descriptor_t *d = mode_table_get(mode);

	for (uint8_t c = 0; c < EXT_RANGE_CH_COUNT; c++) {
		uint8_t p = d ? d->ext_range[c] : 0;

		st[c].policy = p;
		st[c].target = (p == EXT_RANGE_AUTO) ? 0 : clamp_range(p); // AUTO starts wide
		st[c].hold = 0;
		st[c].up_ticks = 0;
	}
	send_gain();
}

void ext_range_set(uint8_t ch, uint8_t policy) {
	st[ch].policy = policy;
	if (policy != EXT_RANGE_AUTO)
		st[ch].target = clamp_range(policy);
	st[ch].up_ticks = 0;
	send_gain();
}

void ext_range_auto_hold(uint8_t ch, uint8_t hold) {
	st[ch].hold = hold; // called every tick: ext_range_step() clears up_ticks while held
}

uint8_t ext_range_active(uint8_t ch) {
	return st[ch].active;
}

uint8_t ext_range_is_auto(uint8_t ch) {
	return st[ch].policy == EXT_RANGE_AUTO;
}

uint8_t ext_range_settling(uint8_t ch) {
	const ch_state_t *s = &st[ch];

	return s->settle || s->pending != s->active || s->target != s->active;
}

uint8_t ext_range_overrange(uint8_t ch) {
	return st[ch].over;
}

uint8_t ext_range_is_over(uint8_t ch) {
	return st[ch].over && (!ext_range_is_auto(ch) || st[ch].active == 0);
}

uint8_t ext_range_selection(uint8_t ch) {
	return ext_range_is_auto(ch) ? 0 : (uint8_t) (st[ch].target + 1);
}

/** @brief One auto-ranging decision for ch. */
static void auto_range(uint8_t ch) {
	ch_state_t *s = &st[ch];
	uint8_t r = s->active;
	int32_t v = labs(value[ch]);
	int32_t full_scale = (int32_t) (ext_range_nominal_gain(ch, r) * (float) ADC_EXT_FS_COUNTS);

	if (r > 0 && (s->over || v >= full_scale / 100 * DOWN_PERCENT)) {
		s->target = s->over ? 0 : r - 1; // clipped: widest range at once
		s->up_ticks = 0;
		send_gain();
	} else if (r < EXT_RANGE_COUNT - 1
			&& v < LABEL_VALUE[ch][r + 1] / 100 * UP_PERCENT) {
		if (++s->up_ticks >= UP_TICKS) {
			s->target = r + 1;
			s->up_ticks = 0;
			send_gain();
		}
	} else {
		s->up_ticks = 0;
	}
}

void ext_range_step(void) {
	for (uint8_t c = 0; c < EXT_RANGE_CH_COUNT; c++) {
		if (st[c].policy != EXT_RANGE_AUTO || st[c].hold || ext_range_settling(c))
			st[c].up_ticks = 0;
		else
			auto_range(c);
	}
}
