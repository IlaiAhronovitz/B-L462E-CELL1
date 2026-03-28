/**
  ******************************************************************************
  * @file    motion.h
  * @brief   LSM303AGR accelerometer: I2C init, WHO_AM_I check, interrupt config
  ******************************************************************************
  */
#ifndef MOTION_H
#define MOTION_H

#include "stm32l4xx_hal.h"
#include <stdint.h>

/* I2C handle — defined by CubeMX in i2c.c */
extern I2C_HandleTypeDef hi2c1;

/* Pass criteria for Phase 2: WHO_AM_I must return 0x33 */
#define LSM303AGR_WHOAMI_XL_EXPECTED  0x33U

/* INT_ACC is on PC2, EXTI line 2 */
#define MOTION_INT_PIN   GPIO_PIN_2
#define MOTION_INT_PORT  GPIOC

/* LD1 LED on PC6 */
#define LED_PIN   GPIO_PIN_6
#define LED_PORT  GPIOC

/**
  * @brief  Init I2C platform callbacks, verify WHO_AM_I, configure 100 mg
  *         threshold interrupt on INT1. Call after MX_I2C1_Init().
  * @retval 0 = OK, -1 = WHO_AM_I mismatch, -2 = register write failed
  */
int motion_init(void);

/**
  * @brief  Configure PC2 as EXTI2 rising-edge interrupt. Call after motion_init().
  */
void motion_exti_init(void);

/**
  * @brief  Clear the LSM303AGR INT1 latched flag. Call inside EXTI2_IRQHandler
  *         or HAL_GPIO_EXTI_Callback after wakeup, to re-arm the interrupt.
  */
void motion_clear_interrupt(void);

/**
  * @brief  Set to 1 by HAL_GPIO_EXTI_Callback when PC2 fires.
  *         Cleared by alarm application after handling.
  */
extern volatile uint8_t motion_detected_flag;

#endif /* MOTION_H */
