/*
 * ctrl_main.h
 *
 *  Created on: Jul 30, 2025
 *      Author: ahorat
 */

#ifndef INC_CTRL_MAIN_H_
#define INC_CTRL_MAIN_H_

#include "ctrl_PID_control.h"
#include "adc.h"
#include "statemachine.h"
#include "charge_seq.h"

typedef enum {
	CTRL_MODE_OFF,
	CTRL_MODE_60V,
	CTRL_MODE_10A,
	CTRL_MODE_RESISTANCE_1A,
	CTRL_MODE_RESISTANCE_1mA,
	CTRL_MODE_ISOMETER,
	CTRL_MODE_CHARGE,
	CTRL_MODE_EMI
} ctrl_mode_t;


typedef struct{
	uint16_t voltage_iso_reference_V;
	uint32_t voltage_reference_mV;
	uint32_t current_reference_mA;
	float ramp;
	volatile ctrl_mode_t mode;
	int32_t duty;
	// One-way latch: set once CHARGE's CC phase reaches end-voltage and
	// switches to CV, cleared only when CHARGE is (re-)started.
	uint8_t charge_cv_phase;
	// CC loop target in CV, set by ctrl_main_charge_cv_step().
	volatile uint32_t charge_cv_current_mA;

	// CHARGE sub-phase, see charge_seq.h. Written by the control ISR
	// (PRECHARGE -> CLOSE -> ... CC_RAMP -> CV) and, while the ISR is parked
	// in CLOSE, by ctrl_main_charge_start_ramp() from main context. Like
	// `mode`, whoever changes it assigns it LAST, after everything the new
	// phase needs is set up.
	volatile charge_phase_t charge_phase;
	charge_precharge_t precharge;   // ISR-owned while charge_phase == PRECHARGE

	// Peak |I_OUT| seen by the ISR from the relay-close command for
	// CTRL_PARAM_CHARGE_PEAK_WINDOW_s, printed once as a bench tuning aid.
	int32_t charge_i_peak_mA;
	uint32_t charge_peak_ticks;

} ctrl_main_t;

/**
 * One entry per tunable PID control loop: the live controller instance, the
 * EEPROM-backed gain fields it's saved to/loaded from, its default
 * gains and (fixed, non-tunable) duty saturation limits, and a CLI-facing
 * name. ctrl_main_init() and the CLI's setPI/saveEEPROM/readEEPROM commands
 * all iterate ctrl_pid_table instead of hand-listing each controller, so
 * adding a new tunable loop only means adding one row here.
 */
typedef struct {
	PID_controller_t *ctrl;
	float *cal_p;
	float *cal_i;
	float default_p;
	float default_i;
	float sat_high;
	float sat_low;
	const char *name;
	float rate_hz;    // execution rate, I gains are stored per call
} ctrl_pid_entry_t;

#define CTRL_PID_TABLE_LEN 10
extern const ctrl_pid_entry_t ctrl_pid_table[CTRL_PID_TABLE_LEN];

void ctrl_main_init(void);
void ctrl_main_start_ctrl(ctrl_mode_t mode);
/* Deep-discharge/CUV recovery variant of ctrl_main_start_ctrl(CTRL_MODE_CHARGE):
 * V_IN reads ~0 (BMS DSG FET open), so there is nothing to boost from --
 * skips PRECHARGE entirely and starts directly in CC_RAMP, at
 * CTRL_PARAM_CHARGE_DEEP_DISCHARGE_CURRENT_mA rather than the normal full
 * charge current. K1 must already be closed before this is called (see
 * statemachine_enter_charge(1) in statemachine.c) -- this
 * function does not touch any relay GPIO itself. */
void ctrl_main_start_ctrl_charge_low_current(void);
void ctrl_main_ctrl(const ADC_CONVERTED_DATA *meas);
uint8_t ctrl_main_isr_alive(void);
void ctrl_main_stop_control(void);
void ctrl_main_apply_reference(ctrl_mode_t mode, uint16_t reference_poti_count);
uint16_t ctrl_main_poti_max(ctrl_mode_t mode);

/* Setpoint step per encoder count (60V/EMI, 10A) */
#define CTRL_MAIN_MV_PER_COUNT 500
#define CTRL_MAIN_MA_PER_COUNT 100

/* CHARGE phase hand-offs, main context only (see charge_seq.h). Both require
 * the ISR to be parked in CHG_PHASE_CLOSE and do nothing otherwise. */

/* Called right after the output relay was commanded closed: keeps the SEK
 * duty at the PRECHARGE target for the present V_in/V_term and preloads the
 * charge-current PI with it. */
void ctrl_main_charge_handover(int32_t v_in_mV, int32_t v_term_mV);
/* Called once the relay has settled: the current reference starts ramping
 * from 0 A. */
void ctrl_main_charge_start_ramp(void);
/* CC -> CV switch-over and CV outer loop, main context, every statemachine
 * tick in CHARGE: sets the CC loop's current from 4 x max cell voltage. */
void ctrl_main_charge_cv_step(uint16_t cell_max_mV);
/* RESISTANCE_1mA outer loop (I_ISO -> buck setpoint), every statemachine tick. */
void ctrl_main_res_1mA_step(void);
#ifdef DEBUG
/* ISOMETER, statemachine tick: prints when the HV duty limit source changes. */
void ctrl_main_hv_limit_log(void);
#endif
/* 60V mode bench diagnostics: region (0 buck, 1 4sw, 2 boost), number of
 * region changes, last V_ref/V_in ratio. */
void ctrl_main_vout_diag(uint8_t *region, uint32_t *changes, float *ratio);

/* Present charge-current reference in mA (for the stuck-open check). */
int32_t ctrl_main_charge_reference_mA(void);
/* Returns 1 exactly once per charge start, when the peak-current window after
 * the relay-close command has elapsed, and stores the peak in *peak_mA. */
uint8_t ctrl_main_charge_take_peak(int32_t *peak_mA);


#endif /* INC_CTRL_MAIN_H_ */
