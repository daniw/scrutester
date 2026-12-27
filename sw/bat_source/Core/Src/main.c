/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "adc.h"
#include "dac.h"
#include "dma.h"
#include "hrtim.h"
#include "i2c.h"
#include "quadspi.h"
#include "rtc.h"
#include "spi.h"
#include "tim.h"
#include "usart.h"
#include "gpio.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include "driver_pca9554.h"
#include "aux_io_ctrl.h"
#include "bq76905.h"
#include "bq76905_config.h"
#include "ctrl_main.h"
#include "timer.h"
#include "display.h"
#include "opt3004.h"
#include "lp581x.h"
#include "ui_ctrl.h"
#include "statemachine.h"
#include "cli.h"
#include "config_store.h"
#include <stdio.h>
#include "stdint.h"
#include "lcd.h"
#include "w25n01gv.h"
#include "icon_store.h"
#include "ads131m04.h"
#include "ext_range.h"
#include "stopwatch.h"
#include "protection.h"
#include "splash.h"
#include "watchdog.h"
#include "fault.h"
#include "error.h"
#include "error_log.h"
#include "version.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/

/* USER CODE BEGIN PV */
BQ76905_handle bms;
ADC_MEAS_DATA adc_data;
ADS131M04_handle ext_adc;
w25n01gv_handle flash;
w25n01gv_status_t flash_status = W25N01GV_OK;

/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */
/* main() lives here, not in the generated part: the .ioc has NoMain set,
 * so CubeMX never touches it (and gpio_turnOn() can sit right after
 * MX_GPIO_Init()). */
int main(void)
{

	EVENT_STRUCT e;

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();



  /* Configure the system clock */
  SystemClock_Config();


  /* Initialize all configured peripherals */
  MX_GPIO_Init();

  gpio_turnOn();

  MX_DMA_Init();
  MX_HRTIM1_Init();
  MX_QUADSPI1_Init();
  MX_SPI4_Init();
  MX_ADC1_Init();
  MX_ADC2_Init();
  MX_ADC3_Init();
  MX_ADC4_Init();
  MX_ADC5_Init();
  MX_DAC1_Init();
  MX_SPI3_Init();
  MX_I2C4_Init();
  MX_TIM4_Init();
  MX_TIM16_Init();
  MX_USART2_UART_Init();
  MX_RTC_Init();
  MX_TIM2_Init();
  MX_TIM6_Init();

  dma_irq_priority_override();
  gpio_irq_priority_override();


  LCD_init();
  splash_show();

  event_Init();
  error_Init();

  /*
   * Setup internal timer structure
   */
  timer_init();

  /*
   * DAC test setup
   */
  dac_setValueRef2(2048);
  dac_sqwave_init(DAC_CHANNEL_2, 0); // high value set by dac_sqwave_start()

  /*
   * CLI Setup
   */
  cli_init(&huart2);
  printf("FW %d.%d %s %s\r\n", FW_VERSION_MAJOR, FW_VERSION_MINOR, GIT_HASH, GIT_DATE);
  fault_report_reset();

  /*
   * Init UI control (LEDs)
   */
  ui_ctrl_init();


  /*
   * Load calibration / ID data from EEPROM (or default it, on first
   * boot / missing chip). Must run before adc_init() and
   * ctrl_main_init() so both see the loaded calibration.
   */
  config_store_init();

  /*
   * ADC Init
   */
  adc_init(ext_adc.channelData);
  ADS131M04_init(&ext_adc, &hspi3, SPI_CS_GPIO_Port, SPI_CS_Pin, ADC_SYNC_RESET_N_GPIO_Port, ADC_SYNC_RESET_N_Pin);
  adc_configure_mode(STATEMACHINE_MODE_10A_OUT);
  adc_start();
  /*
   * Wakeup BMS and configure if necessary
   */
  GPIO_SET_BMS_CTRL_WAKEUP(1);
  HAL_Delay(100);
  GPIO_SET_BMS_CTRL_WAKEUP(0);
  BQ76905_init(&bms, BQ76905_I2C_ADDRESS);
  bms.battery_capacity_mAs = config_store.calibration.battery_capacity_mAs;
  if (config_store.soc.valid)
  {
    bms.restore_mAs = config_store.soc.charge_mAs;
    bms.restore_offset_mAs = config_store.soc.offset_mAs;
    bms.restore_pending = 1;
  }


  // HRTIM counters run, outputs stay disabled until a mode starts
  hrtim_start_timer();
  timer_start();

  /*
   * QSPI flash memory init
   */
  flash_status = w25n01gv_init(&flash, &hqspi1, 1000);
  if (flash_status != W25N01GV_OK) {
    printf("Flash initialisation failed!\r\n");
  }
  icon_store_init(); // safe even if flash init failed above -- just reports unavailable
  error_log_init(flash_status == W25N01GV_OK);

  protection_init();
  ctrl_main_init();
  statemachine_init();

  /*
   * Start the watchdog last: it can't be stopped once running, and everything
   * above (splash, flash/BMS init, 100 ms waits) would otherwise need kicks.
   */
  watchdog_init();


  /* Infinite loop */
  while (1)
  {
	  if (ctrl_main_isr_alive())
		  watchdog_kick();

	  cli_loop();
	  error_Work();
	  error_log_work();

	  // Drain the queue: one event per pass let events pile up behind the CLI.
	  while ((e = event_Get()).event != EVENT_VOID) {
		  switch(e.event){
			case EVENT_VOID:
			case EVENT_INIT:
				break;
			case EVENT_IIC_RX:
			case EVENT_IIC_TX:
				if(e.callback != 0)
					e.callback(e.argument);
				break;
			case EVENT_IIC_ERROR:
				if(e.callback != 0)
					e.callback(e.argument);
				break;
			case EVENT_EEPROM_READ:
				break;
			case EVENT_EEPROM_TIMEOUT:
				break;
			case EVENT_SM_STEP:
				statemachine_step();
				break;
			case EVENT_BMS_TIMER:
				BQ76905_readAllValuesAsync(&bms);
				break;
			case EVENT_EVENT:
			default:
				break;

		  }
		  // One step per pass: a step longer than the 20 ms tick re-queues the
		  // next one, and draining it here would never reach the watchdog kick.
		  if (e.event == EVENT_SM_STEP)
			  break;
	  }




  }
}

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Configure the main internal regulator output voltage
  */
  HAL_PWREx_ControlVoltageScaling(PWR_REGULATOR_VOLTAGE_SCALE1_BOOST);

  /** Configure LSE Drive Capability
  */
  HAL_PWR_EnableBkUpAccess();
  __HAL_RCC_LSEDRIVE_CONFIG(RCC_LSEDRIVE_LOW);

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI|RCC_OSCILLATORTYPE_LSE;
  RCC_OscInitStruct.LSEState = RCC_LSE_ON;
  RCC_OscInitStruct.HSIState = RCC_HSI_ON;
  RCC_OscInitStruct.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSI;
  RCC_OscInitStruct.PLL.PLLM = RCC_PLLM_DIV2;
  RCC_OscInitStruct.PLL.PLLN = 40;
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
  RCC_OscInitStruct.PLL.PLLQ = RCC_PLLQ_DIV2;
  RCC_OscInitStruct.PLL.PLLR = RCC_PLLR_DIV2;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV1;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_4) != HAL_OK)
  {
    Error_Handler();
  }
}

/* USER CODE BEGIN 4 */
/**
 * External ADC finished SPI communication
 */
void HAL_SPI_TxRxCpltCallback(SPI_HandleTypeDef *hspi) {
	if (hspi == ext_adc.hspi) {
		ADS131M04_handleSPIComplete(&ext_adc);
		ext_range_on_frame(&ext_adc);
		stopwatch_sample(adc_v_term_ext_mv_now(), HAL_GetTick());
	}
}


/**
 * Interrupt for external ADC
 */
void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin) {
	if (GPIO_Pin == ADC_DRDY_N_Pin) {
		ADS131M04_handleDRDYInterrupt(&ext_adc);
	} else {
		// __NOP();
	}
}
/* USER CODE END 4 */

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
	fault_halt("Error_Handler", (uint32_t) __builtin_return_address(0));
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
