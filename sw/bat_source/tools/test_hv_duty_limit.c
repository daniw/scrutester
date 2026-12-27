/* Host test of hv_duty_limit() -- run with tools/test_hv_duty_limit.sh */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "hv_duty_limit.h"

#define NEAR(a, b) assert(fabsf((a) - (b)) < 1e-4F)

int main(void) {
	NEAR(hv_duty_limit(16000, 500000), 0.2F);     // fixed limit
	NEAR(hv_duty_limit(40000, 500000), 0.14F);    // 5.6 V / 40 V
	NEAR(hv_duty_limit(16000, 60000), 0.1F);      // Vr = 2 V: 0.9 * 2 / 18
	assert(hv_duty_limit(16000, 0) == 0.0F);      // start
	assert(hv_duty_limit(16000, -500) == 0.0F);   // offset noise
	NEAR(hv_duty_limit(0, 500000), 0.2F);         // no division by zero
	NEAR(hv_duty_limit(-20, 500000), 0.2F);
	puts("hv_duty_limit: OK");
	return 0;
}
