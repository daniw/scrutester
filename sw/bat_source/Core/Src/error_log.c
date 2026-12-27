/*
 * error_log.c
 *
 * See error_log.h.
 *
 *  Created on: Dec 27, 2026
 *      Author: ahorat
 */

#include "error_log.h"
#include "w25n01gv.h"
#include "rtc.h"
#include "adc.h"
#include "statemachine.h"
#include "menu.h"
#include "protection.h"
#include "error.h"
#include <stddef.h>
#include <stdio.h>
#include <string.h>

extern w25n01gv_handle flash;
extern ADC_MEAS_DATA adc_data;
extern statemachine_t statemachine_handle;

#define ERROR_LOG_MAGIC       0x31474C45u /* "ELG1" */
#define ERROR_LOG_FIRST_BLOCK 64U // the icon store uses the blocks from 0
#define ERROR_LOG_BLOCKS      2U
#define ERROR_LOG_BLOCK_SIZE  (W25N01GV_PAGES_PER_BLOCK * W25N01GV_PAGE_SIZE)
#define ERROR_LOG_BASE_ADDR   (ERROR_LOG_FIRST_BLOCK * ERROR_LOG_BLOCK_SIZE)
#define ERROR_LOG_SLOTS       (ERROR_LOG_BLOCKS * W25N01GV_PAGES_PER_BLOCK)
#define ERROR_LOG_PENDING     8U
// Alternating errors must not push out the older entries.
#define ERROR_LOG_MAX_PER_BOOT 32U

static uint32_t slot_seq[ERROR_LOG_SLOTS]; // 0 = no entry
static uint32_t last_seq;
static uint8_t next_slot;
static uint8_t available;

static error_log_entry_t pending[ERROR_LOG_PENDING];
static uint8_t pending_count;
static uint8_t added; // since boot

static error_log_entry_t last; // last one added since boot, type 0 = none
static uint16_t last_repeats;

/* Same algorithm as in icon_store.c / config_store.c. */
static uint32_t error_log_crc32(const uint8_t *data, uint32_t length) {
	uint32_t crc = 0xFFFFFFFF;

	for (uint32_t i = 0; i < length; i++) {
		crc ^= data[i];
		for (int8_t j = 7; j >= 0; j--)
			crc = (crc >> 1) ^ (0xEDB88320 & -(crc & 1));
	}
	return ~crc;
}

static uint32_t slot_addr(uint8_t slot) {
	return ERROR_LOG_BASE_ADDR + (uint32_t) slot * W25N01GV_PAGE_SIZE;
}

/** @brief Reads and checks one slot. @return 1 if it holds a valid entry. */
static uint8_t read_slot(uint8_t slot, error_log_entry_t *e) {
	return w25n01gv_read(&flash, (uint8_t*) e, slot_addr(slot), sizeof(*e)) == W25N01GV_OK
			&& e->magic == ERROR_LOG_MAGIC
			&& e->crc == error_log_crc32((const uint8_t*) e, offsetof(error_log_entry_t, crc));
}

void error_log_init(uint8_t flash_ok) {
	error_log_entry_t e;

	memset(slot_seq, 0, sizeof(slot_seq));
	last_seq = 0;
	next_slot = 0;
	available = flash_ok;
	if (!flash_ok)
		return;
	for (uint8_t s = 0; s < ERROR_LOG_SLOTS; s++) {
		if (!read_slot(s, &e))
			continue;
		slot_seq[s] = e.seq;
		if (e.seq > last_seq) {
			last_seq = e.seq;
			next_slot = (uint8_t) ((s + 1U) % ERROR_LOG_SLOTS);
		}
	}
}

void error_log_add(error_log_type_t type, uint32_t data, const char *text) {
	RTC_TimeTypeDef time = { 0 };
	RTC_DateTypeDef date = { 0 };
	uint8_t mode = (uint8_t) statemachine_handle.current_mode;

	if (last.type == type && last.data == data && last.mode == mode) {
		if (last_repeats < UINT16_MAX)
			last_repeats++;
		return;
	}
	if (added >= ERROR_LOG_MAX_PER_BOOT || pending_count >= ERROR_LOG_PENDING)
		return;
	added++;

	memset(&last, 0, sizeof(last));
	last.magic = ERROR_LOG_MAGIC;
	last.type = (uint8_t) type;
	last.data = data;
	last.mode = mode;
	last.prev_repeats = last_repeats;
	last_repeats = 0;
	last.uptime_s = HAL_GetTick() / 1000U;
	last.v_term_mV = adc_data.converted.v_term_ext_mv;
	last.i_out_mA = adc_data.converted.i_out_ext_mA;
	last.i_iso_uA = adc_data.converted.i_iso_ext_uA;
	HAL_RTC_GetTime(&hrtc, &time, RTC_FORMAT_BIN); // time first, unlocks the date
	HAL_RTC_GetDate(&hrtc, &date, RTC_FORMAT_BIN);
	last.year = date.Year;
	last.month = date.Month;
	last.day = date.Date;
	last.hour = time.Hours;
	last.minute = time.Minutes;
	last.second = time.Seconds;
	if (text != NULL)
		snprintf(last.text, sizeof(last.text), "%s", text);
	pending[pending_count++] = last;
}

void error_log_watch(uint16_t protection_errors, uint16_t bms_safety) {
	static uint16_t seen_protection, seen_bms;
	uint16_t new_protection = protection_errors & (uint16_t) ~seen_protection;
	uint16_t new_bms = bms_safety & (uint16_t) ~seen_bms;

	seen_protection = protection_errors;
	seen_bms = bms_safety;
	if (new_protection)
		error_log_add(ERROR_LOG_PROTECTION, new_protection, NULL);
	if (new_bms)
		error_log_add(ERROR_LOG_BMS, new_bms, NULL);
}

/** @brief Writes an entry to the next slot, erases the block before its first. */
static int8_t store(error_log_entry_t *e) {
	e->seq = last_seq + 1U;
	e->crc = error_log_crc32((const uint8_t*) e, offsetof(error_log_entry_t, crc));

	// Retry: a page left half written by a power loss, or a bad block.
	for (uint8_t i = 0; i < 3; i++) {
		uint8_t slot = next_slot;

		if (slot % W25N01GV_PAGES_PER_BLOCK == 0) {
			memset(&slot_seq[slot], 0, W25N01GV_PAGES_PER_BLOCK * sizeof(slot_seq[0]));
			if (w25n01gv_erase(&flash, slot_addr(slot),
					slot_addr(slot) + ERROR_LOG_BLOCK_SIZE - 1U) != W25N01GV_OK) {
				next_slot = (uint8_t) ((slot + W25N01GV_PAGES_PER_BLOCK) % ERROR_LOG_SLOTS);
				continue;
			}
		}
		next_slot = (uint8_t) ((slot + 1U) % ERROR_LOG_SLOTS);
		if (w25n01gv_write(&flash, (uint8_t*) e, slot_addr(slot), sizeof(*e)) == W25N01GV_OK) {
			last_seq = e->seq;
			slot_seq[slot] = e->seq;
			return 0;
		}
	}
	return -1;
}

void error_log_work(void) {
	if (pending_count == 0 || !available)
		return;
	if (store(&pending[0]) != 0)
		printf("Error log: write failed\r\n");
	pending_count--;
	memmove(&pending[0], &pending[1], pending_count * sizeof(pending[0]));
}

uint8_t error_log_count(void) {
	uint8_t n = 0;

	for (uint8_t s = 0; s < ERROR_LOG_SLOTS; s++)
		n += slot_seq[s] != 0;
	return n;
}

/** @brief Reads the n-th newest entry. @return 1 if valid. */
static uint8_t read_entry(uint8_t n, error_log_entry_t *e) {
	for (uint8_t i = 1; i <= ERROR_LOG_SLOTS; i++) {
		uint8_t slot = (uint8_t) ((next_slot + ERROR_LOG_SLOTS - i) % ERROR_LOG_SLOTS);

		if (slot_seq[slot] != 0 && n-- == 0)
			return read_slot(slot, e);
	}
	return 0;
}

uint8_t error_log_format(uint8_t n, char *line1, char *line2, uint32_t size) {
	error_log_entry_t e, newer;
	uint32_t repeats = last_repeats;
	char name[40] = "";

	if (!read_entry(n, &e))
		return 0;
	if (n > 0)
		repeats = read_entry((uint8_t) (n - 1U), &newer) ? newer.prev_repeats : 0;

	switch (e.type) {
	case ERROR_LOG_PROTECTION:
		for (uint32_t bit = 1; bit <= UINT16_MAX; bit <<= 1) {
			size_t len = strlen(name);
			if (e.data & bit)
				snprintf(name + len, sizeof(name) - len, "%s%s", len ? "+" : "",
						protection_source_name((protection_source_t) bit));
		}
		break;
	case ERROR_LOG_BMS:
		snprintf(name, sizeof(name), "BMS A=%02X B=%02X",
				(unsigned) (e.data >> 8) & 0xFFU, (unsigned) e.data & 0xFFU);
		break;
	case ERROR_LOG_FAULT:
		snprintf(name, sizeof(name), "FAULT");
		break;
	case ERROR_LOG_WATCHDOG:
		snprintf(name, sizeof(name), "Watchdog reset");
		break;
	case ERROR_LOG_CHARGE_TIMEOUT:
		snprintf(name, sizeof(name), "Charge timeout");
		break;
	case ERROR_LOG_UNBALANCED:
		snprintf(name, sizeof(name), "Unbalanced %lu mV", (unsigned long) e.data);
		break;
	case ERROR_LOG_QUEUE:
		snprintf(name, sizeof(name), "%s %lu", error_name((ERROR_CODE) (e.data >> 24)),
				(unsigned long) (e.data & 0xFFFFFFU));
		break;
	default:
		snprintf(name, sizeof(name), "?");
		break;
	}

	int len;
	if (e.year != 0)
		len = snprintf(line1, size, "%02u-%02u-%02u %02u:%02u ", e.year, e.month, e.day, e.hour, e.minute);
	else
		len = snprintf(line1, size, "up %lu s ", (unsigned long) e.uptime_s);
	if (repeats)
		snprintf(line1 + len, size - (uint32_t) len, "%lux %s", (unsigned long) repeats + 1U, name);
	else
		snprintf(line1 + len, size - (uint32_t) len, "%s", name);

	const char *mode = menu_name_for_mode((statemachine_modes_t) e.mode);
	if (e.type == ERROR_LOG_FAULT)
		snprintf(line2, size, "%s 0x%08lX", e.text, (unsigned long) e.data);
	else if (e.type == ERROR_LOG_WATCHDOG)
		line2[0] = '\0'; // logged at boot, no mode or measurements
	else if (e.mode == STATEMACHINE_MODE_ISOMETER || e.mode == STATEMACHINE_MODE_RESISTANCE_1mA)
		snprintf(line2, size, "%s %ld mV %ld uA", mode, (long) e.v_term_mV, (long) e.i_iso_uA);
	else
		snprintf(line2, size, "%s %ld mV %ld mA", mode, (long) e.v_term_mV, (long) e.i_out_mA);
	return 1;
}

int8_t error_log_clear(void) {
	if (!available || w25n01gv_erase(&flash, ERROR_LOG_BASE_ADDR,
			ERROR_LOG_BASE_ADDR + ERROR_LOG_BLOCKS * ERROR_LOG_BLOCK_SIZE - 1U) != W25N01GV_OK)
		return -1;
	memset(slot_seq, 0, sizeof(slot_seq));
	memset(&last, 0, sizeof(last));
	last_repeats = 0;
	next_slot = 0;
	added = 0;
	pending_count = 0;
	return 0;
}
