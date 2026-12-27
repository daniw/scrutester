/*
 * error_log.h
 *
 * Persistent error log in the QSPI flash: two erase blocks used in turn, one
 * entry per page. Main context only.
 *
 *  Created on: Dec 27, 2026
 *      Author: ahorat
 */

#ifndef INC_ERROR_LOG_H_
#define INC_ERROR_LOG_H_

#include <stdint.h>

typedef enum {
	ERROR_LOG_PROTECTION = 1, // data = PROTECTION_SRC_* bits
	ERROR_LOG_BMS,            // data = safety status A << 8 | B
	ERROR_LOG_FAULT,          // data = address, text = fault name
	ERROR_LOG_WATCHDOG,
	ERROR_LOG_CHARGE_TIMEOUT,
	ERROR_LOG_UNBALANCED,     // data = cell spread in mV
	ERROR_LOG_QUEUE           // data = ERROR_CODE << 24 | low 24 bits of the error data
} error_log_type_t;

typedef struct {
	uint32_t magic;
	uint32_t seq;
	uint32_t uptime_s;
	uint32_t data;
	int32_t v_term_mV;
	int32_t i_out_mA;
	int32_t i_iso_uA;
	uint16_t prev_repeats;    // how often the entry before this one repeated
	uint8_t type;             // error_log_type_t
	uint8_t mode;             // statemachine_modes_t
	uint8_t year, month, day, hour, minute, second; // year 0 = clock never set
	char text[18];
	uint32_t crc;
} error_log_entry_t;

/** @brief Finds the newest entry. Call after the flash init. */
void error_log_init(uint8_t flash_ok);

/**
 * @brief Queues an entry with the present time, mode and measurements. The
 * same event again only counts.
 * @param text Extra text (fault name) or NULL.
 */
void error_log_add(error_log_type_t type, uint32_t data, const char *text);

/** @brief Logs protection errors and BMS safety faults when they appear. */
void error_log_watch(uint16_t protection_errors, uint16_t bms_safety);

/** @brief Main loop: writes one queued entry to the flash. */
void error_log_work(void);

/** @brief Number of entries in the flash. */
uint8_t error_log_count(void);

/**
 * @brief Formats an entry as two lines.
 * @param n 0 = newest.
 * @return 0 if the entry cannot be read.
 */
uint8_t error_log_format(uint8_t n, char *line1, char *line2, uint32_t size);

/** @brief Deletes all entries. @return 0 on success. */
int8_t error_log_clear(void);

#endif /* INC_ERROR_LOG_H_ */
