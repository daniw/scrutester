/* Host test of hv_duty_limit() -- run with tools/test_hv_duty_limit.sh */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "hv_duty_limit.h"

static void check(int32_t v_bat_mV, int32_t v_hv_mV, float limit,
		hv_limit_source_t source) {
	hv_limit_source_t got;

	assert(fabsf(hv_duty_limit(v_bat_mV, v_hv_mV, &got) - limit) < 1e-4F);
	assert(got == source);
}

int main(void) {
	check(16000, 500000, 0.25F, HV_LIMIT_FIXED);
	check(40000, 500000, 0.14F, HV_LIMIT_VOLT_SECOND); // 5.6 V / 40 V
	check(16000, 60000, 0.1F, HV_LIMIT_DEMAG);         // Vr = 2 V: 0.9 * 2 / 18
	check(16000, 0, 0.0F, HV_LIMIT_DEMAG);             // start
	check(16000, -500, 0.0F, HV_LIMIT_DEMAG);          // offset noise
	check(0, 500000, 0.25F, HV_LIMIT_FIXED);           // no division by zero
	check(-20, 500000, 0.25F, HV_LIMIT_FIXED);
	puts("hv_duty_limit: OK");
	return 0;
}
