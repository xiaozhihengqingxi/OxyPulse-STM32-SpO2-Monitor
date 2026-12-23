#ifndef __HEADFILE_H__
#define __HEADFILE_H__

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "stm32f1xx.h"

#include "main.h"
#include "gpio.h"
#include "i2c.h"
#include "usart.h"

#include "max30102.h"
#include "spo2.h"
#include "oled.h"
#include "fun.h"

extern uint32_t ir_buf[BUF_SIZE];
extern uint32_t red_buf[BUF_SIZE];

extern int32_t spo2_val;
extern int32_t hr_val;
extern int8_t spo2_valid_flag;
extern int8_t hr_valid_flag;

extern uint8_t part_id;
extern uint8_t finger_flag;
extern uint8_t oled_flag;
extern uint8_t sel_flag;

#endif
