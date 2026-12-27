/*
 * mode_table.c
 *
 * See mode_table.h for the field/flag rationale; per-entry comments below.
 *
 *  Created on: Jul 31, 2026
 */

#include "mode_table.h"
#include "aux_io_ctrl.h"
#include "adc.h"

static const mode_descriptor_t mode_table[STATEMACHINE_MODE_RESERVED] = {

    /* Never actually reached through statemachine_switchfromIdle() (it isn't
     * a selectable menu entry and is instead special-cased there, redirecting
     * to statemachine_switchtoIdle()) - aux_io_mask/ctrl_mode are still real,
     * used by aux_io_ctrl_set_config(STATEMACHINE_IDLE) (called directly from
     * statemachine_switchtoIdle()) and by the mode_table_ctrl_mode()
     * lookup while current_mode == STATEMACHINE_IDLE. */
    [STATEMACHINE_IDLE] = {
        .ctrl_mode   = CTRL_MODE_OFF,
        .aux_io_mask = GPIO_MASK_OUT_SEL_HV | GPIO_MASK_SHUNT_EN,
        .enable_gpio = 0,
        .flags       = 0,
        .adc_trigger = ADC_TRIGGER_HRTIM_PRIM,
    },

    /* Hold-OUT-to-enable: ctrl_main_start_ctrl()/GPIO_CONV_CTRL_EN are
     * asserted from statemachine_step()'s per-tick OUT handling, not here
     * (no MODE_F_AUTOSTART_CTRL) - hence output_on is forced to 0 at entry.
     * PRIM/SEK change frequency on the fly, so the loop runs off Timer D. */
    [STATEMACHINE_MODE_60V_OUT] = {
        .ctrl_mode   = CTRL_MODE_60V,
        .aux_io_mask = GPIO_MASK_OUT_SEL_ISO | GPIO_MASK_SHUNT_EN | GPIO_MASK_DISCHARGE,
        .enable_gpio = GPIO_CONV_CTRL_EN,
        .flags       = MODE_F_LED_OUT_ON | MODE_F_OUTPUT_ON_ZERO,
        .adc_trigger = ADC_TRIGGER_HRTIM_FIXED,
        .ext_range   = { [EXT_CH_V_TERM] = 2 }, /* G8, FS 150 V */
    },

    /* Same shape as 60V_OUT -- hold-OUT-to-enable, output_on forced to 0.
     * Timer D trigger: fixed sample point in the sync frame, outside the
     * idle block (Timer B's post-scaler phase depends on mode history). */
    [STATEMACHINE_MODE_10A_OUT] = {
        .ctrl_mode   = CTRL_MODE_10A,
        .aux_io_mask = GPIO_MASK_OUT_SEL_ISO | GPIO_MASK_SHUNT_EN | GPIO_MASK_DISCHARGE,
        .enable_gpio = GPIO_CONV_CTRL_EN,
        .flags       = MODE_F_LED_OUT_ON | MODE_F_OUTPUT_ON_ZERO,
        .adc_trigger = ADC_TRIGGER_HRTIM_FIXED,
    },

    /* Auto-starts the control loop and the ~1A DAC test pulse immediately on
     * entry (not hold-OUT) - output_on is forced to 1. */
    [STATEMACHINE_MODE_RESISTANCE_1A] = {
        .ctrl_mode   = CTRL_MODE_RESISTANCE_1A,
        .aux_io_mask = GPIO_MASK_OUT_SEL_ISO | GPIO_MASK_DISCHARGE,
        .enable_gpio = GPIO_CONV_CTRL_EN,
        .flags       = MODE_F_LED_OUT_ON | MODE_F_LED_SENSE_ON
                     | MODE_F_AUTOSTART_CTRL | MODE_F_DAC_SQWAVE
					 | MODE_F_OUTPUT_ON_ONE,
        .adc_trigger = ADC_TRIGGER_HRTIM_FIXED, /* as 10A_OUT */
        .ext_range   = { [EXT_CH_I_OUT] = 2, [EXT_CH_V_SENS] = EXT_RANGE_AUTO },
    },

    /* Auto-starts like RESISTANCE_1A, but no DAC pulse/sense LED. Same
     * synced buck path and Timer D trigger as RESISTANCE_1A: 1 MHz with
     * TRG7's post-scaler of 20 and the halving in HAL_ADC_ConvCpltCallback()
     * gives 25 kHz -- exactly CTRL_FREQ, which this mode's PI gains and ramp
     * are scaled by.
     *
     * The current runs through the 10 Ohm I_ISO shunt (SHUNT_ISO_EN forces
     * Q31 off, as in ISOMETER), regulated to ~1 mA by the buck setpoint
     * (ctrl_main_res_1mA_step(), max 3 V). I_ISO AUTO (small currents of
     * high resistances need G32), V_TERM range 3 (G32, FS 37.5 V). */
    [STATEMACHINE_MODE_RESISTANCE_1mA] = {
        .ctrl_mode   = CTRL_MODE_RESISTANCE_1mA,
        .aux_io_mask = GPIO_MASK_OUT_SEL_ISO | GPIO_MASK_SHUNT_ISO_EN | GPIO_MASK_DISCHARGE,
        .enable_gpio = GPIO_CONV_CTRL_EN,
        .flags       = MODE_F_LED_OUT_ON | MODE_F_AUTOSTART_CTRL | MODE_F_OUTPUT_ON_ONE,
        .adc_trigger = ADC_TRIGGER_HRTIM_FIXED,
        .ext_range   = { [EXT_CH_V_TERM] = 3, [EXT_CH_I_ISO] = EXT_RANGE_AUTO },
    },

    /* Hold-OUT-to-enable via GPIO_HV_CTRL_EN, output_on forced to 0.
     *
     * Triggers off HV (TRG5 / Timer C), the converter this mode actually
     * controls, so the loop rate does not depend on mode history.
     *
     * HV at CTRL_PARAM_SW_FREQ_HV (200 kHz), TRG5 post-scaler 4 and the
     * halving in HAL_ADC_ConvCpltCallback() give exactly CTRL_FREQ. */
    [STATEMACHINE_MODE_ISOMETER] = {
        .ctrl_mode   = CTRL_MODE_ISOMETER,
        .aux_io_mask = GPIO_MASK_OUT_SEL_HV | GPIO_MASK_SHUNT_ISO_EN | GPIO_MASK_DISCHARGE,
        .enable_gpio = GPIO_HV_CTRL_EN,
        .flags       = MODE_F_LED_OUT_ON | MODE_F_OUTPUT_ON_ZERO,
        .adc_trigger = ADC_TRIGGER_HRTIM_HV,
        .ext_range   = { [EXT_CH_I_ISO] = 2 }, /* G8, FS 1.5 mA */
    },

    /* Passive readout, no control loop, output_on left untouched. */
    [STATEMACHINE_MODE_VOLTMETER] = {
        .ctrl_mode   = CTRL_MODE_OFF,
        .aux_io_mask = GPIO_MASK_OUT_SEL_ISO | GPIO_MASK_OUT_SEL_HV | GPIO_MASK_SHUNT_EN | GPIO_MASK_DISCHARGE,
        .enable_gpio = 0,
        .flags       = MODE_F_LED_OUT_ON,
        .adc_trigger = ADC_TRIGGER_NONE,
        .ext_range   = { [EXT_CH_V_TERM] = EXT_RANGE_AUTO },
    },

    /* Entry is entirely special-cased in statemachine_switchfromIdle()
     * (submenu state setup) rather than driven by this table - aux_io_mask
     * is still real (used by the shared aux_io_ctrl_set_config(mode) tail
     * call and by calibration.c's adc_configure_mode(STATEMACHINE_MODE_SETTINGS)
     * call). ctrl_mode/flags/adc_trigger are the inert "off" values a mode
     * with no control loop and no ADC reconfiguration would have. */
    [STATEMACHINE_MODE_SETTINGS] = {
        .ctrl_mode   = CTRL_MODE_OFF,
        .aux_io_mask = GPIO_MASK_OUT_SEL_HV | GPIO_MASK_SHUNT_EN,
        .enable_gpio = 0,
        .flags       = 0,
        .adc_trigger = ADC_TRIGGER_NONE,
    },

    /* Not driven by this table: statemachine_switchfromIdle() has its own
     * case calling gpio_shutdown(). aux_io_mask is still real. */
    [STATEMACHINE_MODE_SHUTDOWN] = {
        .ctrl_mode   = CTRL_MODE_OFF,
        .aux_io_mask = GPIO_MASK_OUT_SEL_ISO | GPIO_MASK_SHUNT_EN | GPIO_MASK_DISCHARGE,
        .enable_gpio = 0,
        .flags       = 0,
        .adc_trigger = ADC_TRIGGER_NONE,
    },

    /* NOT entered through statemachine_enter_mode_generic(): CHARGE is a
     * multi-phase sequence (see charge_seq.h) with its own entry function in
     * statemachine.c, hence no MODE_F_* flags here -- LED, output_on, the
     * converter start and the relay order are all done there.
     *
     * aux_io_mask is the relay state of the FIRST phase, PRECHARGE: both
     * relays open (the relays are normally closed, so OUT_SEL_HV / OUT_SEL_ISO
     * high = K1 / K2 open), discharge sink off. The converter must not run
     * before that. The state machine then drives OUT_SEL_HV low itself when the
     * precharge is done, which closes K1 and connects the converter to the
     * charger. */
    [STATEMACHINE_MODE_CHARGE] = {
        .ctrl_mode   = CTRL_MODE_CHARGE,
        .aux_io_mask = GPIO_MASK_OUT_SEL_ISO | GPIO_MASK_OUT_SEL_HV | GPIO_MASK_SHUNT_EN | GPIO_MASK_DISCHARGE,
        .enable_gpio = GPIO_CONV_CTRL_EN,
        .flags       = 0,
        .adc_trigger = ADC_TRIGGER_HRTIM_SEK,
        .ext_range   = { [EXT_CH_V_TERM] = 3 }, /* G32, FS 37.5 V */
    },

    /* No control loop (CTRL_MODE_OFF); entry additionally requires the
     * v_term >= 500mV refusal check special-cased in
     * statemachine_switchfromIdle() before this table is consulted, and
     * hrtim_sek_force_short() afterwards. output_on left untouched. adc_trigger is
     * ADC_TRIGGER_NONE, but -- unlike ISOMETER/RESISTANCE_1mA above -- this
     * is intentional, not a bug: AMPMETER is a passive readout of i_out,
     * which hadc1 already samples continuously regardless of mode. */
    [STATEMACHINE_MODE_AMPMETER] = {
        .ctrl_mode   = CTRL_MODE_OFF,
        .aux_io_mask = GPIO_MASK_OUT_SEL_ISO | GPIO_MASK_SHUNT_EN | GPIO_MASK_DISCHARGE,
        .enable_gpio = GPIO_CONV_CTRL_EN,
        .flags       = MODE_F_LED_OUT_ON | MODE_F_SEK_FORCE_SHORT,
        .adc_trigger = ADC_TRIGGER_NONE,
        .ext_range   = { [EXT_CH_I_OUT] = EXT_RANGE_AUTO },
    },

    /* EMI test: both converters switching, no external load. Entry is table
     * driven like 60V_OUT, but the run state is toggled by an OUT press (not
     * hold-to-enable) and BOTH enables are driven, so enable_gpio -- one pin
     * only -- names the LV one and statemachine.c drives GPIO_HV_CTRL_EN
     * itself. Both relays are left closed (no OUT_SEL_* bits): the energy
     * loop closes through them. SHUNT_EN as in 60V; DISCHARGE_N high = sink
     * off. Loop paced by the fixed Timer D trigger (PRIM runs at 50 kHz in
     * boost); HV is open loop. */
    [STATEMACHINE_MODE_EMI] = {
        .ctrl_mode   = CTRL_MODE_EMI,
        .aux_io_mask = GPIO_MASK_SHUNT_EN | GPIO_MASK_DISCHARGE,
        .enable_gpio = GPIO_CONV_CTRL_EN,
        .flags       = MODE_F_LED_OUT_ON | MODE_F_OUTPUT_ON_ZERO,
        .adc_trigger = ADC_TRIGGER_HRTIM_FIXED,
        .ext_range   = { [EXT_CH_V_TERM] = 2 }, /* as 60V_OUT */
    },

    /* Manual stopwatch: nothing driven, relays as IDLE. */
    [STATEMACHINE_MODE_STOPWATCH] = {
        .ctrl_mode   = CTRL_MODE_OFF,
        .aux_io_mask = GPIO_MASK_OUT_SEL_HV | GPIO_MASK_SHUNT_EN,
        .enable_gpio = 0,
        .flags       = 0,
        .adc_trigger = ADC_TRIGGER_NONE,
    },
};

const mode_descriptor_t *mode_table_get(statemachine_modes_t mode) {
    return (mode < STATEMACHINE_MODE_RESERVED) ? &mode_table[mode] : NULL;
}

ctrl_mode_t mode_table_ctrl_mode(statemachine_modes_t mode) {
    const mode_descriptor_t *d = mode_table_get(mode);
    return d ? d->ctrl_mode : CTRL_MODE_OFF;
}
