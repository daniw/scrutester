/*******************************************************************************/
/*
 * File: cli.c
 * Author: Andreas Horat
 */
/*******************************************************************************/
/*
 * This file contains a very simple command line interface.
 */
/*******************************************************************************/

#include "cli.h"
#include "ctrl_main.h"

#include "stdio.h"
#include "stdlib.h"
#include <string.h>
#include "stdbool.h"
#include "event.h"
#include "error.h"
#include "aux_io_ctrl.h"
#include "bq76905.h"
#include "adc.h"
#include "ads131m04.h"
#include "dac.h"
#include <stdarg.h>
#include "tim.h"
#include "hrtim.h"
#include "ui_ctrl.h"
#include "gpio.h"
#include "irq_priority.h"
#include "w25n01gv.h"
#include "ctrl_param.h"
#include "hv_duty_limit.h"
#include "rtc.h"
#include "lcd.h"
#include "input.h"
#include "config_store.h"
#include "icon_store.h"
#include "calibration.h"
#include "ext_range.h"
#include "protection.h"
#include "watchdog.h"
#include "error_log.h"
#include "emc_monitor.h"
#include "cli_flash_test.h"

#ifdef CLI_ENABLED

char line_buffer[LINE_BUF_SIZE];
char *arg_locs[MAX_NUM_ARGS+1];
uint8_t number_of_args;
uint8_t line_buffer_index;

// ToDo Check why Index of Command gets wrong some times.
#define history_SIZE 5
char history[history_SIZE][LINE_BUF_SIZE];
int  history_count = 0;
int  history_index = -1;


extern BQ76905_handle bms;
extern ADC_MEAS_DATA adc_data;
extern HRTIM_HandleTypeDef hhrtim1;
extern ADS131M04_handle ext_adc;
extern ctrl_main_t ctrl_main_handle;
extern I2C_HandleTypeDef *i2c_handle;
extern w25n01gv_handle flash;

// Uart handling
UART_HandleTypeDef *cli_huart;

// Keyboard control mode (see cmd_control() / cli_control_process_byte())
static uint8_t cli_control_active = 0;
static uint8_t cli_control_esc_state = 0; // 0=normal, 1=ESC seen, 2='[' seen
static uint32_t cli_control_esc_tick = 0;

// Forward declarations
static void cli_process_line(void);
static void cli_control_process_byte(char c);

// Function declarations
void cmd_help(void);
void cmd_saveEEPROM(void);
void cmd_readEEPROM(void);
void cmd_turnOff(void);
void cmd_printGPIO(void);
void cmd_setGPIO(void);
void cmd_setDAC(void);
void cmd_printBMS(void);
void cmd_printADC(void);
void cmd_setDuty(void);
void cmd_PWM_en(void);
void cmd_setRef(void);
void cmd_test_i2c(void);
void cmd_setLED(void);
void cmd_setBacklight(void);
void cmd_readLux(void);
void cmd_printFlashID(void);
void cmd_readFlash(void);
void cmd_eraseFlash(void);
void cmd_changeState(void);
void cmd_setCtrlGain(void);
void cmd_set1ARef(void);
void cmd_printRTC(void);
void cmd_setRTC(void);
void cmd_testLCD(void);
void cmd_control(void);
void cmd_zeroCal(void);
void cmd_gainCal(void);
void cmd_setOffset(void);
void cmd_setGain(void);
void cmd_gainCalFill(void);
void cmd_setSerial(void);
void cmd_flashIcons(void);
void cmd_printProtection(void);
void cmd_wdtTest(void);
void cmd_errLog(void);
#ifdef EMI_DEBUG
void cmd_emcReport(void);
#endif
#ifdef CHARGE_DEBUG
void cmd_chargeStep(void);
void cmd_chargeNext(void);
#endif

#ifdef CLI_DEBUG
#define CLI_DEBUG_ONLY()
#else
// Commands that bypass the interlocks: refused unless CLI_DEBUG (debug.h).
#define CLI_DEBUG_ONLY() do { printf("debug build only (CLI_DEBUG)\r\n"); return; } while (0)
#endif

// List of functions pointers corresponding to each command
void (*cmd_func[])(void) = {
	cmd_help,
	cmd_saveEEPROM,
	cmd_readEEPROM,
	cmd_turnOff,
	cmd_printGPIO,
	cmd_setGPIO,
	cmd_setDAC,
	cmd_printBMS,
	cmd_printADC,
	cmd_setDuty,
	cmd_PWM_en,
	cmd_setRef,
	cmd_test_i2c,
	cmd_setLED,
	cmd_setBacklight,
	cmd_readLux,
	cmd_printFlashID,
	cmd_readFlash,
	cmd_eraseFlash,
	cmd_writeFlash,
	cmd_testFlash,
	cmd_changeState,
	cmd_setCtrlGain,
	cmd_printRTC,
	cmd_setRTC,
	cmd_testLCD,
	cmd_control,
	cmd_zeroCal,
	cmd_gainCal,
	cmd_setOffset,
	cmd_setGain,
	cmd_gainCalFill,
	cmd_setSerial,
	cmd_flashIcons,
	cmd_printProtection,
	cmd_set1ARef,
	cmd_wdtTest,
	cmd_errLog
#ifdef EMI_DEBUG
	,
	cmd_emcReport
#endif
#ifdef CHARGE_DEBUG
	,
	cmd_chargeStep,
	cmd_chargeNext
#endif
};

// List of command names
const char *cmd_str[] = {
		"help",
		"saveEEPROM",
		"readEEPROM",
		"turnOff" ,
		"pGPIO",
		"setGPIO",
		"setDAC",
		"pBMS",
		"pADC",
		"setDuty",
		"enPWM",
		"setRef",
		"test_i2c",
		"setLED",
		"setBacklight",
		"readLux",
		"pFlashID",
		"readFlash",
		"eraseFlash",
		"writeFlash",
		"testFlash",
		"state",
		"setPI",
		"pRTC",
		"setRTC",
		"testLCD",
		"control",
		"zeroCal",
		"gainCal",
		"setOffset",
		"setGain",
		"gainCalFill",
		"setSerial",
		"flashIcons",
		"pProt",
		"set1ARef",
		"wdtTest",
		"errLog"
#ifdef EMI_DEBUG
		,
		"emcReport"
#endif
#ifdef CHARGE_DEBUG
		,
		"chargeStep",
		"chargeNext"
#endif
};

// List of command names including arguments
const char *cmd_arg_str[] = {
		"help {command}",
		"saveEEPROM",
		"readEEPROM",
		"turnOff" ,
		"pGPIO",
		"setGPIO [pin] [value]",
		"setDAC [value]",
		"pBMS",
		"pADC {loops}",
		"setDuty [channel: 0=PRIM,1=SEK,2=HV] [duty]",
		"enPWM [channel: 0=PRIM,1=SEK,2=HV,3=all (disable only)] [0 disable | 1 enable]",
		"setRef [counts: 500 mV (60V/EMI), 100 mA (10A), ISOMETER index 0-3]",
		"test_i2c",
		"setLED [current, 0.1mA]",
		"setBacklight [current, 0.1mA]",
		"readLux",
		"pFlashID",
		"readFlash [address] [size]",
		"eraseFlash [address / \"Full\"] {number of blocks}",
		"writeFlash [address] [size] [data]",
		"testFlash",
		"state [new state: 0-10]",
		"setPI [ID] [P Gain] [I Gain]",
		"pRTC",
		"setRTC [year] [month] [day] [hour] [minute] [second] {weekday}",
		"testLCD",
		"control -- arrows=encoder Enter=OK Esc=ESC Space=OUT(toggle) q=quit",
		"zeroCal [channel: 0=V_TERM,1=V_SENS,2=V_OUT,3=V_HV,4=I_OUT,5=I_ISO,6=V_IN]",
		"gainCal [channel: 0=V_TERM,1=V_SENS,2=V_OUT,3=V_HV,4=I_OUT,5=I_ISO,6=V_IN] [reference value] -- ext range = smallest label >= reference, reference 10..100 % of it",
		"setOffset [channel: 0=V_TERM,1=V_SENS,2=V_OUT,3=V_HV,4=I_OUT,5=I_ISO,6=V_IN] [raw offset] {ext raw offset} {ext range 0-3} (V_SENS: [raw offset] {range})",
		"setGain [channel: 0=V_TERM,1=V_SENS,2=V_OUT,3=V_HV,4=I_OUT,5=I_ISO,6=V_IN] [gain] {ext gain} {ext range 0-3} (V_SENS: [gain] {range})",
		"gainCalFill [channel: 0=V_TERM,1=V_SENS,4=I_OUT,5=I_ISO] [interp | skip] -- end a gainCal run, interpolate or keep the ranges not calibrated",
		"setSerial [serial number]",
		"flashIcons",
		"pProt -- print protection status per source",
		"set1ARef [12-bit DAC value]",
		"wdtTest [isr] -- hang the main loop (or stop the control ISR) on purpose; the watchdog should reset the board in ~2 s",
		"errLog [clear] -- print the error log, newest first, or delete it"
#ifdef EMI_DEBUG
		,
		"emcReport -- EMC monitor summary per channel"
#endif
#ifdef CHARGE_DEBUG
		,
		"chargeStep [0 disable | 1 enable] -- hold CHARGE after precharge (relay open) until chargeNext",
		"chargeNext -- release a chargeStep hold: close the output relay and start the current ramp"
#endif
};

int cmd_index;

int num_commands = sizeof(cmd_str) / sizeof(char*);
#endif

/**
 * Initialises the CLI
 */
void cli_init(UART_HandleTypeDef *huart1) {
	cli_huart = huart1;
	setbuf(stdin, NULL); //TO HANDLE INPUT BUFFER WHEN USING SCANF/COUT

#ifdef CLI_ENABLED
	line_buffer_index = 0;
	number_of_args = 0;
	memset(line_buffer, 0, LINE_BUF_SIZE);
    memset(history, 0, sizeof(history));
    history_count = 0;
    history_index = -1;
	SET_BIT(cli_huart->Instance->CR1, USART_CR1_RXNEIE_RXFNEIE);
	HAL_NVIC_SetPriority(USART2_IRQn, IRQ_PRIO_AUX, IRQ_SUBPRIO_NONE);
	HAL_NVIC_EnableIRQ(USART2_IRQn);
	printf("Serial Interface enabled V 1.0.\r\n");
	printf(">>\r\n");
#endif
}

#ifdef CLI_ENABLED

// RX ring buffer filled by the UART IRQ: polled RX lost pasted input
// whenever a main loop pass took longer than the 8-byte FIFO.
#define CLI_RX_BUF_SIZE 256U
static volatile uint8_t cli_rx_buf[CLI_RX_BUF_SIZE];
static volatile uint16_t cli_rx_head; // written by the IRQ
static volatile uint16_t cli_rx_tail; // written by cli_readline()

void USART2_IRQHandler(void) {
	USART_TypeDef *u = cli_huart->Instance;
	while (u->ISR & USART_ISR_RXNE_RXFNE) {
		uint8_t c = (uint8_t) u->RDR;
		uint16_t next = (cli_rx_head + 1) % CLI_RX_BUF_SIZE;
		if (next != cli_rx_tail) { // full: drop
			cli_rx_buf[cli_rx_head] = c;
			cli_rx_head = next;
		}
	}
	u->ICR = USART_ICR_ORECF; // an overrun would retrigger the IRQ forever
}

/**
 * Takes one received byte from the RX buffer.
 * @param c Byte out.
 * @return 1 if a byte was available.
 */
static int cli_getc(char *c) {
	if (cli_rx_tail == cli_rx_head)
		return 0;
	*c = (char) cli_rx_buf[cli_rx_tail];
	cli_rx_tail = (cli_rx_tail + 1) % CLI_RX_BUF_SIZE;
	return 1;
}

int _write(int fd, char *ptr, int len) {
	(void) fd;
	HAL_UART_Transmit(cli_huart, (uint8_t*) ptr, len, 100);
	return len;
}

void cli_printf(const char *fmt, ...) {
  static char buffer[64];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buffer, sizeof(buffer), fmt, args);
  va_end(args);

  uint16_t len = strlen(buffer);
  HAL_UART_Transmit(cli_huart,(uint8_t*)buffer, len, 100);
}

/**
 * Read the line from the buffer
 *
 * @return Returns true if line is available in buffer.
 */
bool cli_readline(void) {
	char c;
	bool ret = false;
	// 0=normal, 1=ESC seen, 2='[' seen
    static uint8_t esc_state = 0;

    // A lone Esc keypress in keyboard-control mode never gets a follow-up
    // '[' byte, so it has to be resolved on a timeout instead of by looking
    // at the next byte (which may not exist / may belong to the next key).
    if (cli_control_active && cli_control_esc_state == 1
    		&& (HAL_GetTick() - cli_control_esc_tick) > 25) {
    	cli_control_esc_state = 0;
    	input_cli_pulse_esc();
    }

	while (cli_getc(&c)) {
		ret = true;

		if (cli_control_active) {
			cli_control_process_byte(c);
			continue;
		}

        // --- Handle escape sequences (arrow keys) ---
        if (esc_state == 1) {
            if (c == '[') {
            	esc_state = 2;
            	continue;
            }
            esc_state = 0;
        } else if (esc_state == 2) {
            if (c == 'A') { // ↑ Up arrow
                if (history_count > 0) {
                    if (history_index > 0)
                        history_index--;
                    else
                        history_index = 0;

                    strcpy(line_buffer, history[history_index]);
                    line_buffer_index = strlen(line_buffer);
                    cli_printf("\r> %s\x1B[K", line_buffer);
                }
            } else if (c == 'B') { // ↓ Down arrow
                if (history_index < history_count - 1)
                    history_index++;
                else
                    history_index = history_count;

                if (history_index < history_count)
                    strcpy(line_buffer, history[history_index]);
                else
                    line_buffer[0] = '\0';

                line_buffer_index = strlen(line_buffer);
                cli_printf("\r> %s\x1B[K", line_buffer);
            }
            esc_state = 0;
            continue;
        }

        // ESC = start of escape sequence
        if (c == 27) {
        	esc_state = 1;
        	continue;
        }

        // --- Handle ENTER ---
        if (c == '\r' || c == '\n') {
            if (line_buffer_index > 0) {
                line_buffer[line_buffer_index] = 0;
                cli_printf("\r\n");
                cli_process_line();
                line_buffer_index = 0;
                memset(line_buffer, 0, sizeof(line_buffer));
                cli_printf("> ");
            } else {
            	cli_printf("\r\n> ");
            }
        }

        else if (c == '\t') { // Tab key for autocomplete
            char *current = line_buffer;
            size_t len = strlen(current);

            int matches = 0;
            const char *match = NULL;

            for (int i = 0; i < num_commands; i++) {
                if (strncmp(cmd_str[i], current, len) == 0) {
                    if (matches == 0)
                        match = cmd_str[i];
                    matches++;
                }
            }

            if (matches == 1 && match) {
                // Single match -> autocomplete
                strcpy(line_buffer, match);
                line_buffer_index = strlen(line_buffer);
                cli_printf("\r> %s\x1B[K", line_buffer); // Update line
            } else if (matches > 1) {
                // Multiple matches -> show list
            	cli_printf("\r\n");
                for (int i = 0; i < num_commands; i++) {
                    if (strncmp(cmd_str[i], current, len) == 0)
                    	cli_printf("%s\r\n", cmd_str[i]);
          }
                cli_printf("> %s", line_buffer); // Reprint current input
            }
        }

        else if ((c == '\b' || c == 127) && line_buffer_index > 0) {
            line_buffer_index--;
            cli_printf("\b \b");
        }
        else if (line_buffer_index < LINE_BUF_SIZE - 1 && c >= 32 && c <= 126) {
            line_buffer[line_buffer_index++] = c;
            cli_printf("%c", c);
        }
    }
	return ret;
}

/**
 * Byte parser for keyboard-control mode (see cmd_control()). Drives input.c's
 * CLI-simulated encoder/buttons instead of the normal line editor:
 *   Left/Down or Right/Up = encoder step, Enter = OK, Esc = ESC,
 *   Space = OUT (toggle, since a terminal has no key-release event), q = quit.
 *
 * Note: if Esc is immediately followed by an unrelated key (not '['), that
 * key is swallowed while the lone-Esc timeout resolves -- a minor limitation
 * of a dev/test-only feature, not worth a re-entrant parse for.
 */
static void cli_control_process_byte(char c) {
	if (cli_control_esc_state == 1) {
		if (c == '[') {
			cli_control_esc_state = 2;
			return;
		}
		cli_control_esc_state = 0;
		input_cli_pulse_esc();
		return;
	}
	if (cli_control_esc_state == 2) {
		switch (c) {
		case 'B': /* Down */
		case 'C': /* Right */
			input_cli_encoder_step(+1);
			break;
		case 'A': /* Up */
		case 'D': /* Left */
			input_cli_encoder_step(-1);
			break;
		default:
			break;
		}
		cli_control_esc_state = 0;
		return;
	}
	if (c == 27) {
		cli_control_esc_state = 1;
		cli_control_esc_tick = HAL_GetTick();
		return;
	}
	if (c == '\r' || c == '\n') {
		input_cli_pulse_ok();
		return;
	}
	if (c == ' ') {
		input_cli_toggle_out();
		return;
	}
	if (c == 'q' || c == 'Q') {
		cli_control_active = 0;
		input_set_source(INPUT_SOURCE_HW);
		cli_printf("\r\nExiting keyboard control mode.\r\n> ");
		return;
	}
}

/**
 * Parse the line into the arguments
 *
 * @return Returns the number of available arguments
 */
static void cli_process_line(void) {
    number_of_args = 0;
    line_buffer[strcspn(line_buffer, "\r\n")] = 0;

    char full_line_copy[LINE_BUF_SIZE];
    strncpy(full_line_copy, line_buffer, LINE_BUF_SIZE);
    full_line_copy[LINE_BUF_SIZE - 1] = '\0';

    arg_locs[number_of_args] = strtok(line_buffer, " ");
    while (arg_locs[number_of_args] != NULL && number_of_args < MAX_NUM_ARGS) {
        arg_locs[++number_of_args] = strtok(NULL, " ");
    }



    if (number_of_args == 0)
        return;

    if ((arg_locs[0] != NULL) && (arg_locs[number_of_args] == NULL))
        number_of_args--;

    for (int i = 0; i < num_commands; i++) {
        if (strcmp(arg_locs[0], cmd_str[i]) == 0) {
        	if ((history_count <= 0) || (strcmp(history[history_count-1], full_line_copy) != 0)){
            // --- Store command line in history ---
                if (strlen(full_line_copy) > 0) {
                    if (history_count < history_SIZE) {
                        strcpy(history[history_count++], full_line_copy);
                    } else {
                        for (int j = 1; j < history_SIZE; j++)
                            strcpy(history[j - 1], history[j]);
                        strcpy(history[history_SIZE - 1], full_line_copy);
                    }
                }
                history_index = history_count;
            }
        	cmd_index = i;
            (*cmd_func[i])();;
            return;
        }
    }

    printf("Invalid command.\r\n");
}
#endif

/**
 * CLI Worker function that executes the command if correct
 */
void cli_loop(void) {
#ifdef CLI_ENABLED
	if (!cli_readline())
		return;
#endif
}

#ifdef CLI_ENABLED
/**
 * Print Help Message
 */
void cmd_help(void) {
	CLI_CHECK_ARG_CNT_MAX(1);

	if (number_of_args == 1) {
		for (int i = 0; i < num_commands; i++) {
			if (strcmp(arg_locs[1], cmd_str[i]) == 0) {
				printf("Usage: \r\n");
				printf("  %s\r\n", cmd_arg_str[i]);
				if (strcmp(cmd_str[i], "setPI") == 0) {
					printf("Valid IDs:\r\n");
					for (int j = 0; j < CTRL_PID_TABLE_LEN; j++) {
						printf("  %d = %s\r\n", j, ctrl_pid_table[j].name);
					}
				}
				return;
			}
		}
		printf("Invalid command\r\n");
	}
	printf("Simple Interface for configuration only.\r\n");
	for (int i = 0; i < num_commands; i++){
		printf("\t%s\r\n", cmd_arg_str[i]);
	}
}

/*********************** Functions ************************************/

/**
 * Snapshots the live ADC calibration (see zeroCal/gainCal) and PID
 * gains (see setPI) into config_store and persists the calibration
 * block to the EEPROM. zeroCal/gainCal already persist on their own,
 * so this is mainly useful after manually tweaking PID gains.
 */
void cmd_saveEEPROM(void) {
	config_store.calibration.v_term_offset_mv = adc_data.v_term_offset;
	config_store.calibration.v_term_gain      = adc_data.v_term_gain;
	config_store.calibration.i_out_offset_ma  = adc_data.i_out_offset;
	config_store.calibration.i_out_gain       = adc_data.i_out_gain;
	config_store.calibration.i_iso_offset_ua  = adc_data.i_iso_offset;
	config_store.calibration.i_iso_gain       = adc_data.i_iso_gain;
	config_store.calibration.v_in_offset_mv   = adc_data.v_in_offset;
	config_store.calibration.v_in_gain        = adc_data.v_in_gain;
	config_store.calibration.v_out_offset     = adc_data.v_out_offset;
	config_store.calibration.v_out_gain       = adc_data.v_out_gain;
	config_store.calibration.v_hv_offset      = adc_data.v_hv_offset;
	config_store.calibration.v_hv_gain        = adc_data.v_hv_gain;

	for (int i = 0; i < CTRL_PID_TABLE_LEN; i++) {
		const ctrl_pid_entry_t *e = &ctrl_pid_table[i];
		*e->cal_p = e->ctrl->P_gain;
		*e->cal_i = e->ctrl->I_gain;
	}

	if (config_store_store() == 0)
		printf("EEPROM: calibration saved\r\n");
	else
		printf("EEPROM: save failed\r\n");
}

/**
 * Re-reads the config store from the EEPROM and prints it to the
 * Serial Port.
 */
/**
 * Prints a float with 6 decimal digits. This project links
 * --specs=nano.specs without -u _printf_float, so newlib-nano's printf
 * silently drops %f support - this avoids depending on it at all.
 */
static void cli_printFloat(float value) {
	int is_negative = value < 0;
	float abs_value = is_negative ? -value : value;
	int32_t whole = (int32_t) abs_value;
	float frac = abs_value - (float) whole;
	if (is_negative)
		printf("-%ld.%06lu", (long) whole, (unsigned long) (frac * 1000000.0f));
	else
		printf("%ld.%06lu", (long) whole, (unsigned long) (frac * 1000000.0f));
}

static const char *const EXT_CH_NAMES[EXT_RANGE_CH_COUNT] = {
		[EXT_CH_V_TERM] = "V_TERM", [EXT_CH_I_OUT] = "I_OUT",
		[EXT_CH_V_SENS] = "V_SENS", [EXT_CH_I_ISO] = "I_ISO" };

void cmd_readEEPROM(void) {
	config_store_read();
	printf("Serial Number:       %u\r\n", config_store.hardware_data.serial_number);

	printf("V_TERM offset/gain:  %u mV / ", config_store.calibration.v_term_offset_mv);
	cli_printFloat(config_store.calibration.v_term_gain);
	printf("\r\n");

	printf("I_OUT  offset/gain:  %u mA / ", config_store.calibration.i_out_offset_ma);
	cli_printFloat(config_store.calibration.i_out_gain);
	printf("\r\n");

	printf("I_ISO  offset/gain:  %u uA / ", config_store.calibration.i_iso_offset_ua);
	cli_printFloat(config_store.calibration.i_iso_gain);
	printf("\r\n");

	printf("V_OUT  offset/gain:  %u mV / ", config_store.calibration.v_out_offset);
	cli_printFloat(config_store.calibration.v_out_gain);
	printf("\r\n");

	printf("V_IN   offset/gain:  %u mV / ", config_store.calibration.v_in_offset_mv);
	cli_printFloat(config_store.calibration.v_in_gain);
	printf("\r\n");

	printf("V_HV   offset/gain:  %u mV / ", config_store.calibration.v_hv_offset);
	cli_printFloat(config_store.calibration.v_hv_gain);
	printf("\r\n");

	// Ext ADC trim per range: offset in uV (input-referred), gain in 10 ppm.
	for (uint8_t c = 0; c < EXT_RANGE_CH_COUNT; c++) {
		for (uint8_t r = 0; r < EXT_RANGE_COUNT; r++) {
			const ext_range_cal_t *k = &config_store.calibration.ext_cal[c][r];
			printf("%-6s_EXT %-6s: %d uV / %d (10 ppm)\r\n", EXT_CH_NAMES[c],
					ext_range_label(c, r), k->offset_uv, k->gain_trim);
		}
	}

	for (int i = 0; i < CTRL_PID_TABLE_LEN; i++) {
		const ctrl_pid_entry_t *e = &ctrl_pid_table[i];
		printf("%-16s P / I: ", e->name);
		cli_printFloat(*e->cal_p);
		printf(" / ");
		cli_printFloat(*e->cal_i * e->rate_hz);
		printf("\r\n");
	}

	printf("I_1A_REF DAC value:  %u\r\n", config_store.calibration.i_1a_ref_dac_value);
}

/**
 * Zeroes one of the six calibratable ADC channels: set the real-world
 * input to zero (short/disconnect for voltage channels, open circuit
 * for current channels) first, then run this. Samples raw ADC counts,
 * stores them as the channel's offset, and persists immediately to
 * the EEPROM.
 */
void cmd_zeroCal(void) {
	uint8_t id;
	char *end;

	CLI_CHECK_ARG_CNT(1);
	id = strtoul(arg_locs[1], &end, 10);
	if (id >= CAL_CH_COUNT) {
		printf("Invalid channel\r\n");
		return;
	}
	calibration_zero((calibration_channel_t) id);
	printf("%s zeroed.\r\n", calibration_channel_name((calibration_channel_t) id));
}

/**
 * Sets the gain (second calibration point) of one of the six
 * calibratable ADC channels: apply a known reference value to the
 * channel's input, then run this with that value. Samples raw ADC
 * counts, computes gain = reference / (raw - offset), and persists
 * immediately to the EEPROM. Run zeroCal on the channel first.
 */
void cmd_gainCal(void) {
	uint8_t id;
	float reference_value;
	char *end;

	CLI_CHECK_ARG_CNT(2);
	id = strtoul(arg_locs[1], &end, 10);
	if (id >= CAL_CH_COUNT) {
		printf("Invalid channel\r\n");
		return;
	}
	reference_value = strtof(arg_locs[2], &end);
	calibration_status_t status = calibration_set_gain((calibration_channel_t) id, reference_value);
	if (status == CALIBRATION_STATUS_RANGE) {
		int8_t e = calibration_ext_index((calibration_channel_t) id);
		printf("%s gain calibration REFUSED: reference outside 10..100 %% of the "
				"auto-ranged range (%s) -- nothing stored.\r\n",
				calibration_channel_name((calibration_channel_t) id),
				ext_range_label((uint8_t) e, ext_range_active((uint8_t) e)));
		return;
	}
	if (status != CALIBRATION_STATUS_OK) {
		printf("%s gain calibration FAILED: reference not applied, channel at "
				"offset, or result out of range -- nothing stored.\r\n",
				calibration_channel_name((calibration_channel_t) id));
		return;
	}
	printf("%s gain set (reference %s %s).\r\n", calibration_channel_name((calibration_channel_t) id),
			arg_locs[2], calibration_channel_unit((calibration_channel_t) id));
}

/**
 * Directly sets a channel's offset (raw ADC counts) to an already-known
 * value, without physically presenting a reference and sampling - e.g.
 * to restore a previously recorded calibration. Persists immediately
 * to the EEPROM. The optional third argument also sets the channel's
 * ext-ADC counterpart offset, for channels that have one (V_TERM/I_OUT/
 * I_ISO); omit it to leave the ext offset untouched. The ext offset is
 * in raw counts at the ext range given by the optional last argument
 * (default 0 = gain 1). V_SENS has the ext ADC only: its value is the ext one.
 */
void cmd_setOffset(void) {
	uint8_t id;
	int32_t raw_offset, raw_ext_offset;
	uint8_t range = 0;
	char *end;

	CLI_CHECK_ARG_CNT_RANGE(2, 4);
	id = strtoul(arg_locs[1], &end, 10);
	if (id >= CAL_CH_COUNT) {
		printf("Invalid channel\r\n");
		return;
	}
	raw_offset = strtol(arg_locs[2], &end, 10);
	if (id == CAL_CH_V_SENS) { // ext only: the optional argument is the range
		CLI_CHECK_ARG_CNT_RANGE(2, 3);
		if (number_of_args == 3)
			range = strtoul(arg_locs[3], &end, 10);
	} else if (number_of_args == 4) {
		range = strtoul(arg_locs[4], &end, 10);
	}
	if (range >= EXT_RANGE_COUNT) {
		printf("Invalid range (0-3)\r\n");
		return;
	}
	if (id != CAL_CH_V_SENS && number_of_args >= 3) {
		raw_ext_offset = strtol(arg_locs[3], &end, 10);
		calibration_set_offset_raw((calibration_channel_t) id, raw_offset, &raw_ext_offset, range);
	} else {
		calibration_set_offset_raw((calibration_channel_t) id, raw_offset, NULL, range);
	}
	printf("%s offset set to %ld %s.\r\n", calibration_channel_name((calibration_channel_t) id),
			(long) raw_offset, calibration_channel_unit((calibration_channel_t) id));
}

/**
 * Directly sets a channel's gain to an already-known value, without
 * physically presenting a reference and sampling - e.g. to restore a
 * previously recorded calibration. Persists immediately to the EEPROM.
 * The optional third argument also sets the channel's ext-ADC
 * counterpart gain, for channels that have one (V_TERM/I_OUT/I_ISO);
 * omit it to leave the ext gain untouched. The ext gain is in unit per
 * count at the ext range given by the optional last argument (default 0).
 * V_SENS has the ext ADC only: its value is the ext one.
 */
void cmd_setGain(void) {
	uint8_t id;
	float gain, ext_gain;
	uint8_t range = 0;
	calibration_status_t status;
	char *end;

	CLI_CHECK_ARG_CNT_RANGE(2, 4);
	id = strtoul(arg_locs[1], &end, 10);
	if (id >= CAL_CH_COUNT) {
		printf("Invalid channel\r\n");
		return;
	}
	gain = strtof(arg_locs[2], &end);
	if (id == CAL_CH_V_SENS) { // ext only: the optional argument is the range
		CLI_CHECK_ARG_CNT_RANGE(2, 3);
		if (number_of_args == 3)
			range = strtoul(arg_locs[3], &end, 10);
	} else if (number_of_args == 4) {
		range = strtoul(arg_locs[4], &end, 10);
	}
	if (range >= EXT_RANGE_COUNT) {
		printf("Invalid range (0-3)\r\n");
		return;
	}
	if (id != CAL_CH_V_SENS && number_of_args >= 3) {
		ext_gain = strtof(arg_locs[3], &end);
		status = calibration_set_gain_raw((calibration_channel_t) id, gain, &ext_gain, range);
	} else {
		status = calibration_set_gain_raw((calibration_channel_t) id, gain, NULL, range);
	}
	if (status != CALIBRATION_STATUS_OK) {
		printf("%s gain NOT set: value must be finite, non-zero and a "
				"plausible magnitude -- nothing stored.\r\n",
				calibration_channel_name((calibration_channel_t) id));
		return;
	}
	printf("%s gain set to %s %s/count.\r\n", calibration_channel_name((calibration_channel_t) id),
			arg_locs[2], calibration_channel_unit((calibration_channel_t) id));
}

/**
 * Ends a gainCal run of an ext channel (V_TERM/V_SENS/I_OUT/I_ISO), i.e.
 * everything since the last gainCalFill or boot: "interp" interpolates the
 * gain trim of the ranges that were not gain-calibrated in it (linear in
 * log2(gain), nearest neighbour when extrapolating), "skip" keeps them.
 */
void cmd_gainCalFill(void) {
	uint8_t id;
	uint8_t interpolate;
	char *end;

	CLI_CHECK_ARG_CNT(2);
	id = strtoul(arg_locs[1], &end, 10);
	if (id >= CAL_CH_COUNT || calibration_ext_index((calibration_channel_t) id) < 0) {
		printf("Invalid channel (no ext ranges)\r\n");
		return;
	}
	if (strcmp(arg_locs[2], "interp") == 0) {
		interpolate = 1;
	} else if (strcmp(arg_locs[2], "skip") == 0) {
		interpolate = 0;
	} else {
		printf("Usage: %s\r\n", cmd_arg_str[cmd_index]);
		return;
	}
	printf("%s: %u range(s) calibrated in this run, %s the others.\r\n",
			calibration_channel_name((calibration_channel_t) id),
			(unsigned) __builtin_popcount(calibration_gain_ranges_done((calibration_channel_t) id)),
			interpolate ? "interpolating" : "keeping");
	calibration_gain_fill((calibration_channel_t) id, interpolate);
}

/**
 * Sets the hardware serial number and immediately persists it to the
 * EEPROM. This is factory/provisioning data - only call it deliberately.
 */
void cmd_setSerial(void) {
	CLI_CHECK_ARG_CNT(1);
	char *end;
	config_store.hardware_data.serial_number = strtoul(arg_locs[1], &end, 10);
	if (config_store_storeHW() == 0)
		printf("EEPROM: serial number saved\r\n");
	else
		printf("EEPROM: save failed\r\n");
}

void cmd_turnOff(void) {
	statemachine_switchtoIdle(); // converters off before the power cut
	gpio_power_off();
}

void cmd_printGPIO(void) {
	printf("Input Pins: \n");
	printf("Button Out:         %d\r\n", HAL_GPIO_ReadPin(BUTTON_OUT_GPIO_Port, BUTTON_OUT_Pin));
	printf("Button OK:          %d\r\n", HAL_GPIO_ReadPin(BUTTON_OK_GPIO_Port, BUTTON_OK_Pin));
	printf("Button ESC:         %d\r\n", HAL_GPIO_ReadPin(BUTTON_ESC_GPIO_Port, BUTTON_ESC_Pin));

	printf("I2C Alert:          %d\r\n", HAL_GPIO_ReadPin(I2C_ALERT_GPIO_Port, I2C_ALERT_Pin));
	printf("ADC_DRDY:           %d\r\n", HAL_GPIO_ReadPin(ADC_DRDY_N_GPIO_Port, ADC_DRDY_N_Pin));
	printf("UI Present:         %d\r\n", HAL_GPIO_ReadPin(UI_PRESENT_GPIO_Port, UI_PRESENT_Pin));
	printf("OVP Pin Latch:      %d\r\n", HAL_GPIO_ReadPin(OVP_N_GPIO_Port, OVP_N_Pin));
	printf("OCP Pin Latch:      %d\r\n", HAL_GPIO_ReadPin(OCP_N_GPIO_Port, OCP_N_Pin));

	printf("HW Revision: 	    %d\r\n", aux_io_ctrl_readHW_Revision());

	printf("Encoder State:      %d\r\n", tim_encoder_read());
	printf("\n");

	printf("Output Pins: \n");
	printf("DISPLAY_WR:         %d\r\n", HAL_GPIO_ReadPin(DISPLAY_WR_GPIO_Port, DISPLAY_WR_Pin));
	printf("CONV_CTRL_EN:       %d\r\n", HAL_GPIO_ReadPin(CONV_CTRL_EN_GPIO_Port, CONV_CTRL_EN_Pin));
	printf("ON_REQ:             %d\r\n", HAL_GPIO_ReadPin(ON_REQ_GPIO_Port, ON_REQ_Pin));
	printf("OUT_SEL_ISO:        %d\r\n", HAL_GPIO_ReadPin(OUT_SEL_ISO_GPIO_Port, OUT_SEL_ISO_Pin));
	printf("BMS_CTRL_WAKEUP:    %d\r\n", HAL_GPIO_ReadPin(BMS_CTRL_WAKEUP_GPIO_Port, BMS_CTRL_WAKEUP_Pin));
	printf("SHUNT_EN:           %d\r\n", HAL_GPIO_ReadPin(SHUNT_EN_GPIO_Port, SHUNT_EN_Pin));
	printf("OUT_SEL_HV:         %d\r\n", HAL_GPIO_ReadPin(OUT_SEL_HV_GPIO_Port, OUT_SEL_HV_Pin));
	printf("OVP_RESET:          %d\r\n", HAL_GPIO_ReadPin(OVP_RESET_GPIO_Port, OVP_RESET_Pin));
	printf("DISCHARGE:          %d\r\n", HAL_GPIO_ReadPin(DISCHARGE_N_GPIO_Port, DISCHARGE_N_Pin));
	printf("HV_CTRL_EN:         %d\r\n", HAL_GPIO_ReadPin(HV_CTRL_EN_GPIO_Port, HV_CTRL_EN_Pin));
	printf("SHUNT_ISO_EN:       %d\r\n", HAL_GPIO_ReadPin(SHUNT_ISO_EN_GPIO_Port, SHUNT_ISO_EN_Pin));
	printf("ADC_SYNC_RESET:     %d\r\n", HAL_GPIO_ReadPin(ADC_SYNC_RESET_N_GPIO_Port, ADC_SYNC_RESET_N_Pin));
}

void cmd_setGPIO(void) {
	CLI_DEBUG_ONLY();
	uint8_t pin, value;
	CLI_CHECK_ARG_CNT(2);

	char *end;
	pin = strtol(arg_locs[1], &end, 10);
	value = strtol(arg_locs[2], &end, 10);

	aux_io_ctrl_manual_set_io(pin, value);
}

void cmd_setDAC(void) {
	CLI_DEBUG_ONLY();
	uint16_t value;
	CLI_CHECK_ARG_CNT(1);

	char *end;
	//pin = strtoul(arg_locs[1], &end, 10);
	value = strtoul(arg_locs[1], &end, 10);
	//if (pin == 0)
		//dac_setValueRef(value);
	//else
		dac_setValue1ARef(value);
}

void cmd_setRef(void){
		CLI_CHECK_ARG_CNT(1);

		char *end;
		uint16_t counts = strtoul(arg_locs[1], &end, 10);
		statemachine_set_setpoint(counts);
		printf("Set reference to: %u counts\r\n", counts);
}


void cmd_printBMS(void){
	  BQ76905_readAllValues(&bms);
	  printf("SafetyRegisters.safetyAlertA         = 0x%02X\r\n", bms.SafetyRegisters.safetyAlertA);
	  printf("SafetyRegisters.safetyStatusA        = 0x%02X\r\n", bms.SafetyRegisters.safetyStatusA);
	  printf("SafetyRegisters.safetyAlertB         = 0x%02X\r\n", bms.SafetyRegisters.safetyAlertB);
	  printf("SafetyRegisters.safetyStatusB        = 0x%02X\r\n", bms.SafetyRegisters.safetyStatusB);
	  printf("\n");
	  printf("CellVoltageRegisters.BatteryStatus   = 0x%04X\r\n", bms.CellVoltageRegisters.BatteryStatus);
	  for (int i = 0; i < 5; ++i) {
	  	printf("CellVoltageRegisters.CellVoltages[%d] = %u mV\r\n", i, bms.CellVoltageRegisters.CellVoltages[i]);
	  }
	  printf("\n");
	  printf("VoltageRegisters.Reg18Voltage        = %u\r\n",    bms.VoltageRegisters.Reg18Voltage);
	  printf("VoltageRegisters.VssVoltage          = %u\r\n",    bms.VoltageRegisters.VssVoltage);
	  printf("VoltageRegisters.StackVoltage        = %u mV\r\n", bms.VoltageRegisters.StackVoltage);
	  printf("VoltageRegisters.IntTemp             = %d °C\r\n", (int16_t) bms.VoltageRegisters.IntTemp);
	  printf("VoltageRegisters.TSTemp              = %d °C (raw %u)\r\n", BQ76905_ts_degC(&bms), bms.VoltageRegisters.TSTemp);
	  printf("\n");
	  printf("CurrentRegisters.RawCurrent          = 0x%04X%04X\r\n",  (uint16_t)(bms.CurrentRegisters.RawCurrent>>16),(uint16_t)(bms.CurrentRegisters.RawCurrent));
	  printf("CurrentRegisters.CC2Current          = %d mA\r\n",       bms.CurrentRegisters.CC2Current);
	  printf("CurrentRegisters.CC1Current          = %d mA\r\n",       bms.CurrentRegisters.CC1Current);
	  // newlib-nano printf has no %lld; mAs fits in 32 bit.
	  printf("Passed Charge                        = %ld mAs\r\n",    (long) (bms.Accumulator.accumulatedCharge / 4));
	  printf("Passed Charge                        = %d.%03d Ah\r\n",  ((((int) (bms.Accumulator.accumulatedCharge & 0xFFFFFFFF))>=0?1:-1) * abs((int) (bms.Accumulator.accumulatedCharge & 0xFFFFFFFF) / 4) / 3600000), (abs((int) (bms.Accumulator.accumulatedCharge & 0xFFFFFFFF) / 4) / 3600 % 1000));
	  printf("Passed Time                          = %lu s\r\n",       bms.Accumulator.passedTime/4);
	  printf("Passed Time                          = %u h %u min %u s\r\n", (unsigned int)((bms.Accumulator.passedTime/4)/3600), (unsigned int)(((bms.Accumulator.passedTime/4)/60)%60), (unsigned int)((bms.Accumulator.passedTime/4)%60));
	  printf("\n");
	  printf("SystemCtrl.AlarmStatus               = 0x%04X\r\n", bms.SystemCtrl.AlarmStatus);
	  printf("SystemCtrl.AlarmRawStatus            = 0x%04X\r\n", bms.SystemCtrl.AlarmRawStatus);
	  printf("SystemCtrl.AlarmEnable               = 0x%04X\r\n", bms.SystemCtrl.AlarmEnable);
	  printf("SystemCtrl.FETCtrl                   = 0x%04X\r\n", bms.SystemCtrl.FETCtrl);
	  printf("SystemCtrl.RegoutCtrl                = 0x%04X\r\n", bms.SystemCtrl.RegoutCtrl);
	  printf("SystemCtrl.DSGFetPWM                 = 0x%04X\r\n", bms.SystemCtrl.DSGFetPWM);
	  printf("SystemCtrl.CHGFetPWM                 = 0x%04X\r\n", bms.SystemCtrl.CHGFetPWM);
}


void cmd_printADC() {
	uint16_t loopcount = 1;
	CLI_CHECK_ARG_CNT_MAX(1);
	if (number_of_args == 1) {
		char *end;
		loopcount = strtol(arg_locs[1], &end, 10);
	}
	for(int i=0; i<loopcount; i++)	{
		adc_convert_data();
		printf("Triggered ADC Measurements: \r\n");
		printf(" 	 v_in    (ADC3_IN3 ) : %u \t: %ld mV\r\n", adc_data.raw.v_in   , adc_data.converted.v_in  );
		printf(" 	 v_out   (ADC4_IN2 ) : %u \t: %ld mV\r\n", adc_data.raw.v_out  , adc_data.converted.v_out );
		printf(" 	 v_term  (ADC2_IN2 ) : %u \t: %ld mV\r\n", adc_data.raw.v_term , adc_data.converted.v_term);
		printf(" 	 v_hv    (ADC4_IN5 ) : %u \t: %ld mV\r\n", adc_data.raw.v_hv   , adc_data.converted.v_hv  );
		printf(" 	 i_bat   (ADC5_IN1 ) : %u \t: %d mA\r\n",  adc_data.raw.i_bat  , adc_data.converted.i_bat );
		printf(" 	 i_out   (ADC1_IN1)  : %u \t: %d mA\r\n",  adc_data.raw.i_out  , adc_data.converted.i_out );
		printf(" 	 i_iso   (ADC5_IN2)  : %u \t: %d uA\r\n",  adc_data.raw.i_iso  , adc_data.converted.i_iso );

		printf("ADC Measurements:\n");
		printf(" 		v_3v3          (ADC5_IN6 ) : %u \t: %u mV\r\n", adc_data.raw.v_3v3        , adc_data.converted.v_3v3       );
		printf(" 		temp_sec       (ADC5_IN7 ) : %u \t: %i °C\r\n", adc_data.raw.temp_sec     , adc_data.converted.temp_sec    );
		printf(" 		v_3v3a         (ADC5_IN8 ) : %u \t: %u mV\r\n", adc_data.raw.v_3v3a       , adc_data.converted.v_3v3a      );
		printf(" 		temp_inductor  (ADC5_IN9 ) : %u \t: %i °C\r\n", adc_data.raw.temp_trafo   , adc_data.converted.temp_trafo  );
		printf(" 		temp_current   (ADC5_IN12) : %u \t: %i °C\r\n", adc_data.raw.temp_current , adc_data.converted.temp_current);
		printf(" 		temp_prim      (ADC5_IN13) : %u \t: %i °C\r\n", adc_data.raw.temp_prim    , adc_data.converted.temp_prim   );
		printf(" 		v_15v          (ADC5_IN14) : %u \t: %u mV\r\n", adc_data.raw.v_15v        , adc_data.converted.v_15v       );
		printf(" 		v_vcc          (ADC5_IN15) : %u \t: %u mV\r\n", adc_data.raw.v_vcc        , adc_data.converted.v_vcc       );
		printf(" 		v_5v           (ADC5_IN16) : %u \t: %u mV\r\n", adc_data.raw.v_5v         , adc_data.converted.v_5v        );
		printf(" 		int_temp       (ADC5     ) : %u \t: %i °C\r\n", adc_data.raw.int_temp     , adc_data.converted.int_temp    );
		printf(" 		v_bat          (ADC5     ) : %u \t: %u mV\r\n", adc_data.raw.v_bat        , adc_data.converted.v_bat       );
		printf(" 		v_ref_int      (ADC5     ) : %u \t: %u mV\r\n", adc_data.raw.v_ref_int    , adc_data.converted.v_ref_int   );

		printf("  Ext V_Term : %li : %li mV\r\n", adc_data.ext_adc_data[0], adc_data.converted.v_term_ext_mv_filt);
		printf("  Ext I_Out  : %li : %li mA\r\n", adc_data.ext_adc_data[1], adc_data.converted.i_out_ext_mA_filt );
		printf("  Ext V_Sns  : %li : %li uV\r\n", adc_data.ext_adc_data[2], adc_data.converted.v_sens_ext_uv_filt);
		printf("  Ext I_Iso  : %li : %li uA\r\n", adc_data.ext_adc_data[3], adc_data.converted.i_iso_ext_uA_filt );
		printf("  Ext CRC err: %lu\r\n", (unsigned long) ext_adc.crc_errors);
		for (uint8_t c = 0; c < EXT_RANGE_CH_COUNT; c++) {
			printf("  Ext range %-6s: %s %s%s\r\n", EXT_CH_NAMES[c],
					ext_range_label(c, ext_range_active(c)),
					ext_range_is_auto(c) ? "AUTO" : "fixed",
					ext_range_overrange(c) ? " OVERRANGE" : "");
		}

		uint8_t region;
		uint32_t changes;
		float ratio;
		ctrl_main_vout_diag(&region, &changes, &ratio);
		printf("  Vout region: %u (0 buck, 1 4sw, 2 boost), changes: %lu, ratio: ",
				region, (unsigned long) changes);
		cli_printFloat(ratio);
		printf("\r\n");
	}
}

void cmd_setDuty(void){
	CLI_DEBUG_ONLY();
	uint8_t  channel;
	float value;
	float hv_max = hv_duty_ceiling(config_store.hardware_data.serial_number);
	CLI_CHECK_ARG_CNT(2);

	char *end;
	channel = strtoul(arg_locs[1], &end, 10);
	value = strtof(arg_locs[2], &end);
	switch(channel){
	case 0: hrtim_set_duty(HRTIM_CHANNEL_PRIM, value);
	return;
	case 1: hrtim_set_duty(HRTIM_CHANNEL_SEK, value);
	return;
	case 2: hrtim_set_duty(HRTIM_CHANNEL_HV, value > hv_max ? hv_max : value);
	return;
	}
}

void cmd_PWM_en(void){
	CLI_DEBUG_ONLY();
	uint8_t  channel;
	uint16_t value;
	uint8_t hrtim_channel;
	CLI_CHECK_ARG_CNT(2);

	char *end;
	channel = strtoul(arg_locs[1], &end, 10);
	value = strtoul(arg_locs[2], &end, 10);

	// Use the same [channel] numbering as setDuty (0=PRIM, 1=SEK, 2=HV)
	// instead of passing the raw argument straight through to
	// hrtim_enable()/hrtim_disable(), whose HRTIM_CHANNEL_* values don't
	// match this numbering (e.g. raw channel 1 used to hit HRTIM_CHANNEL_PRIM
	// instead of the SEK channel a caller following setDuty's convention
	// would expect).
	//
	// Channel 3 = all channels at once. This exists because before the
	// numbering was normalised, HRTIM_CHANNEL_ALL happened to equal 0 and the
	// raw argument was passed straight through, so "enPWM 0 0" disabled every
	// channel - an all-PWM-off that is worth keeping reachable on the bench.
	// Without this case it would silently have become a PRIM-only stop.
	// Enable has no all-channels form (hrtim_enable() intentionally has no
	// ALL case: bringing every converter up at once is never wanted), so 3 is
	// accepted for disable only.
	switch (channel) {
	case 0: hrtim_channel = HRTIM_CHANNEL_PRIM; break;
	case 1: hrtim_channel = HRTIM_CHANNEL_SEK; break;
	case 2: hrtim_channel = HRTIM_CHANNEL_HV; break;
	case 3: hrtim_channel = HRTIM_CHANNEL_ALL; break;
	default:
		printf("Invalid channel\r\n");
		return;
	}

	if (value == 1) {
		if (hrtim_channel == HRTIM_CHANNEL_ALL) {
			printf("Channel 3 (all) is disable-only\r\n");
			return;
		}
		hrtim_enable(hrtim_channel);
	} else {
		hrtim_disable(hrtim_channel);
	}
}

void cmd_test_i2c(void){
	uint64_t fw_version;
	printf("Read BMS HW Version: 0x%04X\r\n", BQ76905_GetHWVersion(&bms));
	BQ76905_GetFWVersion(&bms, (uint8_t*)&fw_version);
	printf("Read BMS FW Version: 0x%08lx%08lx\r\n", (uint32_t) fw_version&0xFFFFFFFF, (uint32_t) (fw_version>>32));
	printf("Read BMS Device Number: 0x%04X\r\n", BQ76905_GetDeviceNumber(&bms));
}

void cmd_setLED(void){
    uint8_t led_current;
	uint8_t led_currents[3];
    CLI_CHECK_ARG_CNT_RANGE(1, 3);

	if (number_of_args == 3) {
		char *end;
		for (uint8_t i = 0; i < 3; i++){
			led_currents[i] = strtoul(arg_locs[i+1], &end, 10)/2;
			if (led_currents[i] > 150) {
				led_currents[i] = 150;
				printf("LED current limited to 30mA\r\n");
			}
		}
	}
	else{
		char *end;
		led_current = strtoul(arg_locs[1], &end, 10)/2;
		if (led_current > 150) {
			led_current = 150;
			printf("LED current limited to 20mA\r\n");
		}
		led_currents[0] = led_current;
		led_currents[1] = led_current/2;
		led_currents[2] = led_current/2;
	}
	lp581x_setAnalogDimming(&hled, led_currents);
	//lp581x_setAnalogDimmingChannel(&hled, 0, led_currents[0]);
	//lp581x_setAnalogDimmingChannel(&hled, 1, led_currents[1]);
	//lp581x_setAnalogDimmingChannel(&hled, 2, led_currents[2]);
}

void cmd_setBacklight(void){
    uint16_t led_current;
	uint8_t led_currents[4];
	CLI_CHECK_ARG_CNT(1);

	char *end;
	led_current = strtoul(arg_locs[1], &end, 10);
	if (led_current > 400) {
		led_current = 400;
		printf("LED current limited to 40mA\r\n");
	}
	for (uint8_t i = 0; i < 4; i++){
		led_currents[i] = (uint8_t) (led_current/2);
	}
	lp581x_setAnalogDimming(&hbacklight, led_currents);
	//lp581x_setAnalogDimmingChannel(&hbacklight, 0, (uint8_t) led_current/2);
	//lp581x_setAnalogDimmingChannel(&hbacklight, 1, (uint8_t) led_current/2);
	//lp581x_setAnalogDimmingChannel(&hbacklight, 2, (uint8_t) led_current/2);
	//lp581x_setAnalogDimmingChannel(&hbacklight, 3, (uint8_t) led_current/2);
}

void cmd_readLux(void){

	printf("Read Optical Sensor: %lu cLux\r\n", ui_ctrl_readBrightness());
}

void cmd_printFlashID(void){
	uint8_t id[4];
	w25n01gv_status_t status = W25N01GV_OK;
	status = w25n01gv_read_id(&flash, id);
	if (status == W25N01GV_OK){
		printf("Flash Manufacturer ID:        0x%02X\r\n", id[0]);
		printf("Flash Device ID:              0x%02X%02X\r\n", id[1], id[2]);
	}
	else{
		printf("Error: Unable to read flash JEDEC ID. \r\n");
		return;
	}
}

void cmd_readFlash(void){
	uint32_t address;
	uint16_t page_addr;
	uint16_t column_addr;
	uint16_t size;
	uint16_t remaining, offset, chunk;
	w25n01gv_status_t status = W25N01GV_OK;
	CLI_CHECK_ARG_CNT(2);

	char *end;
	address = strtoul(arg_locs[1], &end, 10);
	size = strtoul(arg_locs[2], &end, 10);

	page_addr = W25N01GV_ADDR_TO_PAGE_ADDR(address);
	column_addr = W25N01GV_ADDR_TO_COLUMN_ADDR(address);
	if (size > 8192) {
		size = 8192;
	}
	printf("Page address:   0x%04X\r\nColumn address: 0x%04X\r\nSize:           %d Bytes\r\n", page_addr, column_addr, size);

	// Read/print in CLI_FLASH_BUF_SIZE chunks instead of on the (up to 8192
	// byte) stack. `i` is the absolute byte offset (offset + j), so the
	// line-break modulo logic below sees the exact same sequence of indices
	// as the old single-shot version - it is unaffected by where the chunk
	// boundaries happen to fall.
	for (remaining = size, offset = 0; remaining > 0; offset += chunk, remaining -= chunk) {
		chunk = (remaining > CLI_FLASH_BUF_SIZE) ? CLI_FLASH_BUF_SIZE : remaining;
		status = w25n01gv_read(&flash, cli_flash_buf, address + offset, chunk);
		if (status != W25N01GV_OK) break;
		for (uint16_t j = 0; j < chunk; j++) {
			uint16_t i = offset + j;
#if CLI_FLASH_READ_SHOW_ASCII == 1
			if ((i % CLI_FLASH_READ_ASCII_LINEWIDTH == 0) && (i > 0)) {
				printf("\r\n");
			}
			printf("%c", cli_flash_buf[j]);
#else
			if ((i % 16 == 0) && (i > 0)) {
				printf("\r\n");
			}
			printf("0x%02X ", cli_flash_buf[j]);
#endif // CLI_FLASH_READ_SHOW_ASCII
		}
	}
	if (status == W25N01GV_OK) printf("\r\n");
	return;
}

void cmd_eraseFlash(void){
	uint8_t full_erase = 0;
	uint32_t address;
	uint16_t page_addr;
	uint16_t nof_blocks;
	w25n01gv_status_t status = W25N01GV_OK;
	CLI_CHECK_ARG_CNT_RANGE(1, 2);

	char *end;
	address = strtoul(arg_locs[1], &end, 10);
	full_erase = strcmp(arg_locs[1], "Full") == 0;
	if (full_erase == 1){
		nof_blocks = W25N01GV_NOF_BLOCKS;
	}
	else {
		if (number_of_args == 1) {
			nof_blocks = 1;
		}
		else {
			nof_blocks = strtoul(arg_locs[2], &end, 10);
			if (nof_blocks > W25N01GV_NOF_BLOCKS) {
				nof_blocks = W25N01GV_NOF_BLOCKS;
			}
		}
	}
	page_addr = W25N01GV_ADDR_TO_PAGE_ADDR(address);
	printf("Flash erase, starting address: 0x%04X\r\n", page_addr);
	printf("Flash erase, number of blocks: %u\r\n", nof_blocks);

	status = w25n01gv_erase(&flash, address, address + nof_blocks * W25N01GV_PAGE_SIZE * W25N01GV_PAGES_PER_BLOCK-1);
	if (status != W25N01GV_OK) {
		printf("Flash erase failed, error code: %d", status);
	}
	return;
}


void cmd_changeState(void){
	long newstate;
	CLI_CHECK_ARG_CNT(1);

	char *end;
	// Range-check before narrowing, not after: truncating into a uint8_t
	// first would fold e.g. 256 back onto 0 (IDLE) and silently accept it.
	newstate = strtol(arg_locs[1], &end, 10);
	if (newstate < 0 || newstate >= STATEMACHINE_MODE_RESERVED) {
		printf("Invalid state\r\n");
		return;
	}
	statemachine_switchtoIdle(); // stop the running mode first
	if (newstate != STATEMACHINE_IDLE)
		statemachine_switchfromIdle((statemachine_modes_t) newstate);
}

#ifdef CHARGE_DEBUG
/* Bench test aid for the multi-phase CHARGE start (charge_seq.h): with
 * single-step mode on, CHARGE holds after the open-loop precharge (relay
 * still open) instead of continuing on its own, so step 1 (precharge) can be
 * checked on the bench before chargeNext releases step 2 (close the relay,
 * ramp the current). Persists across CHARGE (re-)starts until turned off. */
void cmd_chargeStep(void) {
	CLI_CHECK_ARG_CNT(1);
	char *end;
	long enable = strtol(arg_locs[1], &end, 10);
	if (enable != 0 && enable != 1) {
		printf("Invalid value\r\n");
		return;
	}
	statemachine_charge_test_set_manual((uint8_t) enable);
}

void cmd_chargeNext(void) {
	CLI_CHECK_ARG_CNT(0);
	statemachine_charge_test_advance();
}
#endif /* CHARGE_DEBUG */

void cmd_setCtrlGain(void) {
	float P, I;
	uint8_t id;
	CLI_CHECK_ARG_CNT(3);
	char *end;
	id = strtol(arg_locs[1], &end, 10);
	P = strtof(arg_locs[2], &end);
	I = strtof(arg_locs[3], &end);
	if (id < CTRL_PID_TABLE_LEN) {
		ctrl_pid_table[id].ctrl->P_gain = P;
		ctrl_pid_table[id].ctrl->I_gain = I / ctrl_pid_table[id].rate_hz;
	} else {
		printf("Invalid ID\r\n");
	}
}

/**
 * Sets the RESISTANCE_1A mode's pulsed I_1A_REF DAC level (raw 12-bit
 * code) for bench calibration. Only updates the live value - run
 * saveEEPROM afterward to persist it, same as setPI.
 */
void cmd_set1ARef(void) {
	CLI_CHECK_ARG_CNT(1);
	char *end;
	config_store.calibration.i_1a_ref_dac_value = strtoul(arg_locs[1], &end, 10);
	config_store_store();
}

void cmd_printRTC(void){
	RTC_DateTypeDef date = {0};
	RTC_TimeTypeDef time = {0};
	HAL_RTC_GetTime(&hrtc, &time, RTC_FORMAT_BIN);
	HAL_RTC_GetDate(&hrtc, &date, RTC_FORMAT_BIN);
	char weekday[4];
	switch(date.WeekDay) {
	case RTC_WEEKDAY_MONDAY:
		strcpy(weekday, "Mon");
		break;
	case RTC_WEEKDAY_TUESDAY:
		strcpy(weekday, "Tue");
		break;
	case RTC_WEEKDAY_WEDNESDAY:
		strcpy(weekday, "Wed");
		break;
	case RTC_WEEKDAY_THURSDAY:
		strcpy(weekday, "Thu");
		break;
	case RTC_WEEKDAY_FRIDAY:
		strcpy(weekday, "Fri");
		break;
	case RTC_WEEKDAY_SATURDAY:
		strcpy(weekday, "Sat");
		break;
	case RTC_WEEKDAY_SUNDAY:
		strcpy(weekday, "Sun");
		break;
	default:
		strcpy(weekday, "_?_");
		break;
	}
	printf("20%02d-%02d-%02d %02d:%02d.%02d %s\r\n", date.Year, date.Month, date.Date, time.Hours, time.Minutes, time.Seconds, weekday);
	return;
}

void cmd_setRTC(void){
	RTC_DateTypeDef date = {0};
	RTC_TimeTypeDef time = {0};
	HAL_StatusTypeDef status = HAL_OK;
	CLI_CHECK_ARG_CNT_RANGE(6, 7);
	char *end;
	date.Year = (strtoul(arg_locs[1], &end, 10) % 100);
	date.Month = strtoul(arg_locs[2], &end, 10);
	date.Date = strtoul(arg_locs[3], &end, 10);
	time.Hours = strtoul(arg_locs[4], &end, 10);
	time.Minutes = strtoul(arg_locs[5], &end, 10);
	time.Seconds = strtoul(arg_locs[6], &end, 10);
	if (!IS_RTC_MONTH(date.Month) || !IS_RTC_DATE(date.Date) || !IS_RTC_HOUR24(time.Hours) || !IS_RTC_MINUTES(time.Minutes) || !IS_RTC_SECONDS(time.Seconds)) {
		printf("Error, date or time out of range: \r\n");
		printf("20%02d-%02d-%02d %02d:%02d.%02d\r\n", date.Year, date.Month, date.Date, time.Hours, time.Minutes, time.Seconds);
		return;
	}
	if (number_of_args >= 7) {
		if      (strcmp(arg_locs[7], "Mon") == 0 || strcmp(arg_locs[7], "Monday")    == 0) {
			date.WeekDay = RTC_WEEKDAY_MONDAY;
		}
		else if (strcmp(arg_locs[7], "Tue") == 0 || strcmp(arg_locs[7], "Tuesday")   == 0) {
			date.WeekDay = RTC_WEEKDAY_TUESDAY;
		}
		else if (strcmp(arg_locs[7], "Wed") == 0 || strcmp(arg_locs[7], "Wednesday") == 0) {
			date.WeekDay = RTC_WEEKDAY_WEDNESDAY;
		}
		else if (strcmp(arg_locs[7], "Thu") == 0 || strcmp(arg_locs[7], "Thursday")  == 0) {
			date.WeekDay = RTC_WEEKDAY_THURSDAY;
		}
		else if (strcmp(arg_locs[7], "Fri") == 0 || strcmp(arg_locs[7], "Friday")    == 0) {
			date.WeekDay = RTC_WEEKDAY_FRIDAY;
		}
		else if (strcmp(arg_locs[7], "Sat") == 0 || strcmp(arg_locs[7], "Saturday")  == 0) {
			date.WeekDay = RTC_WEEKDAY_SATURDAY;
		}
		else if (strcmp(arg_locs[7], "Sun") == 0 || strcmp(arg_locs[7], "Sunday")    == 0) {
			date.WeekDay = RTC_WEEKDAY_SUNDAY;
		}
		else {
			printf("Error, unable to parse day of week: %s\r\n", arg_locs[7]);
			return;
		}
	}
	status = HAL_RTC_SetDate(&hrtc, &date, RTC_FORMAT_BIN);
	if (status == HAL_OK) {
		status = HAL_RTC_SetTime(&hrtc, &time, RTC_FORMAT_BIN);
	}
	else {
		printf("Setting date failed. \r\n");
	}
	if (status != HAL_OK) {
		printf("Setting time failed. \r\n");
	}
	return;
}

void cmd_testLCD(void){
	LCD_Test();
	return;
}

/**
 * Enters keyboard-control mode: drives the on-device menu/encoder/buttons
 * from the serial terminal instead of the physical hardware, for developing
 * and testing the UI without the encoder/buttons/display board attached.
 */
void cmd_control(void) {
	cli_control_active = 1;
	cli_control_esc_state = 0;
	input_set_source(INPUT_SOURCE_CLI);
	cli_printf(
			"\r\nKeyboard control mode.\r\n"
			"  Arrows = encoder   Enter = OK   Esc = ESC   Space = OUT (toggle)   q = quit\r\n");
}

/**
 * (Re)provisions the menu icon store on the QSPI flash from the compiled-in
 * seed artwork (icon_seed_data.c). Erases and rewrites the whole store.
 */
void cmd_flashIcons(void) {
	if (icon_store_flash_seed() == 0) {
		printf("Icon store flashed OK.\r\n");
	} else {
		printf("Icon store flash FAILED.\r\n");
	}
}

/** Prints the error log or deletes it. */
void cmd_errLog(void) {
	char line1[64], line2[64];

	CLI_CHECK_ARG_CNT_MAX(1);
	if (number_of_args == 1) {
		if (strcmp(arg_locs[1], "clear") != 0)
			printf("errLog [clear]\r\n");
		else
			printf("Error log %s\r\n", error_log_clear() == 0 ? "deleted" : "NOT deleted");
		return;
	}
	uint8_t n = error_log_count();
	printf("%u entries\r\n", n);
	for (uint8_t i = 0; i < n; i++)
		if (error_log_format(i, line1, line2, sizeof(line1)))
			printf("%3u  %s | %s\r\n", i, line1, line2);
}

/**
 * Bench check for the watchdog: spins without kicking it, so the board must
 * reset within WATCHDOG_TIMEOUT_MS and the next boot reports a watchdog reset.
 * The control ISR keeps running meanwhile, same as in a real main-loop hang.
 * With an argument: stops the control ISR instead, resets once a mode runs.
 */
void cmd_wdtTest(void) {
	CLI_DEBUG_ONLY();
	if (number_of_args == 1) {
		HAL_NVIC_DisableIRQ(DMA1_Channel2_IRQn); // ADC1
		printf("Control ISR stopped, expecting a reset ~%u ms after a mode starts\r\n", (unsigned) WATCHDOG_TIMEOUT_MS);
		return;
	}
	printf("Hanging main loop, expecting a watchdog reset in ~%u ms ...\r\n", (unsigned) WATCHDOG_TIMEOUT_MS);
	// Let the message drain before we stop servicing anything.
	HAL_Delay(50);
	while (1) {
	}
}

#ifdef EMI_DEBUG
/** Prints the EMC monitor summary (value, min/max, state, excursions per channel). */
void cmd_emcReport(void) {
	emc_monitor_report();
}
#endif

/**
 * Debug dump of the protection module's current classification: worst level,
 * the warning/error source masks decoded by name, and the raw inputs
 * (4 temps + OVP/OCP pin states) that fed them.
 */
void cmd_printProtection(void) {
	static const protection_source_t all_sources[] = {
		PROTECTION_SRC_TEMP_SEC, PROTECTION_SRC_TEMP_TRAFO,
		PROTECTION_SRC_TEMP_CURRENT, PROTECTION_SRC_TEMP_PRIM,
		PROTECTION_SRC_OVP, PROTECTION_SRC_OCP,
		PROTECTION_SRC_LIMIT_V, PROTECTION_SRC_LIMIT_I,
		PROTECTION_SRC_BMS_STALE
	};
	uint16_t warning_mask = protection_get_warning_mask();
	uint16_t error_mask = protection_get_error_mask();

	printf("Worst level:        %d (0=OK, 1=WARNING, 2=ERROR)\r\n", protection_get_worst_level());

	printf("Warnings: ");
	for (uint8_t i = 0; i < sizeof(all_sources) / sizeof(all_sources[0]); i++) {
		if (warning_mask & all_sources[i]) {
			printf("%s ", protection_source_name(all_sources[i]));
		}
	}
	printf("\r\n");

	printf("Errors:   ");
	for (uint8_t i = 0; i < sizeof(all_sources) / sizeof(all_sources[0]); i++) {
		if (error_mask & all_sources[i]) {
			printf("%s ", protection_source_name(all_sources[i]));
		}
	}
	printf("\r\n");

	printf("temp_sec:            %d\r\n", adc_data.converted.temp_sec);
	printf("temp_trafo:          %d\r\n", adc_data.converted.temp_trafo);
	printf("temp_current:        %d\r\n", adc_data.converted.temp_current);
	printf("temp_prim:           %d\r\n", adc_data.converted.temp_prim);
	printf("OVP Pin Latch:       %d\r\n", HAL_GPIO_ReadPin(OVP_N_GPIO_Port, OVP_N_Pin));
	printf("OCP Pin Latch:       %d\r\n", HAL_GPIO_ReadPin(OCP_N_GPIO_Port, OCP_N_Pin));
}

#endif

