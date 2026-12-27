/*
 * ext_range.h
 *
 * PGA ranges of the external ADC (ADS131M04). Four ranges per channel
 * (gain 1/4/8/32), a per-mode policy (mode_table.h: AUTO or a fixed
 * range), auto-ranging and the conversion of the raw counts with the
 * per-range calibration (config_store.h, ext_cal).
 *
 * Channel index = ADS131M04 channel. Values: V_TERM mV, I_OUT mA,
 * V_SENS uV, I_ISO uA.
 *
 * Split of work: ext_range_on_frame() runs in the SPI-complete ISR (settle
 * counters, range switch, conversion); everything else runs in main context.
 *
 *  Created on: Nov 21, 2026
 *      Author: ahorat
 */

#ifndef INC_EXT_RANGE_H_
#define INC_EXT_RANGE_H_

#include <stdint.h>
#include "ads131m04.h"
#include "statemachine.h"

#define EXT_RANGE_CH_COUNT 4
#define EXT_RANGE_COUNT    4
/* Policy value: pick the range automatically (else a fixed range 0..3). */
#define EXT_RANGE_AUTO     0xFF
/* Frames a channel is held after its gain changed (filter settling). */
#define EXT_RANGE_SETTLE_FRAMES 3

typedef enum {
	EXT_CH_V_TERM = 0,
	EXT_CH_I_OUT,
	EXT_CH_V_SENS,
	EXT_CH_I_ISO
} ext_range_ch_t;

/** @brief Loads the conversion tables from config_store; all ranges 0. */
void ext_range_init(void);

/**
 * @brief Handles one received frame (SPI-complete ISR, after
 * ADS131M04_handleSPIComplete()): settling, range switch, conversion.
 */
void ext_range_on_frame(ADS131M04_handle *handle);

/** @brief Last converted value of ch (ISR-safe, one aligned word). */
int32_t ext_range_value(uint8_t ch);

/** @brief Same as ext_range_value(), unrounded (e.g. nA resolution of I_ISO). */
float ext_range_value_f(uint8_t ch);

/** @brief Applies the mode's per-channel policy (mode_table.h). */
void ext_range_apply_mode(statemachine_modes_t mode);

/**
 * @brief Sets the policy of one channel.
 * @param policy EXT_RANGE_AUTO or fixed range 0..3.
 */
void ext_range_set(uint8_t ch, uint8_t policy);

/** @brief Suspends (1) or resumes (0) the auto-ranging of ch. */
void ext_range_auto_hold(uint8_t ch, uint8_t hold);

/** @brief Auto-ranging, once per statemachine tick, before protection. */
void ext_range_step(void);

/** @brief Range of the value in ext_range_value() (0..3). */
uint8_t ext_range_active(uint8_t ch);
uint8_t ext_range_is_auto(uint8_t ch);
/** @brief 1 while a range change is not settled yet. */
uint8_t ext_range_settling(uint8_t ch);
/** @brief Raw reading at 95 % of full scale or more (or clipped). */
uint8_t ext_range_overrange(uint8_t ch);
/**
 * @brief Overrange shown as OL: fixed range or range 0 (an AUTO channel
 * above range 0 only switches down). Protection trips at range 0 only.
 */
uint8_t ext_range_is_over(uint8_t ch);
/** @brief Encoder selection of ch: 0 = AUTO, 1..4 = fixed range 0..3. */
uint8_t ext_range_selection(uint8_t ch);

/** @brief Label of a range, e.g. "100 V". */
const char *ext_range_label(uint8_t ch, uint8_t range);
/** @brief Label value of a range in the channel's unit. */
int32_t ext_range_label_value(uint8_t ch, uint8_t range);
/** @brief Nominal unit per count of a range (no calibration trim). */
float ext_range_nominal_gain(uint8_t ch, uint8_t range);
/** @brief log2 of the PGA gain of a range (0, 2, 3, 5). */
uint8_t ext_range_log2_gain(uint8_t range);
/** @brief Offset of a range in raw counts, from the calibration. */
int32_t ext_range_offset_counts(uint8_t ch, uint8_t range);

/** @brief Input-referred uV <-> raw counts at a range (rounded). */
int32_t ext_range_counts_to_uv(uint8_t range, int32_t counts);
int32_t ext_range_uv_to_counts(uint8_t range, int32_t uv);

/** @brief Recomputes one range's conversion from config_store.ext_cal. */
void ext_range_reload(uint8_t ch, uint8_t range);

#endif /* INC_EXT_RANGE_H_ */
