#include "max30102.h"

//写单个寄存器
HAL_StatusTypeDef max30102_write_reg(uint8_t reg, uint8_t data)
{
	return HAL_I2C_Mem_Write(&hi2c1, MAX30102_ADDR, reg, I2C_MEMADD_SIZE_8BIT, &data, 1, HAL_MAX_DELAY);
}

//读单个寄存器
HAL_StatusTypeDef max30102_read_reg(uint8_t reg, uint8_t *data)
{
	return HAL_I2C_Mem_Read(&hi2c1, MAX30102_ADDR, reg, I2C_MEMADD_SIZE_8BIT, data, 1, HAL_MAX_DELAY);
}

//连续读多个寄存器(FIFO突发读取)
static HAL_StatusTypeDef max30102_read_buf(uint8_t reg, uint8_t *buf, uint16_t len)
{
	return HAL_I2C_Mem_Read(&hi2c1, MAX30102_ADDR, reg, I2C_MEMADD_SIZE_8BIT, buf, len, HAL_MAX_DELAY);
}

//软复位
HAL_StatusTypeDef max30102_reset(void)
{
	HAL_StatusTypeDef ret;
	ret = max30102_write_reg(REG_MODE_CONFIG, 0x40);
	if(ret != HAL_OK)
		return ret;
	HAL_Delay(10);
	return HAL_OK;
}

//读取芯片ID(正常为0x15)
HAL_StatusTypeDef max30102_read_id(uint8_t *id)
{
	return max30102_read_reg(REG_PART_ID, id);
}

//配置MAX30102工作参数(SpO2双光模式, 100Hz, 411us, 18bit)
HAL_StatusTypeDef max30102_init(void)
{
	HAL_StatusTypeDef ret;

	//1.中断配置：开启FIFO满与新样本就绪中断，关闭温度中断
	ret = max30102_write_reg(REG_INTR_ENABLE_1, 0xC0);
	if(ret != HAL_OK)
		return ret;
	ret = max30102_write_reg(REG_INTR_ENABLE_2, 0x00);
	if(ret != HAL_OK)
		return ret;

	//2.FIFO指针清零
	ret = max30102_write_reg(REG_FIFO_WR_PTR, 0x00);
	if(ret != HAL_OK)
		return ret;
	ret = max30102_write_reg(REG_OVF_COUNTER, 0x00);
	if(ret != HAL_OK)
		return ret;
	ret = max30102_write_reg(REG_FIFO_RD_PTR, 0x00);
	if(ret != HAL_OK)
		return ret;

	//3.FIFO配置：不做片内平均，满前15空位告警
	ret = max30102_write_reg(REG_FIFO_CONFIG, 0x0F);
	if(ret != HAL_OK)
		return ret;

	//4.模式配置：SpO2双光模式(红光+红外交替)
	ret = max30102_write_reg(REG_MODE_CONFIG, 0x03);
	if(ret != HAL_OK)
		return ret;

	//5.SpO2配置：4096nA量程, 100Hz采样率, 411us脉宽(18bit)
	ret = max30102_write_reg(REG_SPO2_CONFIG, 0x27);
	if(ret != HAL_OK)
		return ret;

	//6.LED驱动电流：红光与红外约7.2mA(0x24 * 0.2mA)
	ret = max30102_write_reg(REG_LED1_PA, 0x24);
	if(ret != HAL_OK)
		return ret;
	ret = max30102_write_reg(REG_LED2_PA, 0x24);
	if(ret != HAL_OK)
		return ret;
	ret = max30102_write_reg(REG_PILOT_PA, 0x7F);
	if(ret != HAL_OK)
		return ret;

	return HAL_OK;
}

//动态调节红光与红外LED驱动电流(pa * 0.2mA)
HAL_StatusTypeDef max30102_set_led_pa(uint8_t pa)
{
	HAL_StatusTypeDef ret;
	ret = max30102_write_reg(REG_LED1_PA, pa);
	if(ret != HAL_OK)
		return ret;
	return max30102_write_reg(REG_LED2_PA, pa);
}

//从FIFO读取一组18位红光与红外样本
HAL_StatusTypeDef max30102_read_fifo(uint32_t *red, uint32_t *ir)
{
	uint8_t buf[6];
	uint8_t status;
	HAL_StatusTypeDef ret;

	//先读中断状态寄存器，清除INT低电平状态
	(void)max30102_read_reg(REG_INTR_STATUS_1, &status);
	(void)max30102_read_reg(REG_INTR_STATUS_2, &status);

	//突发读6字节(前3字节红光，后3字节红外)
	ret = max30102_read_buf(REG_FIFO_DATA, buf, 6);
	if(ret != HAL_OK)
	{
		*red = 0;
		*ir = 0;
		return ret;
	}

	*red = (((uint32_t)buf[0] << 16) | ((uint32_t)buf[1] << 8) | buf[2]) & 0x03FFFF;
	*ir = (((uint32_t)buf[3] << 16) | ((uint32_t)buf[4] << 8) | buf[5]) & 0x03FFFF;
	return HAL_OK;
}

//等待新采样点就绪(轮询INT低电平，带超时保护)
HAL_StatusTypeDef max30102_wait_sample(uint32_t timeout_ms)
{
#ifdef MAX30102_USE_INT
	uint32_t start_time = HAL_GetTick();
	while(HAL_GPIO_ReadPin(MAX30102_INT_PORT, MAX30102_INT_PIN) == GPIO_PIN_SET)
	{
		if((HAL_GetTick() - start_time) > timeout_ms)
		{
			return HAL_TIMEOUT;
		}
	}
	return HAL_OK;
#else
	HAL_Delay(timeout_ms / 2 + 1);
	return HAL_OK;
#endif
}

//手指检测：红外直流值大于阈值返回1，否则返回0
uint8_t max30102_finger_check(uint32_t ir_raw, uint32_t threshold)
{
	if(ir_raw > threshold)
		return 1;
	else
		return 0;
}
