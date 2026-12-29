/* Host test of hv_duty_limit() -- run with tools/test_hv_duty_limit.sh */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "hv_duty_limit.h"

static void check(int32_t v_bat_mV, int32_t v_hv_mV, float limit,
		hv_limit_source_t source) {
	hv_limit_source_t got;

	assert(fabsf(hv_duty_limit(v_bat_mV, v_hv_mV,
			CTRL_PARAM_HV_VOLTAGE_DUTY_SAT_HIGH, &got) - limit) < 1e-4F);
	assert(got == source);
}

int main(void) {
	check(10000, 500000, 0.5F, HV_LIMIT_FIXED);
	check(16000, 500000, 0.3875F, HV_LIMIT_VOLT_SECOND); // 6.2 V / 16 V
	check(16000, 60000, 0.1F, HV_LIMIT_DEMAG);         // Vr = 2 V: 0.9 * 2 / 18
	check(16000, 0, 0.0F, HV_LIMIT_DEMAG);             // start
	check(16000, -500, 0.0F, HV_LIMIT_DEMAG);          // offset noise
	check(0, 500000, 0.5F, HV_LIMIT_FIXED);            // no division by zero
	check(-20, 500000, 0.5F, HV_LIMIT_FIXED);

	/* Only the released serial number gets the full ceiling. */
	for (uint32_t s = 0; s <= UINT16_MAX; s++) {
		int full = s != 0 && s == 8;
		assert(hv_duty_ceiling((uint16_t) s)
				== (full ? CTRL_PARAM_HV_VOLTAGE_DUTY_SAT_HIGH : 0.11F));
	}
	hv_limit_source_t src;
	assert(hv_duty_limit(10000, 500000, 0.11F, &src) == 0.11F && src == HV_LIMIT_FIXED);
	assert(hv_duty_limit(16000, 60000, 0.11F, &src) < 0.11F && src == HV_LIMIT_DEMAG);
	puts("hv_duty_limit: OK");
	return 0;
}
