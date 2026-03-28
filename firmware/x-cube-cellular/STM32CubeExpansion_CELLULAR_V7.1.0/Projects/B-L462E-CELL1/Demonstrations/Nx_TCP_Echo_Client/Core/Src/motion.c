/**
  ******************************************************************************
  * @file    motion.c
  * @brief   LSM303AGR accelerometer driver integration
  *
  * Phase 2: WHO_AM_I verification
  * Phase 5: Motion interrupt on PC2 (EXTI2)
  ******************************************************************************
  */

#include "motion.h"
#include "lsm303agr_reg.h"
#include <stdio.h>

#define LOG(fmt, ...) printf("[%s] " fmt "\r\n", __func__, ##__VA_ARGS__)

/* -------------------------------------------------------------------------- */
/* Internal state                                                              */
/* -------------------------------------------------------------------------- */

static stmdev_ctx_t dev_ctx;
volatile uint8_t motion_detected_flag = 0;

/* -------------------------------------------------------------------------- */
/* Platform I/O callbacks for lsm303agr-pid driver                           */
/* -------------------------------------------------------------------------- */

static int32_t platform_write(void *handle, uint8_t reg,
                               const uint8_t *data, uint16_t len)
{
    /* LSM303AGR_I2C_ADD_XL = 0x32 (SA0=0) — check schematic.
       If WHO_AM_I returns 0xFF, try 0x33 (SA0=1). */
    HAL_StatusTypeDef ret = HAL_I2C_Mem_Write(
        (I2C_HandleTypeDef *)handle,
        LSM303AGR_I2C_ADD_XL,
        reg,
        I2C_MEMADD_SIZE_8BIT,
        (uint8_t *)data,
        len,
        100);
    return (ret == HAL_OK) ? 0 : -1;
}

static int32_t platform_read(void *handle, uint8_t reg,
                              uint8_t *data, uint16_t len)
{
    HAL_StatusTypeDef ret = HAL_I2C_Mem_Read(
        (I2C_HandleTypeDef *)handle,
        LSM303AGR_I2C_ADD_XL,
        reg,
        I2C_MEMADD_SIZE_8BIT,
        data,
        len,
        100);
    return (ret == HAL_OK) ? 0 : -1;
}

/* -------------------------------------------------------------------------- */
/* motion_init                                                                 */
/* -------------------------------------------------------------------------- */

int motion_init(void)
{
    uint8_t who_am_i = 0;

    /* Wire platform callbacks */
    dev_ctx.write_reg = platform_write;
    dev_ctx.read_reg  = platform_read;
    dev_ctx.handle    = &hi2c1;

    /* ---- Phase 2 pass criteria ------------------------------------------ */
    lsm303agr_xl_device_id_get(&dev_ctx, &who_am_i);
    LOG("LSM303AGR WHO_AM_I: 0x%02X (expected 0x%02X)",
        who_am_i, LSM303AGR_WHOAMI_XL_EXPECTED);

    if (who_am_i != LSM303AGR_WHOAMI_XL_EXPECTED) {
        LOG("WHO_AM_I MISMATCH — check I2C pins/address");
        return -1;
    }
    LOG("WHO_AM_I OK");

    /* ---- Phase 5: motion interrupt configuration ------------------------- */

    /* Normal power mode, 10 Hz ODR, all axes enabled */
    lsm303agr_xl_data_rate_set(&dev_ctx, LSM303AGR_XL_ODR_10Hz);
    lsm303agr_xl_full_scale_set(&dev_ctx, LSM303AGR_2g);
    lsm303agr_xl_operating_mode_set(&dev_ctx, LSM303AGR_NM_10bit);

    /* INT1: any-motion, threshold ~100 mg (1 LSB = 16 mg in NM 2g) */
    lsm303agr_int1_cfg_a_t int1_cfg = {0};
    int1_cfg.xhie = 1;  /* X high event */
    int1_cfg.yhie = 1;  /* Y high event */
    int1_cfg.zhie = 1;  /* Z high event */
    if (lsm303agr_xl_int1_gen_conf_set(&dev_ctx, &int1_cfg) != 0) {
        LOG("INT1 config write failed");
        return -2;
    }

    /* Threshold: 100 mg / 16 mg per LSB = ~6 */
    lsm303agr_xl_int1_gen_threshold_set(&dev_ctx, 6);

    /* Duration: 0 = single sample enough */
    lsm303agr_xl_int1_gen_duration_set(&dev_ctx, 0);

    /* Route INT1 AOI1 generator to INT1 pin */
    lsm303agr_ctrl_reg3_a_t ctrl3 = {0};
    ctrl3.i1_aoi1 = 1;
    lsm303agr_xl_pin_int1_config_set(&dev_ctx, &ctrl3);

    LOG("LSM303AGR motion interrupt configured (100 mg threshold)");
    return 0;
}

/* -------------------------------------------------------------------------- */
/* motion_exti_init                                                            */
/* -------------------------------------------------------------------------- */

void motion_exti_init(void)
{
    __HAL_RCC_GPIOC_CLK_ENABLE();

    GPIO_InitTypeDef GPIO_InitStruct = {0};
    GPIO_InitStruct.Pin  = MOTION_INT_PIN;   /* PC2 */
    GPIO_InitStruct.Mode = GPIO_MODE_IT_RISING;
    GPIO_InitStruct.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(MOTION_INT_PORT, &GPIO_InitStruct);

    /* Clear any pending flag before enabling */
    __HAL_GPIO_EXTI_CLEAR_IT(MOTION_INT_PIN);

    HAL_NVIC_SetPriority(EXTI2_IRQn, 5, 0);
    HAL_NVIC_EnableIRQ(EXTI2_IRQn);

    LOG("EXTI2 (PC2) armed");
}

/* -------------------------------------------------------------------------- */
/* motion_clear_interrupt                                                      */
/* -------------------------------------------------------------------------- */

void motion_clear_interrupt(void)
{
    /* Reading INT1_SRC_A clears the latched flag in the accelerometer */
    lsm303agr_int1_src_a_t src = {0};
    lsm303agr_xl_int1_gen_source_get(&dev_ctx, &src);
    /* Also clear the STM32 EXTI pending bit */
    __HAL_GPIO_EXTI_CLEAR_IT(MOTION_INT_PIN);
}
