/*
 * hv_duty_limit.h
 *
 * Duty limit of the HV flyback (ISOMETER), free of HAL so that
 * tools/test_hv_duty_limit.c can run it on the host.
 */

#ifndef INC_HV_DUTY_LIMIT_H_
#define INC_HV_DUTY_LIMIT_H_

#include <stdint.h>
#include "ctrl_param.h"

typedef enum {
	HV_LIMIT_FIXED,       // hv_duty_ceiling()
	HV_LIMIT_VOLT_SECOND, // CTRL_PARAM_HV_DUTY_VBAT_V / V_bat
	HV_LIMIT_DEMAG        // demagnetisation, Vr / (Vr + V_bat)
} hv_limit_source_t;

/**
 * @brief Fixed duty ceiling of this device (serial 0 = not programmed).
 */
static inline float hv_duty_ceiling(uint16_t serial) {
	return serial != 0 && serial == CTRL_PARAM_HV_FULL_DUTY_SERIAL ?
			CTRL_PARAM_HV_VOLTAGE_DUTY_SAT_HIGH : CTRL_PARAM_HV_DUTY_OTHERS;
}

/**
 * @brief Lowest of the fixed limit, the on-time (volt-second) limit and the
 *        demagnetisation limit (the core must reset within the off-time).
 * @param ceiling fixed limit, hv_duty_ceiling()
 * @param source which of the three is the lowest
 * @return duty in pu; 0 at V_HV = 0, where the converter starts on the HRTIM
 *         minimum pulse (see hrtim_duty_to_compare()).
 */
static inline float hv_duty_limit(int32_t v_bat_mV, int32_t v_hv_mV,
		float ceiling, hv_limit_source_t *source) {
	*source = HV_LIMIT_DEMAG;
	if (v_hv_mV <= 0)
		return 0.0F;
	if (v_bat_mV < 1) // ADC offset can make it <= 0
		v_bat_mV = 1;

	float v_bat = v_bat_mV / 1000.0F;
	float v_r = v_hv_mV / (1000.0F * CTRL_PARAM_HV_TURNS_RATIO);
	float volt_second = CTRL_PARAM_HV_DUTY_VBAT_V / v_bat;
	float demag = CTRL_PARAM_HV_DEMAG_MARGIN * v_r / (v_r + v_bat);

	float limit = ceiling;
	*source = HV_LIMIT_FIXED;
	if (volt_second < limit) {
		limit = volt_second;
		*source = HV_LIMIT_VOLT_SECOND;
	}
	if (demag < limit) {
		limit = demag;
		*source = HV_LIMIT_DEMAG;
	}
	return limit;
}

#endif /* INC_HV_DUTY_LIMIT_H_ */
