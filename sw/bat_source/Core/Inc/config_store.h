/*
 * config_store.h
 *
 * Persistent configuration store on the external EEPROM: a versioned
 * header, a hardware_data block (factory ID data), a calibration
 * block (ADC channel trims) and a controller gains block (PI gains),
 * each with its own CRC32. Structure and workflow ported from the
 * night-cones project's config_store (Andreas Horat), with the
 * night-cones-specific fields
 * (cone_id, lightmode, network settings, ...) replaced by fields that
 * are actually meaningful for BatSource.
 */

#ifndef SRC_CONFIG_STORE_H_
#define SRC_CONFIG_STORE_H_

#include <stdint.h>

#define CONFIG_STORE_PSVN 4 // Version of the persistent storage layout

#define CONFIG_STORE_HARDWARE_DATA_SIZE 16
#define CONFIG_STORE_CALIBRATION_SIZE   120 // append-only (PSVN 4: was 96)
#define CONFIG_STORE_GAINS_SIZE         84  // PSVN 4: was 96, gains_t is 80
#define CONFIG_STORE_SOC_SIZE           12
#define ENABLE_CALIBRATION

/**
 * Factory-programmed hardware identification. Hardware revision is
 * intentionally not duplicated here: it is already read live from the
 * PCA9554 GPIO expander at boot (see driver_pca9554.c), and keeping a
 * second copy here would risk the two drifting out of sync.
 */
typedef struct
{
	uint16_t serial_number;
} hardware_data_t;

/**
 * Ext ADC trim of one channel at one range, relative to nominal:
 * offset_uv is the input-referred offset (counts = uV * G * 2^23 / 1.2e6),
 * gain_trim is in units of 10 ppm (gain/count = nominal / G * (1 + trim*1e-5)).
 */
typedef struct
{
	int16_t offset_uv;
	int16_t gain_trim;
} ext_range_cal_t;

/**
 * Field calibration data: ADC channel offset/gain trims for the
 * channels with known calibration needs (V_TERM, I_OUT, I_ISO - see
 * architecture.md known issue #5). Units and scaling match what's fed
 * directly into adc_data, so no re-scaling is needed when loading or
 * saving. Kept across PSVN upgrades: only append new fields at the end.
 *
 * v_sens/v_out/v_hv were added alongside v_term/i_out/i_iso once the
 * calibration.c module made all six channels (V_TERM, V_SENS, V_OUT,
 * V_HV, I_OUT, I_ISO) calibratable from the Settings menu / CLI -
 * offset is always in raw ADC counts (same convention as the
 * pre-existing three fields), subtracted before gain is applied.
 *
 * ext_cal trims the external ADS131M04 per channel and PGA range (see
 * ext_range.h). V_TERM/I_OUT/I_ISO have no ext channel of their own in
 * calibration.c - calibrating them sets the ext trim in the same pass, since
 * both readings come from the same physical measurement.
 *
 * PSVN 4 broke the append-only rule once: the four ext offset/gain pairs
 * (32 B) were removed and ext_cal added, because every ext range needs its own
 * offset and gain. Migration from PSVN 2/3 is in config_store.c.
 */
typedef struct
{
	uint16_t v_term_offset_mv;
	float    v_term_gain;
	uint16_t i_out_offset_ma;
	float    i_out_gain;
	uint16_t i_iso_offset_ua;
	float    i_iso_gain;

	uint16_t v_out_offset;
	float    v_out_gain;
	uint16_t v_hv_offset;
	float    v_hv_gain;

	// Rated pack capacity in mA-seconds - see CTRL_PARAM_BATTERY_CAPACITY_mAs.
	uint32_t battery_capacity_mAs;

	// Raw 12-bit DAC code for the RESISTANCE_1A mode's pulsed I_1A_REF
	// reference - see CTRL_PARAM_1A_REF_DAC_VALUE. Adaptable via EEPROM so
	// it can be bench-calibrated instead of staying a fixed placeholder.
	uint16_t i_1a_ref_dac_value;

	// V_IN (battery stack rail, ADC3_IN3) offset/gain - added after the
	// fields above, which is why it isn't grouped with the other internal
	// voltage channels near the top of this struct. Appended at the END of
	// calibration_t rather than inserted alongside v_out/v_hv so that no
	// existing field's offset within the struct (and hence within the
	// EEPROM block) moves - see CONFIG_STORE_PSVN's bump alongside this
	// change for why that matters.
	uint16_t v_in_offset_mv;
	float    v_in_gain;

	// Ext ADC trim [ADS131M04 channel: V_TERM, I_OUT, V_SENS, I_ISO][range 0..3].
	ext_range_cal_t ext_cal[4][4];
} calibration_t;

/**
 * Controller P/I gains, one pair per ctrl_pid_table row (same order).
 * Reset to the table defaults on every PSVN change.
 */
typedef struct
{
	float voltage_buck_p;
	float voltage_buck_i;
	float voltage_boost_p;
	float voltage_boost_i;
	float current_p;
	float current_i;
	float boost_iout_limit_p;
	float boost_iout_limit_i;
	float charge_current_p;
	float charge_current_i;
	float charge_voltage_p;
	float charge_voltage_i;
	float voltage_hv_p;
	float voltage_hv_i;
	float flyback_current_p;
	float flyback_current_i;
	float voltage_4sw_p;
	float voltage_4sw_i;
	float vlimit_10a_p;
	float vlimit_10a_i;
} gains_t;

/**
 * Battery charge saved at power-off and before the storage SHUTDOWN.
 * At boot: BMS reset (PASSQ from 0) -> offset = charge_mAs; BMS kept
 * running -> offset = offset_mAs (PASSQ continued).
 */
typedef struct
{
	int32_t charge_mAs;
	int32_t offset_mAs;
	uint8_t valid;
	uint8_t reserved[3];
} soc_t;

typedef struct
{
	uint8_t psvn;
	uint8_t header_reserved[7]; // Pads header to 8 bytes.

	hardware_data_t hardware_data;
	uint8_t hardware_data_reserved[CONFIG_STORE_HARDWARE_DATA_SIZE - sizeof(hardware_data_t)];
	uint32_t hardware_data_crc;

	calibration_t calibration;
	uint8_t calibration_reserved[CONFIG_STORE_CALIBRATION_SIZE - sizeof(calibration_t)];
	uint32_t calibration_crc;

	gains_t gains;
	uint8_t gains_reserved[CONFIG_STORE_GAINS_SIZE - sizeof(gains_t)];
	uint32_t gains_crc;

	// Behind gains since PSVN 4 (the blocks above were resized): an older
	// image's soc block is not read, the saved charge is lost once.
	soc_t soc;
	uint32_t soc_crc;
} config_store_t;

_Static_assert(sizeof(hardware_data_t) <= CONFIG_STORE_HARDWARE_DATA_SIZE, "hardware_data_t too big for its reserved block");
_Static_assert(sizeof(calibration_t) <= CONFIG_STORE_CALIBRATION_SIZE, "calibration_t too big for its reserved block");
_Static_assert(sizeof(gains_t) <= CONFIG_STORE_GAINS_SIZE, "gains_t too big for its reserved block");
_Static_assert(sizeof(soc_t) <= CONFIG_STORE_SOC_SIZE, "soc_t too big for its reserved block");
_Static_assert(sizeof(config_store_t) <= 256, "config_store_t exceeds the EEPROM");

extern config_store_t config_store;

/**
 * Populates config_store with sane defaults and loads it from the
 * EEPROM, applying calibration to adc_data. Must run after
 * MX_I2C4_Init() and before adc_init()/ctrl_main_init() so both see
 * the loaded (or defaulted) calibration.
 */
void config_store_init(void);

/**
 * Re-reads config_store from the EEPROM.
 * @return 0 on success, negative error code otherwise (config_store
 *         still holds valid, defaulted data in that case).
 */
int8_t config_store_read(void);

/**
 * Persists the calibration and gains blocks (and their CRCs). Only
 * writes pages whose content actually changed.
 * @return 0 on success, negative error code otherwise.
 */
int8_t config_store_store(void);

/**
 * Persists the battery charge (soc block and CRC only). Call it at
 * power-off and before the storage SHUTDOWN only, never periodically
 * (EEPROM wear).
 * @param charge_mAs charge incl. offset, see BQ76905_charge_mAs().
 * @param offset_mAs offset part of it, see BQ76905_offset_mAs().
 * @return 0 on success, negative error code otherwise.
 */
int8_t config_store_store_soc(int32_t charge_mAs, int32_t offset_mAs);

/**
 * Persists the header and hardware_data block (and its CRC) to the
 * EEPROM. This is factory/provisioning data - only call it from a
 * deliberate commandline action, not as part of normal operation.
 * @return 0 on success, negative error code otherwise.
 */
int8_t config_store_storeHW(void);

#endif /* SRC_CONFIG_STORE_H_ */
