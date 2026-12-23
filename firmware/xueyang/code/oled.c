#include "oled.h"
#include "oled_font.h"

//128x64显存(按页排布，每页128字节连续，可直接I2C突发发送)
static uint8_t oled_gram[8][OLED_WIDTH];

//写单字节命令(Control Byte = 0x00)
void oled_write_cmd(uint8_t cmd)
{
	HAL_I2C_Mem_Write(&hi2c1, OLED_ADDR, 0x00, I2C_MEMADD_SIZE_8BIT, &cmd, 1, 20);
}

//清零SH1106全部132列物理RAM，彻底消除开机雪花和边缘2列花纹
static void oled_clear_hw_all(void)
{
	uint8_t zero_line[132];
	memset(zero_line, 0x00, sizeof(zero_line));

	for(uint8_t page = 0; page < 8; page++)
	{
		oled_write_cmd((uint8_t)(0xB0 + page));
		oled_write_cmd(0x00);
		oled_write_cmd(0x10);
		HAL_I2C_Mem_Write(&hi2c1, OLED_ADDR, 0x40, I2C_MEMADD_SIZE_8BIT, zero_line, 132, 50);
	}
}

//初始化1.3寸SH1106 OLED(共用硬件I2C1 400kHz)
HAL_StatusTypeDef oled_init(void)
{
	//等待模块板载RC上电复位完成(原理图R10=4.7K, C10=4.7uF)
	HAL_Delay(100);

	//检测I2C总线上是否存在OLED，未接屏时直接返回不阻塞主程序
	if(HAL_I2C_IsDeviceReady(&hi2c1, OLED_ADDR, 3, 20) != HAL_OK)
		return HAL_ERROR;

	oled_write_cmd(0xAE);               //关闭显示(配置DC-DC前必须关显示)
	oled_write_cmd(0x02);               //设置低列起始地址=2(SH1106偏移)
	oled_write_cmd(0x10);               //设置高列起始地址=0
	oled_write_cmd(0x40);               //设置显示起始行=0
	oled_write_cmd(0xB0);               //设置起始页地址=0
	oled_write_cmd(0x81);               //对比度控制
	oled_write_cmd(0xCF);               //亮度值
	oled_write_cmd(0xA1);               //左右正常映射(SEG0->SEG131)
	oled_write_cmd(0xA6);               //正常显示(0xA7反色)
	oled_write_cmd(0xA8);               //复用率1/64
	oled_write_cmd(0x3F);
	oled_write_cmd(0xAD);               //SH1106内置DC-DC升压控制
	oled_write_cmd(0x8B);               //开启内置DC-DC
	oled_write_cmd(0x32);               //升压电压8.0V
	oled_write_cmd(0xC8);               //上下正常扫描(COM63->COM0)
	oled_write_cmd(0xD3);               //显示偏移=0
	oled_write_cmd(0x00);
	oled_write_cmd(0xD5);               //时钟分频与振荡频率
	oled_write_cmd(0x80);
	oled_write_cmd(0xD9);               //预充电周期
	oled_write_cmd(0xF1);
	oled_write_cmd(0xDA);               //COM硬件引脚配置
	oled_write_cmd(0x12);
	oled_write_cmd(0xDB);               //VCOMH电压
	oled_write_cmd(0x30);
	oled_write_cmd(0xA4);               //显示内容跟随RAM(防全亮异常)

	//开屏前先清空全部132x64硬件显存，杜绝花纹
	memset(oled_gram, 0x00, sizeof(oled_gram));
	oled_clear_hw_all();

	HAL_Delay(50);
	oled_write_cmd(0xAF);               //开启OLED显示
	return HAL_OK;
}

//开关屏幕显示(on=1亮屏, on=0息屏省电)
void oled_display_on(uint8_t on)
{
	if(on)
	{
		oled_write_cmd(0xAD);
		oled_write_cmd(0x8B);
		oled_write_cmd(0xAF);
	}
	else
	{
		oled_write_cmd(0xAE);
		oled_write_cmd(0xAD);
		oled_write_cmd(0x8A);
	}
}

//反色开关(inv=0正常, inv=1反色)
void oled_color_turn(uint8_t inv)
{
	if(inv)
		oled_write_cmd(0xA7);
	else
		oled_write_cmd(0xA6);
}

//屏幕旋转180度(flip=0正常, flip=1倒置)
void oled_display_flip(uint8_t flip)
{
	if(flip)
	{
		oled_write_cmd(0xC0);
		oled_write_cmd(0xA0);
	}
	else
	{
		oled_write_cmd(0xC8);
		oled_write_cmd(0xA1);
	}
}

//仅清空本地显存(不立即发I2C)
void oled_clear_buf(void)
{
	memset(oled_gram, 0x00, sizeof(oled_gram));
}

//清空显存并立即整屏刷新
void oled_clear(void)
{
	oled_clear_buf();
	oled_refresh();
}

//刷新单页(128字节突发发送，400kHz I2C约2.9ms，不卡100Hz采样)
void oled_refresh_page(uint8_t page)
{
	if(page >= 8)
		return;
	oled_write_cmd((uint8_t)(0xB0 + page));
	oled_write_cmd(OLED_COL_OFFSET & 0x0F);         //列低4位=0x02
	oled_write_cmd(0x10 | (OLED_COL_OFFSET >> 4));  //列高4位=0x10
	HAL_I2C_Mem_Write(&hi2c1, OLED_ADDR, 0x40, I2C_MEMADD_SIZE_8BIT, oled_gram[page], OLED_WIDTH, 50);
}

//整屏刷新8页
void oled_refresh(void)
{
	for(uint8_t page = 0; page < 8; page++)
	{
		oled_refresh_page(page);
	}
}

//画点(x:0~127, y:0~63, color:1亮 0灭)
void oled_draw_point(uint8_t x, uint8_t y, uint8_t color)
{
	if(x >= OLED_WIDTH || y >= OLED_HEIGHT)
		return;

	uint8_t page = y >> 3;
	uint8_t mask = (uint8_t)(1U << (y & 0x07));
	if(color)
		oled_gram[page][x] |= mask;
	else
		oled_gram[page][x] &= (uint8_t)(~mask);
}

//画直线(Bresenham算法)
void oled_draw_line(uint8_t x1, uint8_t y1, uint8_t x2, uint8_t y2, uint8_t color)
{
	int dx = (int)x2 - (int)x1;
	int dy = (int)y2 - (int)y1;
	int incx = (dx > 0) ? 1 : ((dx < 0) ? -1 : 0);
	int incy = (dy > 0) ? 1 : ((dy < 0) ? -1 : 0);
	if(dx < 0) dx = -dx;
	if(dy < 0) dy = -dy;

	int dist = (dx > dy) ? dx : dy;
	int xerr = 0, yerr = 0;
	int x = x1, y = y1;

	for(int i = 0; i <= dist; i++)
	{
		oled_draw_point((uint8_t)x, (uint8_t)y, color);
		xerr += dx;
		yerr += dy;
		if(xerr > dist)
		{
			xerr -= dist;
			x += incx;
		}
		if(yerr > dist)
		{
			yerr -= dist;
			y += incy;
		}
	}
}

//画水平虚线(用于优雅分隔区域)
void oled_draw_hline_dot(uint8_t x1, uint8_t x2, uint8_t y)
{
	for(uint8_t x = x1; x <= x2; x = (uint8_t)(x + 2))
	{
		oled_draw_point(x, y, 1);
	}
}

//画空心矩形框
void oled_draw_rect(uint8_t x, uint8_t y, uint8_t w, uint8_t h, uint8_t color)
{
	if(w < 2 || h < 2)
		return;
	oled_draw_line(x, y, (uint8_t)(x + w - 1), y, color);
	oled_draw_line(x, (uint8_t)(y + h - 1), (uint8_t)(x + w - 1), (uint8_t)(y + h - 1), color);
	oled_draw_line(x, y, x, (uint8_t)(y + h - 1), color);
	oled_draw_line((uint8_t)(x + w - 1), y, (uint8_t)(x + w - 1), (uint8_t)(y + h - 1), color);
}

//填充实心矩形
void oled_fill_rect(uint8_t x, uint8_t y, uint8_t w, uint8_t h, uint8_t color)
{
	for(uint8_t j = 0; j < h; j++)
	{
		for(uint8_t i = 0; i < w; i++)
		{
			oled_draw_point((uint8_t)(x + i), (uint8_t)(y + j), color);
		}
	}
}

//绘制1px切角圆润高亮条(用于菜单选中光标，比直角全宽条精致)
void oled_fill_round_bar(uint8_t x, uint8_t y, uint8_t w, uint8_t h, uint8_t color)
{
	if(w < 4 || h < 3)
		return;
	oled_fill_rect(x, y, w, h, color);
	oled_draw_point(x, y, (uint8_t)(!color));
	oled_draw_point((uint8_t)(x + w - 1), y, (uint8_t)(!color));
	oled_draw_point(x, (uint8_t)(y + h - 1), (uint8_t)(!color));
	oled_draw_point((uint8_t)(x + w - 1), (uint8_t)(y + h - 1), (uint8_t)(!color));
}

//绘制9x8心跳小图标(filled=1实心, 0空心，随脉搏切换)
void oled_draw_heart(uint8_t x, uint8_t y, uint8_t filled)
{
	static const uint16_t bmp_full[8] = {
		0x000, 0x0EE, 0x1FF, 0x1FF, 0x0FE, 0x07C, 0x038, 0x010
	};
	static const uint16_t bmp_hollow[8] = {
		0x000, 0x0EE, 0x111, 0x101, 0x082, 0x044, 0x028, 0x010
	};
	const uint16_t *bmp = filled ? bmp_full : bmp_hollow;
	for(uint8_t row = 0; row < 8; row++)
	{
		for(uint8_t col = 0; col < 9; col++)
		{
			if(bmp[row] & (1U << (8 - col)))
				oled_draw_point((uint8_t)(x + col), (uint8_t)(y + row), 1);
		}
	}
}

//绘制SH1106页排布单色位图(h需为8的倍数; inv=0正常, 1反色)
void oled_draw_bitmap(uint8_t x, uint8_t y, uint8_t w, uint8_t h, const uint8_t *bmp, uint8_t inv)
{
	uint8_t pages = (uint8_t)(h / 8);
	for(uint8_t p = 0; p < pages; p++)
	{
		for(uint8_t col = 0; col < w; col++)
		{
			uint8_t data = bmp[(uint16_t)p * w + col];
			if(inv)
				data = (uint8_t)(~data);
			for(uint8_t bit = 0; bit < 8; bit++)
			{
				uint8_t px = (uint8_t)(x + col);
				uint8_t py = (uint8_t)(y + p * 8 + bit);
				if(px < OLED_WIDTH && py < OLED_HEIGHT)
					oled_draw_point(px, py, (uint8_t)((data >> bit) & 0x01));
			}
		}
	}
}

//显示单个ASCII字符(size=8为6x8字体, size=16为8x16字体; mode=1正常, 0反白)
void oled_show_char(uint8_t x, uint8_t y, char ch, uint8_t size, uint8_t mode)
{
	if(ch < ' ' || ch > '~')
		ch = ' ';
	uint8_t idx = (uint8_t)(ch - ' ');

	if(size == 8)
	{
		for(uint8_t col = 0; col < 6; col++)
		{
			uint8_t byte = font_6x8[idx][col];
			for(uint8_t row = 0; row < 8; row++)
			{
				uint8_t bit = (byte & 0x01) ? mode : (uint8_t)(!mode);
				oled_draw_point((uint8_t)(x + col), (uint8_t)(y + row), bit);
				byte >>= 1;
			}
		}
	}
	else if(size == 16)
	{
		for(uint8_t col = 0; col < 8; col++)
		{
			uint8_t top = font_8x16[idx][col];
			uint8_t bot = font_8x16[idx][col + 8];
			for(uint8_t row = 0; row < 8; row++)
			{
				uint8_t b1 = (top & 0x01) ? mode : (uint8_t)(!mode);
				uint8_t b2 = (bot & 0x01) ? mode : (uint8_t)(!mode);
				oled_draw_point((uint8_t)(x + col), (uint8_t)(y + row), b1);
				oled_draw_point((uint8_t)(x + col), (uint8_t)(y + 8 + row), b2);
				top >>= 1;
				bot >>= 1;
			}
		}
	}
}

//显示ASCII字符串(仅写入本地显存，由oled_proc分帧刷新，不阻塞采样)
void oled_show_str(uint8_t x, uint8_t y, const char *str, uint8_t size, uint8_t mode)
{
	uint8_t step = (size == 8) ? 6 : 8;
	while(*str != '\0')
	{
		if(x + step > OLED_WIDTH)
			break;
		oled_show_char(x, y, *str, size, mode);
		x = (uint8_t)(x + step);
		str++;
	}
}
