/* Host test for error_log.c with a fake NAND flash, see tools/test_error_log.sh. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>

/* The target headers need the HAL: replaced by the few names used. */
#define INC_W25N01GV_H_
#define __RTC_H__
#define __ADC_H__
#define INC_STATEMACHINE_H_
#define INC_MENU_H_
#define INC_PROTECTION_H_

#define W25N01GV_PAGE_SIZE 2048U
#define W25N01GV_PAGES_PER_BLOCK 64U
typedef int w25n01gv_handle;
enum { W25N01GV_OK, W25N01GV_FAIL };
typedef struct { uint8_t Hours, Minutes, Seconds; } RTC_TimeTypeDef;
typedef struct { uint8_t Year, Month, Date; } RTC_DateTypeDef;
typedef struct { struct { int32_t v_term_ext_mv, i_out_ext_mA, i_iso_ext_uA; } converted; } ADC_MEAS_DATA;
typedef enum { STATEMACHINE_IDLE, STATEMACHINE_MODE_ISOMETER = 5, STATEMACHINE_MODE_RESISTANCE_1mA = 4 } statemachine_modes_t;
typedef struct { statemachine_modes_t current_mode; } statemachine_t;
typedef enum { SRC_NONE } protection_source_t;
#define RTC_FORMAT_BIN 0

w25n01gv_handle flash;
ADC_MEAS_DATA adc_data;
statemachine_t statemachine_handle;
static int hrtc;
static uint8_t year;
static uint32_t HAL_GetTick(void) { return 5000; }
static void HAL_RTC_GetTime(int *h, RTC_TimeTypeDef *t, int f) { (void) h; (void) f; t->Hours = 12; t->Minutes = 34; }
static void HAL_RTC_GetDate(int *h, RTC_DateTypeDef *d, int f) { (void) h; (void) f; d->Year = year; d->Month = 12; d->Date = 27; }
static const char *menu_name_for_mode(statemachine_modes_t m) { return m == STATEMACHINE_MODE_ISOMETER ? "Iso" : "Mode"; }
static const char *protection_source_name(protection_source_t s) { return s == 1 ? "ONE" : s == 4 ? "FOUR" : "X"; }

#define BASE (64U * 64U * 2048U)
static uint8_t nand[2 * 64 * 2048];
static int fail_erase = -1; /* block that cannot be erased */
static int erases;
static int inside(uint32_t a, uint32_t n) { return a >= BASE && a + n <= BASE + sizeof(nand); }
static int w25n01gv_read(int *h, uint8_t *d, uint32_t a, uint32_t n) { (void) h; if (!inside(a, n)) return 1; memcpy(d, nand + a - BASE, n); return 0; }
static int w25n01gv_write(int *h, uint8_t *d, uint32_t a, uint32_t n)
{
	(void) h;
	if (!inside(a, n)) return 1;
	for (uint32_t i = 0; i < n; i++) if (nand[a - BASE + i] != 0xFF) return 1;
	memcpy(nand + a - BASE, d, n);
	return 0;
}
static int w25n01gv_erase(int *h, uint32_t a, uint32_t e)
{
	(void) h;
	if (!inside(a, e - a + 1)) return 1;
	for (uint32_t b = (a - BASE) / 131072U; b <= (e - BASE) / 131072U; b++) {
		if ((int) b == fail_erase) return 1;
		memset(nand + b * 131072U, 0xFF, 131072U);
		erases++;
	}
	return 0;
}
#include "error.h"
const char *error_name(ERROR_CODE code) { (void) code; return "ERR"; }

#include "../Core/Src/error_log.c"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static char a[64], b[64];
static void reboot(void) { memset(&last, 0, sizeof(last)); last_repeats = 0; added = 0; pending_count = 0; error_log_init(1); }
static void log_one(uint32_t data) { error_log_add(ERROR_LOG_UNBALANCED, data, NULL); error_log_work(); }

int main(void)
{
	memset(nand, 0x5A, sizeof(nand)); /* never erased */
	reboot();
	CHECK(error_log_count() == 0);
	CHECK(error_log_format(0, a, b, sizeof(a)) == 0);

	/* Repeats count, on the newest and on an older entry. */
	adc_data.converted.v_term_ext_mv = 5012;
	adc_data.converted.i_out_ext_mA = -12;
	error_log_watch(5, 0); error_log_work();
	error_log_watch(5, 0); CHECK(pending_count == 0);
	error_log_watch(0, 0); error_log_watch(5, 0); error_log_work();
	CHECK(error_log_count() == 1);
	CHECK(error_log_format(0, a, b, sizeof(a)));
	CHECK(strcmp(a, "up 5 s 2x ONE+FOUR") == 0);
	CHECK(strcmp(b, "Mode 5012 mV -12 mA") == 0);
	year = 26;
	statemachine_handle.current_mode = STATEMACHINE_MODE_ISOMETER;
	error_log_watch(5, 0x4001); error_log_work();
	CHECK(error_log_format(0, a, b, sizeof(a)));
	CHECK(strcmp(a, "26-12-27 12:34 BMS A=40 B=01") == 0);
	CHECK(strcmp(b, "Iso 5012 mV 0 uA") == 0);
	reboot();
	CHECK(error_log_count() == 2);
	CHECK(error_log_format(1, a, b, sizeof(a)) && strstr(a, "2x ONE+FOUR"));

	/* Entry made before the flash init is written later. */
	memset(&last, 0, sizeof(last));
	error_log_add(ERROR_LOG_FAULT, 0x1234, "HardFault_Handler_long_name");
	error_log_init(1); error_log_work();
	CHECK(error_log_format(0, a, b, sizeof(a)) && strcmp(b, "HardFault_Handler 0x00001234") == 0);

	/* Cap per boot. */
	reboot();
	for (uint32_t i = 0; i < 100; i++) log_one(i);
	CHECK(error_log_count() == 3 + 32);

	/* Wrap: always 64..128 entries, newest first, also after a reboot. */
	for (uint32_t i = 0; i < 1000; i++) {
		if (i % 7 == 0) reboot();
		log_one(1000 + i);
		if (i > 200) CHECK(error_log_count() > 64 && error_log_count() <= 128);
		CHECK(error_log_format(0, a, b, sizeof(a)));
		snprintf(b, sizeof(b), "Unbalanced %u mV", 1000 + (unsigned) i);
		CHECK(strstr(a, b) != NULL);
	}
	CHECK(error_log_format(40, a, b, sizeof(a)) && strstr(a, "Unbalanced 1959 mV"));

	/* Half written page after a power loss: skipped. */
	reboot();
	nand[(uint32_t) next_slot * 2048U] = 0;
	uint8_t n = error_log_count();
	if (next_slot % 64 != 0) {
		log_one(1);
		CHECK(error_log_count() == n + 1);
		reboot();
		CHECK(error_log_format(0, a, b, sizeof(a)) && strstr(a, "Unbalanced 1 mV"));
	} else CHECK(0);

	/* Bad block: the other one is used. */
	CHECK(error_log_clear() == 0 && error_log_count() == 0);
	fail_erase = 0;
	log_one(7);
	CHECK(error_log_count() == 1 && next_slot == 65);
	reboot();
	CHECK(error_log_format(0, a, b, sizeof(a)) && strstr(a, "Unbalanced 7 mV"));

	/* No flash: nothing happens. */
	error_log_init(0); log_one(9);
	CHECK(error_log_count() == 0 && error_log_clear() != 0);

	printf(fails ? "error_log: %d FAILED\n" : "error_log: OK\n", fails);
	return fails != 0;
}
