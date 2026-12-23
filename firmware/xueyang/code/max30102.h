#ifndef __MAX30102_H__
#define __MAX30102_H__

#include "headfile.h"

//I2C地址与中断引脚配置
#define MAX30102_ADDR           (0x57 << 1)     //7位地址0x57左移1位得0xAE
#define MAX30102_USE_INT                        //启用PB5中断脚同步，注释掉则改延时轮询
#define MAX30102_INT_PORT       GPIOB
#define MAX30102_INT_PIN        GPIO_PIN_5

//寄存器地址定义
#define REG_INTR_STATUS_1       0x00
#define REG_INTR_STATUS_2       0x01
#define REG_INTR_ENABLE_1       0x02
#define REG_INTR_ENABLE_2       0x03
#define REG_FIFO_WR_PTR         0x04
#define REG_OVF_COUNTER         0x05
#define REG_FIFO_RD_PTR         0x06
#define REG_FIFO_DATA           0x07
#define REG_FIFO_CONFIG         0x08
#define REG_MODE_CONFIG         0x09
#define REG_SPO2_CONFIG         0x0A
#define REG_LED1_PA             0x0C
#define REG_LED2_PA             0x0D
#define REG_PILOT_PA            0x10
#define REG_MULTI_LED_CTRL1     0x11
#define REG_MULTI_LED_CTRL2     0x12
#define REG_TEMP_INTR           0x1F
#define REG_TEMP_FRAC           0x20
#define REG_TEMP_CONFIG         0x21
#define REG_PROX_INT_THRESH     0x30
#define REG_REV_ID              0xFE
#define REG_PART_ID             0xFF

#define MAX30102_ID             0x15            //器件ID

HAL_StatusTypeDef max30102_write_reg(uint8_t reg, uint8_t data);
HAL_StatusTypeDef max30102_read_reg(uint8_t reg, uint8_t *data);
HAL_StatusTypeDef max30102_reset(void);
HAL_StatusTypeDef max30102_read_id(uint8_t *id);
HAL_StatusTypeDef max30102_init(void);
HAL_StatusTypeDef max30102_set_led_pa(uint8_t pa);
HAL_StatusTypeDef max30102_read_fifo(uint32_t *red, uint32_t *ir);
HAL_StatusTypeDef max30102_wait_sample(uint32_t timeout_ms);
uint8_t max30102_finger_check(uint32_t ir_raw, uint32_t threshold);

#endif
