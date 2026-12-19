/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.h
  * @brief          : Header for main.c file.
  *                   This file contains the common defines of the application.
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

/* Define to prevent recursive inclusion -------------------------------------*/
#ifndef __MAIN_H
#define __MAIN_H

#ifdef __cplusplus
extern "C" {
#endif

/* Includes ------------------------------------------------------------------*/
#include "stm32l4xx_hal.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */

/* USER CODE END Includes */

/* Exported types ------------------------------------------------------------*/
/* USER CODE BEGIN ET */

/* USER CODE END ET */

/* Exported constants --------------------------------------------------------*/
/* USER CODE BEGIN EC */

/* USER CODE END EC */

/* Exported macro ------------------------------------------------------------*/
/* USER CODE BEGIN EM */

/* USER CODE END EM */

void HAL_TIM_MspPostInit(TIM_HandleTypeDef *htim);

/* Exported functions prototypes ---------------------------------------------*/
void Error_Handler(void);

/* USER CODE BEGIN EFP */

/* USER CODE END EFP */

/* Private defines -----------------------------------------------------------*/
#define ADC_IR_RX_NN_Pin GPIO_PIN_0
#define ADC_IR_RX_NN_GPIO_Port GPIOA
#define ADC_IR_RX_NP_Pin GPIO_PIN_1
#define ADC_IR_RX_NP_GPIO_Port GPIOA
#define IR_RX_OUT_Pin GPIO_PIN_3
#define IR_RX_OUT_GPIO_Port GPIOA
#define DIM_TIM16_CH1_Pin GPIO_PIN_6
#define DIM_TIM16_CH1_GPIO_Port GPIOA
#define IND_STAT_Pin GPIO_PIN_0
#define IND_STAT_GPIO_Port GPIOB
#define IND_SHOOT_Pin GPIO_PIN_1
#define IND_SHOOT_GPIO_Port GPIOB
#define CNT_INT1_Pin GPIO_PIN_8
#define CNT_INT1_GPIO_Port GPIOA
#define CNT_INT2_Pin GPIO_PIN_9
#define CNT_INT2_GPIO_Port GPIOA
#define TIM2_ETR_OSCIN_Pin GPIO_PIN_15
#define TIM2_ETR_OSCIN_GPIO_Port GPIOA
#define TIM2_CH2_BASE_OUT_Pin GPIO_PIN_3
#define TIM2_CH2_BASE_OUT_GPIO_Port GPIOB
#define LPTIM1_ETR_OSCIN_Pin GPIO_PIN_6
#define LPTIM1_ETR_OSCIN_GPIO_Port GPIOB

/* USER CODE BEGIN Private defines */

/* USER CODE END Private defines */

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H */
