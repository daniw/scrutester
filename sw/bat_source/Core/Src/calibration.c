/*
 * calibration.c
 *
 * See calibration.h.
 */

#include "calibration.h"
#include "adc.h"
#include "config_store.h"
#include "ext_range.h"
#include "watchdog.h"
#include "statemachine.h"
#include "stm32g4xx_hal.h"
#include <math.h>

extern ADC_MEAS_DATA adc_data;
extern statemachine_t statemachine_handle;

#define CALIBRATION_SAMPLE_COUNT 8
#define CALIBRATION_SAMPLE_DELAY_MS 1
// Ext zero sweep: one sample per ~frame (4 ms), wait for a range switch.
#define CALIBRATION_EXT_SAMPLE_DELAY_MS 5
#define CALIBRATION_RANGE_WAIT_MS 100
// Auto-ranging for gainCal: stable for this many ticks, give up after the other.
#define CALIBRATION_AUTO_STABLE_TICKS 30
#define CALIBRATION_AUTO_TIMEOUT_TICKS 200

/* Bounds for a computed/supplied gain to be accepted by
 * calibration_set_gain()/calibration_set_gain_raw(). The real per-channel
 * gains (adc.h's ADC_*_GAIN_* / ADC_EXT_*_GAIN_* constants) range from
 * about 0.0014 (ADC_EXT_IISO_GAIN_UA) to about 296 (ADC_VTERM_GAIN_MV) --
 * i.e. roughly 0.001..300. CALIBRATION_GAIN_MAX_MAGNITUDE is set to
 * 10000, about 33x the largest real gain: generous enough that no
 * legitimate calibration (sampled or hand-typed) is ever rejected, but
 * still tight enough to catch the actual failure mode -- raw barely
 * moving off the offset (a couple of ADC counts) while a large reference
 * was dialed in/typed, e.g. a disconnected or short-circuited input --
 * which otherwise produces a gain in the thousands-to-millions range.
 * A gain of exactly 0 (or too small to be distinguishable from 0 in
 * practice) is never valid either: it corresponds to raw == offset or a
 * zero reference, both of which mean "no real second calibration point
 * was actually applied". */
#define CALIBRATION_GAIN_MAX_MAGNITUDE 10000.0f
#define CALIBRATION_GAIN_MIN_MAGNITUDE 1e-6f

static uint8_t calibration_gain_valid(float gain) {
	float mag = fabsf(gain);
	return isfinite(gain) && mag >= CALIBRATION_GAIN_MIN_MAGNITUDE
			&& mag <= CALIBRATION_GAIN_MAX_MAGNITUDE;
}

static const char *const CAL_CHANNEL_NAMES[CAL_CH_COUNT] = {
		[CAL_CH_V_TERM] = "V_TERM",
		[CAL_CH_V_SENS] = "V_SENS",
		[CAL_CH_V_OUT] = "V_OUT",
		[CAL_CH_V_HV] = "V_HV",
		[CAL_CH_I_OUT] = "I_OUT",
		[CAL_CH_I_ISO] = "I_ISO",
		[CAL_CH_V_IN] = "V_IN", };

static const char *const CAL_CHANNEL_UNITS[CAL_CH_COUNT] = {
		[CAL_CH_V_TERM] = "mV",
		[CAL_CH_V_SENS] = "uV",
		[CAL_CH_V_OUT] = "mV",
		[CAL_CH_V_HV] = "mV",
		[CAL_CH_I_OUT] = "mA",
		[CAL_CH_I_ISO] = "uA",
		[CAL_CH_V_IN] = "mV", };

const char* calibration_channel_name(calibration_channel_t ch) {
	if (ch >= CAL_CH_COUNT)
		return "?";
	return CAL_CHANNEL_NAMES[ch];
}

const char* calibration_channel_unit(calibration_channel_t ch) {
	if (ch >= CAL_CH_COUNT)
		return "?";
	return CAL_CHANNEL_UNITS[ch];
}

/* V_OUT/V_HV (and I_ISO's injected channel) are only sampled by ADC4/5
 * while adc_configure_mode() has configured them for a specific
 * statemachine mode (see adc.c) - the Settings/Calibration screen
 * itself never does, since it never drives the output. Point the
 * relevant ADC(s) at the right channel before sampling; harmless to
 * call repeatedly (aux IO / output-enable are untouched by this call). */
void calibration_ensure_adc_mode(calibration_channel_t ch) {
	switch (ch) {
	case CAL_CH_V_OUT:
		adc_configure_mode(STATEMACHINE_MODE_60V_OUT);
		break;
	case CAL_CH_V_HV:
	case CAL_CH_I_ISO:
		adc_configure_mode(STATEMACHINE_MODE_ISOMETER);
		break;
	default:
		adc_configure_mode(STATEMACHINE_MODE_SETTINGS);
		break;
	}
}

static int32_t calibration_sample_raw_once(calibration_channel_t ch) {
	switch (ch) {
	case CAL_CH_V_TERM:
		return (int32_t) adc_data.raw.v_term;
	case CAL_CH_V_SENS:
		return adc_data.ext_adc_data[2];
	case CAL_CH_V_OUT:
		return (int32_t) adc_data.raw.v_out;
	case CAL_CH_V_HV:
		return (int32_t) adc_data.raw.v_hv;
	case CAL_CH_I_OUT:
		return (int32_t) adc_data.raw.i_out;
	case CAL_CH_I_ISO:
		return (int32_t) adc_data.raw.i_iso;
	case CAL_CH_V_IN:
		return (int32_t) adc_data.raw.v_in;
	default:
		return 0;
	}
}

int32_t calibration_read_raw(calibration_channel_t ch) {
	int64_t sum = 0;

	calibration_ensure_adc_mode(ch);
	for (uint8_t i = 0; i < CALIBRATION_SAMPLE_COUNT; i++) {
		sum += calibration_sample_raw_once(ch);
		HAL_Delay(CALIBRATION_SAMPLE_DELAY_MS);
	}
	return (int32_t) (sum / CALIBRATION_SAMPLE_COUNT);
}

/* Non-blocking: no averaging, no calibration_ensure_adc_mode() call.
 * Relies on the caller having already armed ch (see calibration.h). */
int32_t calibration_peek_raw(calibration_channel_t ch) {
	return calibration_sample_raw_once(ch);
}

/* V_TERM/I_OUT/I_ISO each have an external-ADC (ADS131M04) counterpart
 * that is not itself a selectable calibration channel: it is sampled
 * continuously and independently by the ext ADC's own DRDY/SPI loop,
 * measuring the same physical quantity at the same time as the
 * internal channel. V_SENS exists on the ext ADC only. */
int8_t calibration_ext_index(calibration_channel_t ch) {
	switch (ch) {
	case CAL_CH_V_TERM:
		return EXT_CH_V_TERM;
	case CAL_CH_I_OUT:
		return EXT_CH_I_OUT;
	case CAL_CH_V_SENS:
		return EXT_CH_V_SENS;
	case CAL_CH_I_ISO:
		return EXT_CH_I_ISO;
	default:
		return -1;
	}
}

uint8_t calibration_has_ext(calibration_channel_t ch) {
	return ch != CAL_CH_V_SENS && calibration_ext_index(ch) >= 0;
}

/* Non-blocking counterpart -- see calibration_peek_raw()'s comment. */
int32_t calibration_peek_ext_converted(calibration_channel_t ch) {
	switch (ch) {
	case CAL_CH_V_TERM:
		return adc_data.converted.v_term_ext_mv;
	case CAL_CH_I_OUT:
		return adc_data.converted.i_out_ext_mA;
	case CAL_CH_I_ISO:
		return adc_data.converted.i_iso_ext_uA;
	default:
		return 0;
	}
}

int32_t calibration_read_ext_converted(calibration_channel_t ch) {
	calibration_ensure_adc_mode(ch);
	return calibration_peek_ext_converted(ch);
}

/* Samples the internal raw value for ch (same as calibration_read_raw())
 * and, when ch has an ext counterpart, its ext raw value (at the current
 * range) - both in the same CALIBRATION_SAMPLE_COUNT-iteration loop, so
 * both are averaged over the same sampling window. *raw_ext_out is left at
 * 0 when ch has no ext counterpart; for V_SENS *raw_out is the ext value. */
static void calibration_sample_pair(calibration_channel_t ch, int32_t *raw_out, int32_t *raw_ext_out) {
	int64_t sum = 0;
	int64_t sum_ext = 0;
	int8_t ext_index = calibration_has_ext(ch) ? calibration_ext_index(ch) : -1;

	calibration_ensure_adc_mode(ch);
	for (uint8_t i = 0; i < CALIBRATION_SAMPLE_COUNT; i++) {
		sum += calibration_sample_raw_once(ch);
		if (ext_index >= 0)
			sum_ext += adc_data.ext_adc_data[ext_index];
		HAL_Delay(CALIBRATION_SAMPLE_DELAY_MS);
	}
	*raw_out = (int32_t) (sum / CALIBRATION_SAMPLE_COUNT);
	*raw_ext_out = (int32_t) (sum_ext / CALIBRATION_SAMPLE_COUNT);
}

/* Non-blocking counterpart -- see calibration_peek_raw()'s comment. */
int32_t calibration_peek_converted(calibration_channel_t ch) {
	switch (ch) {
	case CAL_CH_V_TERM:
		return adc_data.converted.v_term;
	case CAL_CH_V_SENS:
		return adc_data.converted.v_sens_ext_uv;
	case CAL_CH_V_OUT:
		return (int32_t) adc_data.converted.v_out;
	case CAL_CH_V_HV:
		return (int32_t) adc_data.converted.v_hv;
	case CAL_CH_I_OUT:
		return adc_data.converted.i_out;
	case CAL_CH_I_ISO:
		return adc_data.converted.i_iso;
	case CAL_CH_V_IN:
		return adc_data.converted.v_in;
	default:
		return 0;
	}
}

int32_t calibration_read_converted(calibration_channel_t ch) {
	calibration_ensure_adc_mode(ch);
	return calibration_peek_converted(ch);
}

/* Internal-channel offset (V_SENS has none: ext only). */
static int32_t calibration_get_offset(calibration_channel_t ch) {
	switch (ch) {
	case CAL_CH_V_TERM:
		return adc_data.v_term_offset;
	case CAL_CH_V_OUT:
		return adc_data.v_out_offset;
	case CAL_CH_V_HV:
		return adc_data.v_hv_offset;
	case CAL_CH_I_OUT:
		return adc_data.i_out_offset;
	case CAL_CH_I_ISO:
		return adc_data.i_iso_offset;
	case CAL_CH_V_IN:
		return adc_data.v_in_offset;
	default:
		return 0;
	}
}

/* Stores the internal-channel offset in adc_data and config_store (no
 * EEPROM write). Nothing for V_SENS. */
static void calibration_store_offset(calibration_channel_t ch, int32_t raw) {
	switch (ch) {
	case CAL_CH_V_TERM:
		adc_data.v_term_offset = (uint16_t) raw;
		config_store.calibration.v_term_offset_mv = (uint16_t) raw;
		break;
	case CAL_CH_V_OUT:
		adc_data.v_out_offset = (uint16_t) raw;
		config_store.calibration.v_out_offset = (uint16_t) raw;
		break;
	case CAL_CH_V_HV:
		adc_data.v_hv_offset = (uint16_t) raw;
		config_store.calibration.v_hv_offset = (uint16_t) raw;
		break;
	case CAL_CH_I_OUT:
		adc_data.i_out_offset = (uint16_t) raw;
		config_store.calibration.i_out_offset_ma = (uint16_t) raw;
		break;
	case CAL_CH_I_ISO:
		adc_data.i_iso_offset = (uint16_t) raw;
		config_store.calibration.i_iso_offset_ua = (uint16_t) raw;
		break;
	case CAL_CH_V_IN:
		adc_data.v_in_offset = (uint16_t) raw;
		config_store.calibration.v_in_offset_mv = (uint16_t) raw;
		break;
	default:
		break;
	}
}

/* Same for the internal-channel gain. */
static void calibration_store_gain(calibration_channel_t ch, float gain) {
	switch (ch) {
	case CAL_CH_V_TERM:
		adc_data.v_term_gain = gain;
		config_store.calibration.v_term_gain = gain;
		break;
	case CAL_CH_V_OUT:
		adc_data.v_out_gain = gain;
		config_store.calibration.v_out_gain = gain;
		break;
	case CAL_CH_V_HV:
		adc_data.v_hv_gain = gain;
		config_store.calibration.v_hv_gain = gain;
		break;
	case CAL_CH_I_OUT:
		adc_data.i_out_gain = gain;
		config_store.calibration.i_out_gain = gain;
		break;
	case CAL_CH_I_ISO:
		adc_data.i_iso_gain = gain;
		config_store.calibration.i_iso_gain = gain;
		break;
	case CAL_CH_V_IN:
		adc_data.v_in_gain = gain;
		config_store.calibration.v_in_gain = gain;
		break;
	default:
		break;
	}
}

static int16_t calibration_to_i16(int32_t v) {
	return v > 32767 ? 32767 : (v < -32768 ? -32768 : (int16_t) v);
}

/* Stores an ext offset (raw counts at the range) as input-referred uV and
 * reloads the conversion. No EEPROM write. */
static void calibration_store_ext_offset(uint8_t e, uint8_t range, int32_t counts) {
	config_store.calibration.ext_cal[e][range].offset_uv =
			calibration_to_i16(ext_range_counts_to_uv(range, counts));
	ext_range_reload(e, range);
}

/* Converts a gain in unit per count at the range to the stored trim.
 * ERR if the gain is not plausible or the trim does not fit (+-32.7 %). */
static calibration_status_t calibration_ext_trim(uint8_t e, uint8_t range, float gain, int16_t *trim) {
	float t;

	if (!calibration_gain_valid(gain))
		return CALIBRATION_STATUS_ERR;
	t = (gain / ext_range_nominal_gain(e, range) - 1.0f) * 1e5f;
	if (t > 32767.0f || t < -32768.0f)
		return CALIBRATION_STATUS_ERR;
	*trim = (int16_t) (t + (t < 0.0f ? -0.5f : 0.5f));
	return CALIBRATION_STATUS_OK;
}

static void calibration_store_ext_trim(uint8_t e, uint8_t range, int16_t trim) {
	config_store.calibration.ext_cal[e][range].gain_trim = trim;
	ext_range_reload(e, range);
}

/* Ranges gain-calibrated in this run, per ext channel (bit = range). */
static uint8_t calibration_gain_done[EXT_RANGE_CH_COUNT];

void calibration_gain_run_start(calibration_channel_t ch) {
	int8_t e = calibration_ext_index(ch);

	if (e >= 0)
		calibration_gain_done[e] = 0;
}

uint8_t calibration_gain_ranges_done(calibration_channel_t ch) {
	int8_t e = calibration_ext_index(ch);

	return e < 0 ? 0 : calibration_gain_done[e];
}

/* Trim of a range that was not calibrated: linear in log2(gain) between
 * the nearest calibrated neighbours, the nearest one when extrapolating. */
static int16_t calibration_interpolate_trim(uint8_t e, uint8_t range, uint8_t done) {
	int8_t lo = -1, hi = -1;

	for (int8_t i = (int8_t) range - 1; i >= 0 && lo < 0; i--)
		lo = (done >> i) & 1 ? i : -1;
	for (int8_t i = (int8_t) range + 1; i < EXT_RANGE_COUNT && hi < 0; i++)
		hi = (done >> i) & 1 ? i : -1;
	if (lo < 0)
		return config_store.calibration.ext_cal[e][hi].gain_trim;
	if (hi < 0)
		return config_store.calibration.ext_cal[e][lo].gain_trim;

	int32_t t_lo = config_store.calibration.ext_cal[e][lo].gain_trim;
	int32_t t_hi = config_store.calibration.ext_cal[e][hi].gain_trim;
	int32_t x = ext_range_log2_gain(range) - ext_range_log2_gain((uint8_t) lo);
	int32_t w = ext_range_log2_gain((uint8_t) hi) - ext_range_log2_gain((uint8_t) lo);
	int32_t num = (t_hi - t_lo) * x;

	return (int16_t) (t_lo + (num + (num < 0 ? -w / 2 : w / 2)) / w);
}

void calibration_gain_fill(calibration_channel_t ch, uint8_t interpolate) {
	int8_t e = calibration_ext_index(ch);
	uint8_t done;

	if (e < 0)
		return;
	done = calibration_gain_done[e];
	if (interpolate && done) {
		for (uint8_t r = 0; r < EXT_RANGE_COUNT; r++) {
			if (!((done >> r) & 1))
				calibration_store_ext_trim((uint8_t) e, r, calibration_interpolate_trim((uint8_t) e, r, done));
		}
		config_store_store();
	}
	calibration_gain_done[e] = 0;
}

/* Waits until ext channel e runs at range r, settled. 1 on success. */
static uint8_t calibration_wait_range(uint8_t e, uint8_t r) {
	for (uint8_t t = 0; t < CALIBRATION_RANGE_WAIT_MS; t++) {
		if (ext_range_active(e) == r && !ext_range_settling(e))
			return 1;
		HAL_Delay(1);
	}
	return 0;
}

/* Zero sweep: offset of every range of ext channel e. A range that does not
 * settle in time keeps its offset. */
static void calibration_zero_ext(uint8_t e) {
	for (uint8_t r = 0; r < EXT_RANGE_COUNT; r++) {
		int64_t sum = 0;

		ext_range_set(e, r);
		if (!calibration_wait_range(e, r))
			continue;
		for (uint8_t i = 0; i < CALIBRATION_SAMPLE_COUNT; i++) {
			sum += adc_data.ext_adc_data[e];
			HAL_Delay(CALIBRATION_EXT_SAMPLE_DELAY_MS);
		}
		calibration_store_ext_offset(e, r, (int32_t) (sum / CALIBRATION_SAMPLE_COUNT));
	}
	ext_range_apply_mode(statemachine_handle.current_mode);
}

void calibration_zero(calibration_channel_t ch) {
	int8_t e = calibration_ext_index(ch);

	if (ch >= CAL_CH_COUNT)
		return;
	if (ch != CAL_CH_V_SENS)
		calibration_store_offset(ch, calibration_read_raw(ch));
	if (e >= 0)
		calibration_zero_ext((uint8_t) e);
	config_store_store();
}

void calibration_set_offset_raw(calibration_channel_t ch, int32_t raw_offset, const int32_t *raw_ext_offset, uint8_t range) {
	int8_t e = calibration_ext_index(ch);

	if (ch >= CAL_CH_COUNT || range >= EXT_RANGE_COUNT)
		return;
	calibration_store_offset(ch, raw_offset);
	if (ch == CAL_CH_V_SENS) // ext only: the primary value is the ext one
		calibration_store_ext_offset((uint8_t) e, range, raw_offset);
	else if (e >= 0 && raw_ext_offset)
		calibration_store_ext_offset((uint8_t) e, range, *raw_ext_offset);
	config_store_store();
}

calibration_status_t calibration_set_gain_raw(calibration_channel_t ch, float gain, const float *ext_gain, uint8_t range) {
	int8_t e = calibration_ext_index(ch);
	const float *g_ext = (ch == CAL_CH_V_SENS) ? &gain : (e >= 0 ? ext_gain : NULL);
	int16_t trim = 0;

	if (ch >= CAL_CH_COUNT || range >= EXT_RANGE_COUNT || !calibration_gain_valid(gain))
		return CALIBRATION_STATUS_ERR;
	if (g_ext && calibration_ext_trim((uint8_t) e, range, *g_ext, &trim) != CALIBRATION_STATUS_OK)
		return CALIBRATION_STATUS_ERR;

	calibration_store_gain(ch, gain);
	if (g_ext)
		calibration_store_ext_trim((uint8_t) e, range, trim);
	config_store_store();
	return CALIBRATION_STATUS_OK;
}

/* Lets ext channel e settle on its auto-ranged range for the applied
 * reference. The state machine tick is not running inside a blocking
 * command, so the auto-ranging is stepped here. */
static void calibration_auto_range(uint8_t e) {
	uint8_t last = ext_range_active(e);
	uint8_t stable = 0;

	ext_range_set(e, EXT_RANGE_AUTO);
	for (uint16_t t = 0; t < CALIBRATION_AUTO_TIMEOUT_TICKS && stable < CALIBRATION_AUTO_STABLE_TICKS; t++) {
		HAL_Delay(STATEMACHINE_STEP_PERIOD_mS);
		watchdog_kick();
		ext_range_step();
		if (ext_range_settling(e) || ext_range_active(e) != last) {
			last = ext_range_active(e);
			stable = 0;
		} else {
			stable++;
		}
	}
}

/* Samples and commits the gain at the active range of ext channel e (-1:
 * none). The reference must be 10..100 % of that range's label. */
static calibration_status_t calibration_commit_gain(calibration_channel_t ch, float reference_value, int8_t e) {
	uint8_t internal = ch != CAL_CH_V_SENS;
	int32_t raw, raw_ext;
	float gain = 0.0f;
	float ext_gain = 0.0f;
	int16_t trim = 0;
	uint8_t range = 0;

	if (e >= 0) {
		float label = (float) ext_range_label_value((uint8_t) e, ext_range_active((uint8_t) e));
		float mag = fabsf(reference_value);

		range = ext_range_active((uint8_t) e);
		if (mag < label / 10.0f || mag > label)
			return CALIBRATION_STATUS_RANGE;
	}

	calibration_sample_pair(ch, &raw, &raw_ext);
	if (!internal)
		raw_ext = raw;

	if (internal) {
		int32_t offset = calibration_get_offset(ch);
		if (raw != offset)
			gain = reference_value / (float) (raw - offset);
	}
	if (e >= 0) {
		int32_t ext_offset = ext_range_offset_counts((uint8_t) e, range);
		if (raw_ext != ext_offset)
			ext_gain = reference_value / (float) (raw_ext - ext_offset);
	}

	// Reject the whole commit -- neither adc_data nor config_store is
	// touched, and config_store_store() is never called -- if the primary
	// gain, or (for channels with an ext counterpart) the ext gain, isn't
	// usable. Both are sampled from the same reference application, so a
	// bad ext result is just as much a sign that no real second point was
	// applied as a bad primary result is. The range must not have changed
	// during the sampling.
	if (internal && !calibration_gain_valid(gain))
		return CALIBRATION_STATUS_ERR;
	if (e >= 0 && (ext_range_active((uint8_t) e) != range
			|| calibration_ext_trim((uint8_t) e, range, ext_gain, &trim) != CALIBRATION_STATUS_OK))
		return CALIBRATION_STATUS_ERR;

	calibration_store_gain(ch, gain);
	if (e >= 0) {
		calibration_store_ext_trim((uint8_t) e, range, trim);
		calibration_gain_done[e] |= (uint8_t) (1u << range);
	}
	config_store_store();
	return CALIBRATION_STATUS_OK;
}

calibration_status_t calibration_set_gain(calibration_channel_t ch, float reference_value) {
	int8_t e = calibration_ext_index(ch);
	calibration_status_t status;

	if (ch >= CAL_CH_COUNT)
		return CALIBRATION_STATUS_ERR;
	if (e >= 0)
		calibration_auto_range((uint8_t) e);
	status = calibration_commit_gain(ch, reference_value, e);
	if (e >= 0)
		ext_range_apply_mode(statemachine_handle.current_mode);
	return status;
}
