#include "fun.h"
#include "oled_img.h"

//采样缓冲区(5秒 @100Hz)
uint32_t ir_buf[BUF_SIZE];
uint32_t red_buf[BUF_SIZE];
uint16_t buf_idx = 0;               //当前写入下标

//当前采集与窗口极值
uint32_t red_val, ir_val;           //本次红光、红外原始值
uint32_t red_old;                   //上一点红光值
uint32_t red_min, red_max;          //当前窗口红光极值
uint32_t ir_min, ir_max;            //当前窗口红外极值

//血氧与心率最终平稳结果(经中值+跳变抑制+限速EMA+滞回防抖)
int32_t spo2_val = INVALID_VAL;     //血氧值(90~100%)
int32_t hr_val = INVALID_VAL;       //心率值(40~200BPM)
int8_t spo2_valid_flag = 0;         //血氧有效标志 0=无效 1=有效
int8_t hr_valid_flag = 0;           //心率有效标志 0=无效 1=有效

//成品级平稳滤波内部状态
uint16_t finger_on_cnt = 0;         //连续检测到手指的采样点数
uint8_t finger_off_cnt = 0;         //连续未检测到手指的采样点数
int32_t hr_hist[HIST_LEN];          //心率有效历史窗
uint8_t hr_hist_cnt = 0;
uint8_t hr_hist_idx = 0;
int32_t hr_ema_x16 = 0;             //心率定点平滑值(×16)
uint8_t hr_lock_flag = 0;           //心率平稳锁定标志
uint8_t hr_jump_cnt = 0;            //大幅跳变连续确认计数
uint8_t hr_miss_cnt = 0;            //短暂丢信号保持计数
int32_t spo2_hist[HIST_LEN];        //血氧有效历史窗
uint8_t spo2_hist_cnt = 0;
uint8_t spo2_hist_idx = 0;
int32_t spo2_ema_x16 = 0;           //血氧定点平滑值(×16)
uint8_t spo2_lock_flag = 0;         //血氧平稳锁定标志
uint8_t spo2_jump_cnt = 0;
uint8_t spo2_miss_cnt = 0;

//OLED显示缓存值(支持冻结定格)
int32_t disp_spo2 = INVALID_VAL;
int32_t disp_hr = INVALID_VAL;
int8_t disp_spo2_flag = 0;
int8_t disp_hr_flag = 0;
uint32_t disp_red = 0, disp_ir = 0;

//历史统计极值(Record界面)
int32_t spo2_rec_min = 999, spo2_rec_max = 0;
int32_t hr_rec_min = 999, hr_rec_max = 0;
uint16_t rec_cnt = 0;               //有效统计次数

//运行状态标志位
uint8_t part_id = 0;                //MAX30102芯片ID(正常0x15)
uint8_t finger_flag = 0;            //手指检测标志 0=无手指 1=有手指
uint8_t timeout_cnt = 0;            //连续采样超时计数
uint8_t err_flag = 0;               //超时报错标志

//心跳指示灯
int32_t led_bright = 0;             //亮度积分值(0~255)

//按键状态变量(PB12=按键1, PB13=按键2, 下拉输入, 按下为高电平)
uint8_t key_val, key_down, key_up, key_old;
uint32_t key_time = 0;
uint8_t key_long_flag = 0;          //长按已触发标志，防止松手再触发短按

//OLED界面与选项状态
uint8_t oled_ok_flag = 0;           //OLED在线标志 1=正常 0=未检测到
uint8_t oled_flag = UI_DATA_MENU;   //当前界面状态(默认进入DATA菜单)
uint8_t sel_flag = 0;               //当前菜单光标索引
uint8_t hold_flag = 0;              //冻结标志 0=实时 1=定格
uint8_t wave_mode = 0;              //波形通道 0=RED(660nm) 1=IR(880nm)
uint8_t uart_mode = 0;              //串口格式 0=KV键值 1=7列CSV
uint8_t led_level = 1;              //MAX30102 LED电流档位(默认7.2mA)
uint8_t photo_idx = 0;              //作者Logo界面当前照片索引(0~2)
uint8_t photo_inv = 0;              //作者Logo照片反色标志 0=正常 1=反色

//OLED分帧刷新与全屏波形缓冲(每10ms只刷1页=2.9ms，保证100Hz不丢点)
uint8_t oled_draw_flag = 1;         //需要重绘显存标志
uint8_t oled_page_idx = 8;          //当前刷屏页号(0~7刷屏, 8空闲)
uint8_t oled_tick_cnt = 0;          //定时刷新分频计数(20次=200ms)
uint8_t wave_buf[124];              //全屏波形Y坐标缓冲(X=2..125, Y=14..60)
uint8_t wave_div = 0;               //波形降采样计数(每2点=50Hz推入1像素)
char oled_text[32];                 //OLED字符串格式化缓冲

//MAX30102 LED驱动电流4档预设
static const uint8_t led_pa_tab[4] = {0x18, 0x24, 0x32, 0x3F};
static const char *led_pa_str[4] = {"4.8mA", "7.2mA", "10.0mA", "12.6mA"};

//初始化PC13心跳LED
void led_init(void)
{
	GPIO_InitTypeDef GPIO_InitStruct = {0};
	__HAL_RCC_GPIOC_CLK_ENABLE();
	GPIO_InitStruct.Pin = LED_HEARTBEAT_Pin;
	GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
	GPIO_InitStruct.Pull = GPIO_NOPULL;
	GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
	HAL_GPIO_Init(LED_HEARTBEAT_GPIO_Port, &GPIO_InitStruct);
	led_off();
}

//绘制统一的简洁顶栏(左标题 + 右标签 + 1px底线)
static void oled_draw_header(const char *title, const char *right_tag)
{
	oled_show_str(3, 1, title, 8, 1);
	if(right_tag != NULL && right_tag[0] != '\0')
	{
		uint8_t len = (uint8_t)strlen(right_tag);
		uint8_t rx = (len * 6 < 125) ? (uint8_t)(125 - len * 6) : 0;
		oled_show_str(rx, 1, right_tag, 8, 1);
	}
	oled_draw_line(0, 10, 127, 10, 1);
}

//绘制圆角菜单项(h=11px, 选中时白底黑字圆角胶囊，未选时黑底白字)
static void oled_draw_menu_row(uint8_t y, uint8_t h, const char *label, uint8_t selected)
{
	uint8_t ty = (uint8_t)(y + (h - 8) / 2);
	if(selected)
	{
		oled_fill_round_bar(2, y, 124, h, 1);
		oled_show_str(7, ty, ">", 8, 0);
		oled_show_str(16, ty, label, 8, 0);
	}
	else
	{
		oled_show_str(16, ty, label, 8, 1);
	}
}

//绘制开机双校徽线条动画(左：江科大校徽，右：海洋学院院徽，随预热进度逐笔绘制)
static void oled_draw_warmup(int cur_cnt)
{
	uint16_t pct, nj, no, k;
	uint8_t half_w;

	if(cur_cnt < 0)
		cur_cnt = 0;
	pct = (cur_cnt >= 430) ? 100U : (uint16_t)(((uint32_t)cur_cnt * 100U) / 430U);
	nj = (uint16_t)(((uint32_t)BOOT_JUST_CNT * pct) / 100U);
	no = (uint16_t)(((uint32_t)BOOT_OCEAN_CNT * pct) / 100U);

	oled_clear_buf();

	//左侧：江苏科技大学校徽(逐段绘制)
	for(k = 0; k < nj; k++)
	{
		oled_draw_line(boot_just_segs[k].x0, boot_just_segs[k].y0,
		               boot_just_segs[k].x1, boot_just_segs[k].y1, 1);
	}

	//右侧：海洋学院院徽(对称逐段绘制)
	for(k = 0; k < no; k++)
	{
		oled_draw_line(boot_ocean_segs[k].x0, boot_ocean_segs[k].y0,
		               boot_ocean_segs[k].x1, boot_ocean_segs[k].y1, 1);
	}

	//绘制笔尖光点(未完成时跟随当前画笔末端闪烁，呈现线条勾勒动效)
	if(pct < 100U)
	{
		if(nj > 0 && nj < BOOT_JUST_CNT)
		{
			uint8_t tx = boot_just_segs[nj - 1].x1;
			uint8_t ty = boot_just_segs[nj - 1].y1;
			if(tx >= 2 && tx <= 125 && ty >= 2 && ty <= 61)
			{
				oled_draw_line((uint8_t)(tx - 2), ty, (uint8_t)(tx + 2), ty, 1);
				oled_draw_line(tx, (uint8_t)(ty - 2), tx, (uint8_t)(ty + 2), 1);
			}
		}
		if(no > 0 && no < BOOT_OCEAN_CNT)
		{
			uint8_t tx = boot_ocean_segs[no - 1].x1;
			uint8_t ty = boot_ocean_segs[no - 1].y1;
			if(tx >= 2 && tx <= 125 && ty >= 2 && ty <= 61)
			{
				oled_draw_line((uint8_t)(tx - 2), ty, (uint8_t)(tx + 2), ty, 1);
				oled_draw_line(tx, (uint8_t)(ty - 2), tx, (uint8_t)(ty + 2), 1);
			}
		}
	}

	//底部极细居中展开进度线
	half_w = (uint8_t)((60U * pct) / 100U);
	if(half_w > 0)
		oled_draw_line((uint8_t)(64 - half_w), 61, (uint8_t)(63 + half_w), 61, 1);
}

//启动1.3寸SH1106 OLED并进入双校徽线条开屏首帧
void oled_start(void)
{
	if(oled_init() == HAL_OK)
	{
		oled_ok_flag = 1;
		memset(wave_buf, 37, sizeof(wave_buf));

		oled_draw_warmup(8);
		oled_refresh();
	}
	else
	{
		oled_ok_flag = 0;
	}
}

//传感器复位、读ID、打印开机信息与寄存器配置
void sensor_init(void)
{
	//关闭CubeMX默认开启的PB5 EXTI中断，改用主循环轮询PB5电平更稳妥
	HAL_NVIC_DisableIRQ(EXTI9_5_IRQn);

	//1.软复位并检测I2C通路，失败则OLED报错且PC13快闪报警
	if(max30102_reset() != HAL_OK)
	{
		if(oled_ok_flag)
		{
			oled_clear_buf();
			oled_draw_header("HARDWARE ERR", "I2C1");
			oled_show_str(12, 20, "Sensor Error", 16, 1);
			oled_show_str(10, 46, "Check PB6/PB7 3V3", 8, 1);
			oled_refresh();
		}
		while(1)
		{
			HAL_GPIO_TogglePin(LED_HEARTBEAT_GPIO_Port, LED_HEARTBEAT_Pin);
			HAL_Delay(100);
		}
	}

	//2.读取器件ID
	if(max30102_read_id(&part_id) != HAL_OK)
	{
		part_id = 0x00;
	}

	//3.打印开机自检信息与表头
	uart_banner();

	//4.初始化MAX30102工作参数，失败则PC13快闪报警
	if(max30102_init() != HAL_OK)
	{
		if(oled_ok_flag)
		{
			oled_clear_buf();
			oled_draw_header("HARDWARE ERR", "INIT");
			oled_show_str(12, 20, "Init Failed!", 16, 1);
			oled_show_str(10, 46, "Check MAX30102 Reg", 8, 1);
			oled_refresh();
		}
		while(1)
		{
			HAL_GPIO_TogglePin(LED_HEARTBEAT_GPIO_Port, LED_HEARTBEAT_Pin);
			HAL_Delay(100);
		}
	}
}

//复位心率/血氧平稳滤波状态(离指或重新测量时调用)
static void vital_reset(void)
{
	hr_hist_cnt = 0;
	hr_hist_idx = 0;
	hr_ema_x16 = 0;
	hr_lock_flag = 0;
	hr_jump_cnt = 0;
	hr_miss_cnt = 0;

	spo2_hist_cnt = 0;
	spo2_hist_idx = 0;
	spo2_ema_x16 = 0;
	spo2_lock_flag = 0;
	spo2_jump_cnt = 0;
	spo2_miss_cnt = 0;

	hr_val = INVALID_VAL;
	hr_valid_flag = 0;
	spo2_val = INVALID_VAL;
	spo2_valid_flag = 0;

	if(hold_flag == 0)
	{
		disp_hr = INVALID_VAL;
		disp_hr_flag = 0;
		disp_spo2 = INVALID_VAL;
		disp_spo2_flag = 0;
	}
}

//计算历史队列中位数与离散跨度(满5点时取中间3点跨度抗单点毛刺)
static int32_t get_median(const int32_t *buf, uint8_t cnt, int32_t *spread_out)
{
	int32_t tmp[HIST_LEN];
	uint8_t k;

	for(k = 0; k < cnt; k++)
	{
		tmp[k] = buf[k];
	}
	sort_ascend(tmp, cnt);

	if(spread_out != NULL)
	{
		if(cnt >= 5)
			*spread_out = tmp[cnt - 2] - tmp[1];
		else
			*spread_out = tmp[cnt - 1] - tmp[0];
	}

	if((cnt & 1) == 0)
		return (tmp[cnt / 2 - 1] + tmp[cnt / 2] + 1) / 2;
	return tmp[cnt / 2];
}

//成品级心率平稳滤波：严格40~200限幅 + 连续一致锁定 + 跳变确认 + 5点中值 + 限速EMA + 滞回防抖
static void hr_filter_update(int32_t raw_hr, int8_t raw_ok)
{
	int32_t med, spread, cur_hr, ad, diff_x16, step;
	uint8_t k;

	if(!raw_ok || raw_hr < HR_MIN || raw_hr > HR_MAX)
	{
		if(hr_lock_flag)
		{
			hr_miss_cnt++;
			if(hr_miss_cnt > MISS_HOLD_MAX)
			{
				hr_lock_flag = 0;
				hr_hist_cnt = 0;
				hr_jump_cnt = 0;
				hr_val = INVALID_VAL;
				hr_valid_flag = 0;
			}
		}
		else
		{
			hr_val = INVALID_VAL;
			hr_valid_flag = 0;
		}
		return;
	}

	hr_miss_cnt = 0;

	if(hr_lock_flag == 0)
	{
		//起测锁定阶段：先采集2~5次有效值，确认读数一致后再解锁显示
		hr_hist[hr_hist_idx] = raw_hr;
		hr_hist_idx = (uint8_t)((hr_hist_idx + 1) % HIST_LEN);
		if(hr_hist_cnt < HIST_LEN)
			hr_hist_cnt++;

		if(hr_hist_cnt >= 2)
		{
			med = get_median(hr_hist, hr_hist_cnt, &spread);
			if((hr_hist_cnt == 2 && spread <= 10) ||
			   (hr_hist_cnt >= 3 && spread <= 16))
			{
				for(k = 0; k < HIST_LEN; k++)
				{
					hr_hist[k] = med;
				}
				hr_hist_cnt = HIST_LEN;
				hr_hist_idx = 0;
				hr_ema_x16 = med * 16;
				hr_val = med;
				hr_valid_flag = 1;
				hr_lock_flag = 1;
				hr_jump_cnt = 0;
			}
		}
		return;
	}

	//平稳跟踪阶段：拒绝单次/偶发大幅跳变，连续3次确认真实变化才入队(未确认时仍保持向当前中值平滑)
	med = get_median(hr_hist, hr_hist_cnt, &spread);
	cur_hr = med;
	ad = (raw_hr >= cur_hr) ? (raw_hr - cur_hr) : (cur_hr - raw_hr);
	if(ad > 20)
	{
		hr_jump_cnt++;
		if(hr_jump_cnt >= 3)
		{
			hr_jump_cnt = 0;
			for(k = 0; k < 3; k++)
			{
				hr_hist[hr_hist_idx] = raw_hr;
				hr_hist_idx = (uint8_t)((hr_hist_idx + 1) % HIST_LEN);
			}
		}
	}
	else
	{
		hr_jump_cnt = 0;
		hr_hist[hr_hist_idx] = raw_hr;
		hr_hist_idx = (uint8_t)((hr_hist_idx + 1) % HIST_LEN);
	}

	med = get_median(hr_hist, hr_hist_cnt, &spread);
	diff_x16 = med * 16 - hr_ema_x16;

	//死区微调 + 定点EMA(alpha=0.25) + 变化速率限幅(最大±3 BPM/s)
	if(diff_x16 > -4 && diff_x16 < 4)
		step = 0;
	else if(diff_x16 >= 4 && diff_x16 <= 12)
		step = 1;
	else if(diff_x16 <= -4 && diff_x16 >= -12)
		step = -1;
	else
		step = diff_x16 / 4;

	if(step > 48) step = 48;
	if(step < -48) step = -48;
	hr_ema_x16 += step;

	//施密特滞回防抖(±0.69 BPM)，消除整数边界来回跳字
	if((hr_ema_x16 - hr_val * 16) >= 11 || (hr_val * 16 - hr_ema_x16) >= 11)
	{
		hr_val = (hr_ema_x16 + 8) / 16;
	}
	if(hr_val < HR_MIN) hr_val = HR_MIN;
	if(hr_val > HR_MAX) hr_val = HR_MAX;
	hr_valid_flag = 1;
}

//成品级血氧平稳滤波：严格90~100限幅 + 连续一致锁定 + 跳变确认 + 5点中值 + 限速EMA(±1%/s) + 滞回防抖
static void spo2_filter_update(int32_t raw_spo2, int8_t raw_ok)
{
	int32_t med, spread, cur_sp, ad, diff_x16, step;
	uint8_t k;

	if(!raw_ok || raw_spo2 < SPO2_MIN || raw_spo2 > SPO2_MAX)
	{
		if(spo2_lock_flag)
		{
			spo2_miss_cnt++;
			if(spo2_miss_cnt > MISS_HOLD_MAX)
			{
				spo2_lock_flag = 0;
				spo2_hist_cnt = 0;
				spo2_jump_cnt = 0;
				spo2_val = INVALID_VAL;
				spo2_valid_flag = 0;
			}
		}
		else
		{
			spo2_val = INVALID_VAL;
			spo2_valid_flag = 0;
		}
		return;
	}

	spo2_miss_cnt = 0;

	if(spo2_lock_flag == 0)
	{
		spo2_hist[spo2_hist_idx] = raw_spo2;
		spo2_hist_idx = (uint8_t)((spo2_hist_idx + 1) % HIST_LEN);
		if(spo2_hist_cnt < HIST_LEN)
			spo2_hist_cnt++;

		if(spo2_hist_cnt >= 2)
		{
			med = get_median(spo2_hist, spo2_hist_cnt, &spread);
			if(spread <= 3)
			{
				for(k = 0; k < HIST_LEN; k++)
				{
					spo2_hist[k] = med;
				}
				spo2_hist_cnt = HIST_LEN;
				spo2_hist_idx = 0;
				spo2_ema_x16 = med * 16;
				spo2_val = med;
				spo2_valid_flag = 1;
				spo2_lock_flag = 1;
				spo2_jump_cnt = 0;
			}
		}
		return;
	}

	med = get_median(spo2_hist, spo2_hist_cnt, &spread);
	cur_sp = med;
	ad = (raw_spo2 >= cur_sp) ? (raw_spo2 - cur_sp) : (cur_sp - raw_spo2);
	if(ad > 3)
	{
		spo2_jump_cnt++;
		if(spo2_jump_cnt >= 3)
		{
			spo2_jump_cnt = 0;
			for(k = 0; k < 3; k++)
			{
				spo2_hist[spo2_hist_idx] = raw_spo2;
				spo2_hist_idx = (uint8_t)((spo2_hist_idx + 1) % HIST_LEN);
			}
		}
	}
	else
	{
		spo2_jump_cnt = 0;
		spo2_hist[spo2_hist_idx] = raw_spo2;
		spo2_hist_idx = (uint8_t)((spo2_hist_idx + 1) % HIST_LEN);
	}

	med = get_median(spo2_hist, spo2_hist_cnt, &spread);
	diff_x16 = med * 16 - spo2_ema_x16;

	if(diff_x16 > -4 && diff_x16 < 4)
		step = 0;
	else if(diff_x16 >= 4 && diff_x16 <= 12)
		step = 1;
	else if(diff_x16 <= -4 && diff_x16 >= -12)
		step = -1;
	else
		step = diff_x16 / 5;

	if(step > 16) step = 16;
	if(step < -16) step = -16;
	spo2_ema_x16 += step;

	if((spo2_ema_x16 - spo2_val * 16) >= 11 || (spo2_val * 16 - spo2_ema_x16) >= 11)
	{
		spo2_val = (spo2_ema_x16 + 8) / 16;
	}
	if(spo2_val < SPO2_MIN) spo2_val = SPO2_MIN;
	if(spo2_val > SPO2_MAX) spo2_val = SPO2_MAX;
	spo2_valid_flag = 1;
}

//上电预热：先采满500点(5秒)并完成首轮平稳计算
void data_warmup(void)
{
	int32_t raw_spo2 = INVALID_VAL, raw_hr = INVALID_VAL;
	int8_t raw_spo2_ok = 0, raw_hr_ok = 0;

	red_min = 0x3FFFFUL;
	red_max = 0;
	ir_min = 0x3FFFFUL;
	ir_max = 0;
	finger_on_cnt = 0;
	finger_off_cnt = 0;
	vital_reset();

	if(oled_ok_flag)
	{
		oled_draw_warmup(0);
		oled_refresh();
	}

	uint8_t warm_page = 8;
	for(int i = 0; i < BUF_SIZE; i++)
	{
		if(max30102_wait_sample(SAMPLE_TIMEOUT) == HAL_OK)
		{
			if(max30102_read_fifo(&red_buf[i], &ir_buf[i]) != HAL_OK)
			{
				red_buf[i] = 0;
				ir_buf[i] = 0;
			}
		}
		else
		{
			red_buf[i] = 0;
			ir_buf[i] = 0;
		}

		if(max30102_finger_check(ir_buf[i], FINGER_TH))
			finger_on_cnt++;
		else
			finger_on_cnt = 0;

		if(red_min > red_buf[i]) red_min = red_buf[i];
		if(red_max < red_buf[i]) red_max = red_buf[i];
		if(ir_min > ir_buf[i]) ir_min = ir_buf[i];
		if(ir_max < ir_buf[i]) ir_max = ir_buf[i];

		printf("red=%lu, ir=%lu\r\n", (unsigned long)red_buf[i], (unsigned long)ir_buf[i]);

		//每12点(120ms)推进一帧双校徽线条动画，每10ms只刷1页不阻塞采样
		if(oled_ok_flag)
		{
			if(((i % 12) == 0 || i == 430) && warm_page >= 8)
			{
				oled_draw_warmup(i);
				warm_page = 0;
			}
			if(warm_page < 8)
			{
				oled_refresh_page(warm_page);
				warm_page++;
			}
		}
	}

	//若预热期间手指持续贴合，送入首轮滤波种子(再等1秒二次确认后锁定显示)
	finger_flag = (finger_on_cnt >= FINGER_BACKFILL) ? 1 : 0;
	if(finger_on_cnt >= FINGER_SETTLE_PT)
	{
		spo2_calc(ir_buf, BUF_SIZE, red_buf, &raw_spo2, &raw_spo2_ok, &raw_hr, &raw_hr_ok);
		spo2_filter_update(raw_spo2, raw_spo2_ok);
		hr_filter_update(raw_hr, raw_hr_ok);
	}
	disp_spo2 = spo2_val;
	disp_hr = hr_val;
	disp_spo2_flag = spo2_valid_flag;
	disp_hr_flag = hr_valid_flag;

	//左移100点并刷新前400点极值，准备进入DATA界面
	buf_shift();
	buf_idx = BUF_SIZE - SAMPLE_FS;
	oled_flag = UI_DATA_MENU;
	sel_flag = 0;
	oled_draw_flag = 1;
	oled_page_idx = 8;
}

//滑动窗口左移100点(丢弃最旧1秒)，同时统计前400点红光与红外极值
void buf_shift(void)
{
	red_min = 0x3FFFFUL;
	red_max = 0;
	ir_min = 0x3FFFFUL;
	ir_max = 0;

	for(int i = SAMPLE_FS; i < BUF_SIZE; i++)
	{
		red_buf[i - SAMPLE_FS] = red_buf[i];
		ir_buf[i - SAMPLE_FS] = ir_buf[i];

		if(red_min > red_buf[i - SAMPLE_FS]) red_min = red_buf[i - SAMPLE_FS];
		if(red_max < red_buf[i - SAMPLE_FS]) red_max = red_buf[i - SAMPLE_FS];
		if(ir_min > ir_buf[i - SAMPLE_FS]) ir_min = ir_buf[i - SAMPLE_FS];
		if(ir_max < ir_buf[i - SAMPLE_FS]) ir_max = ir_buf[i - SAMPLE_FS];
	}
}

//单点数据采集、手指检测与全屏波形入队(100Hz，每10ms执行一次)
void data_proc(void)
{
	red_old = red_buf[buf_idx - 1];

	if(max30102_wait_sample(SAMPLE_TIMEOUT) == HAL_OK)
	{
		if(max30102_read_fifo(&red_val, &ir_val) != HAL_OK)
		{
			red_val = 0;
			ir_val = 0;
		}
		timeout_cnt = 0;
	}
	else
	{
		//超时保护：沿用上一采样值，连续3次置报错标志
		red_val = red_buf[buf_idx - 1];
		ir_val = ir_buf[buf_idx - 1];
		timeout_cnt++;
		if(timeout_cnt >= 3)
		{
			err_flag = 1;
			timeout_cnt = 0;
		}
	}

	red_buf[buf_idx] = red_val;
	ir_buf[buf_idx] = ir_val;
	buf_idx++;

	finger_flag = max30102_finger_check(ir_val, FINGER_TH);
	if(finger_flag)
	{
		finger_off_cnt = 0;
		if(finger_on_cnt < 60000)
			finger_on_cnt++;

		//放上手指0.4秒后，用当前直流回填历史无指数据，消除1000->120000台阶冲击
		if(finger_on_cnt == FINGER_BACKFILL)
		{
			for(uint16_t k = 0; k < buf_idx; k++)
			{
				red_buf[k] = red_val;
				ir_buf[k] = ir_val;
			}
			red_min = red_val;
			red_max = red_val;
			ir_min = ir_val;
			ir_max = ir_val;
		}
	}
	else
	{
		//离指持续0.3秒后清空所有滤波状态，避免瞬间抖动误重置
		if(finger_off_cnt < 250)
			finger_off_cnt++;
		if(finger_off_cnt >= FINGER_LOSS_PT)
		{
			finger_on_cnt = 0;
			if(hr_lock_flag || spo2_lock_flag || hr_hist_cnt > 0 || spo2_hist_cnt > 0)
			{
				vital_reset();
				oled_draw_flag = 1;
			}
		}
	}

	if(hold_flag == 0)
	{
		disp_red = red_val;
		disp_ir = ir_val;
	}

	//每2点(50Hz)推入1个像素点到波形缓冲(Y范围14~60，共47像素高)
	if(hold_flag == 0)
	{
		wave_div++;
		if(wave_div >= 2)
		{
			wave_div = 0;
			uint32_t sig = (wave_mode == 0) ? red_val : ir_val;
			uint32_t s_min = (wave_mode == 0) ? red_min : ir_min;
			uint32_t s_max = (wave_mode == 0) ? red_max : ir_max;
			uint32_t span = (s_max > s_min) ? (s_max - s_min) : 1;
			int32_t y_pos = 37;

			if(finger_flag)
			{
				int32_t norm = (int32_t)(((int64_t)((int32_t)sig - (int32_t)s_min) * 44) / (int32_t)span);
				if(norm < 0) norm = 0;
				if(norm > 44) norm = 44;
				y_pos = 59 - norm;
			}

			memmove(&wave_buf[0], &wave_buf[1], sizeof(wave_buf) - 1);
			wave_buf[sizeof(wave_buf) - 1] = (uint8_t)y_pos;
		}
	}
}

//每采满100个新点(1秒)计算一次心率血氧、平稳滤波、更新极值统计并滑动窗口
void spo2_proc(void)
{
	if(buf_idx >= BUF_SIZE)
	{
		int32_t raw_spo2 = INVALID_VAL, raw_hr = INVALID_VAL;
		int8_t raw_spo2_ok = 0, raw_hr_ok = 0;

		if(finger_flag && finger_on_cnt >= FINGER_SETTLE_PT)
		{
			spo2_calc(ir_buf, BUF_SIZE, red_buf, &raw_spo2, &raw_spo2_ok, &raw_hr, &raw_hr_ok);
			spo2_filter_update(raw_spo2, raw_spo2_ok);
			hr_filter_update(raw_hr, raw_hr_ok);
		}
		else if(finger_flag == 0)
		{
			vital_reset();
			printf("WARN: no finger detected (ir too low)\r\n");
		}
		else
		{
			//放指初期稳定阶段(前2.5秒)，暂不输出未稳定的异常数字
			hr_val = INVALID_VAL;
			hr_valid_flag = 0;
			spo2_val = INVALID_VAL;
			spo2_valid_flag = 0;
		}

		//未冻结时更新显示缓存
		if(hold_flag == 0)
		{
			disp_spo2 = spo2_val;
			disp_hr = hr_val;
			disp_spo2_flag = spo2_valid_flag;
			disp_hr_flag = hr_valid_flag;
		}

		//记录有手指且结果落在有效区间(SpO2 90~100, HR 40~200)的历史极值
		if(finger_flag)
		{
			uint8_t updated = 0;
			if(spo2_valid_flag && spo2_val >= SPO2_MIN && spo2_val <= SPO2_MAX)
			{
				if(spo2_val < spo2_rec_min) spo2_rec_min = spo2_val;
				if(spo2_val > spo2_rec_max) spo2_rec_max = spo2_val;
				updated = 1;
			}
			if(hr_valid_flag && hr_val >= HR_MIN && hr_val <= HR_MAX)
			{
				if(hr_val < hr_rec_min) hr_rec_min = hr_val;
				if(hr_val > hr_rec_max) hr_rec_max = hr_val;
				updated = 1;
			}
			if(updated && rec_cnt < 9999)
				rec_cnt++;
		}

		buf_shift();
		buf_idx = BUF_SIZE - SAMPLE_FS;
		oled_draw_flag = 1;
	}
}

//按键2长按确认：根据当前界面进入子界面或执行操作
static void key_exec_long(void)
{
	if(oled_flag == UI_DATA_MENU)
	{
		//DATA主菜单：按光标sel_flag进入对应子界面
		hold_flag = 0;
		if(sel_flag == 0)
		{
			oled_flag = UI_RESULT;
		}
		else if(sel_flag == 1)
		{
			oled_flag = UI_WAVE_MENU;
			sel_flag = wave_mode;
		}
		else if(sel_flag == 2)
		{
			oled_flag = UI_RAW;
		}
		else
		{
			oled_flag = UI_RECORD;
		}
	}
	else if(oled_flag == UI_WAVE_MENU)
	{
		//波形选择二级菜单：确认所选通道并进入全屏波形
		wave_mode = sel_flag;
		hold_flag = 0;
		memset(wave_buf, 37, sizeof(wave_buf));
		oled_flag = UI_WAVE_SHOW;
	}
	else if(oled_flag == UI_PARA)
	{
		//PARA参数界面：修改选中的下位机参数
		if(sel_flag == 0)
		{
			led_level = (uint8_t)((led_level + 1) % 4);
			max30102_set_led_pa(led_pa_tab[led_level]);
		}
		else
		{
			uart_mode = !uart_mode;
		}
	}
	else if(oled_flag == UI_RESULT || oled_flag == UI_WAVE_SHOW || oled_flag == UI_RAW)
	{
		//结果/波形/原始数据子界面：长按按键2冻结或恢复画面
		hold_flag = !hold_flag;
		if(hold_flag == 0)
		{
			disp_spo2 = spo2_val;
			disp_hr = hr_val;
			disp_spo2_flag = spo2_valid_flag;
			disp_hr_flag = hr_valid_flag;
		}
	}
	else if(oled_flag == UI_RECORD)
	{
		//统计子界面：长按按键2清零历史极值
		spo2_rec_min = 999;
		spo2_rec_max = 0;
		hr_rec_min = 999;
		hr_rec_max = 0;
		rec_cnt = 0;
	}
	else if(oled_flag == UI_AUTHOR)
	{
		//作者Logo照片界面：长按按键2切换照片黑白反色
		photo_inv = !photo_inv;
	}
	oled_draw_flag = 1;
}

//按键扫描(PB12=按键1, PB13=按键2, 软件下拉, 按下为高电平)
uint8_t key_scan(void)
{
	if(HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_12) == GPIO_PIN_SET)
		return 1;
	if(HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_13) == GPIO_PIN_SET)
		return 2;
	return 0;
}

//按键状态机(每10ms调用一次，无阻塞消抖)
//按键1短按：主界面间(DATA -> PARA -> LOGO)循环切换，子界面中返回上一级
//按键2短按：切换当前界面选项或照片；按键2长按(>=800ms)：进入/执行/反色
void key_proc(void)
{
	key_val = key_scan();
	key_down = key_val & (key_val ^ key_old);
	key_up = (uint8_t)(~key_val) & (key_val ^ key_old);
	key_old = key_val;

	if(key_down != 0)
	{
		key_time = HAL_GetTick();
		key_long_flag = 0;
	}

	//按键2按住满800ms立即触发长按执行
	if(key_val == 2 && key_long_flag == 0)
	{
		if((HAL_GetTick() - key_time) >= KEY_LONG_MS)
		{
			key_long_flag = 1;
			key_exec_long();
		}
	}

	//按键1松手判定短按
	if(key_up == 1 && key_long_flag == 0)
	{
		if((HAL_GetTick() - key_time) >= 10)
		{
			hold_flag = 0;
			if(oled_flag == UI_DATA_MENU)
			{
				oled_flag = UI_PARA;
				sel_flag = 0;
			}
			else if(oled_flag == UI_PARA)
			{
				oled_flag = UI_AUTHOR;
				sel_flag = 0;
			}
			else if(oled_flag == UI_AUTHOR)
			{
				oled_flag = UI_DATA_MENU;
				sel_flag = 0;
			}
			else if(oled_flag == UI_WAVE_SHOW)
			{
				//从全屏波形返回波形选择菜单
				oled_flag = UI_WAVE_MENU;
				sel_flag = wave_mode;
			}
			else
			{
				//从各子界面返回DATA主菜单
				oled_flag = UI_DATA_MENU;
				sel_flag = 0;
			}
			oled_draw_flag = 1;
		}
	}

	//按键2松手判定短按(切换选项/切照片)
	if(key_up == 2 && key_long_flag == 0)
	{
		if((HAL_GetTick() - key_time) >= 10)
		{
			if(oled_flag == UI_DATA_MENU)
			{
				sel_flag = (uint8_t)((sel_flag + 1) % 4);
			}
			else if(oled_flag == UI_PARA || oled_flag == UI_WAVE_MENU)
			{
				sel_flag = (uint8_t)((sel_flag + 1) % 2);
			}
			else if(oled_flag == UI_AUTHOR)
			{
				photo_idx = (uint8_t)((photo_idx + 1) % PHOTO_CNT);
			}
			else if(oled_flag == UI_WAVE_SHOW)
			{
				//在全屏波形界面短按按键2也可直接切换RED/IR
				wave_mode = !wave_mode;
				memset(wave_buf, 37, sizeof(wave_buf));
			}
			oled_draw_flag = 1;
		}
	}
}

//绘制当前界面的OLED显存
void oled_show(void)
{
	oled_clear_buf();

	if(oled_flag == UI_DATA_MENU)
	{
		//主界面1：DATA功能菜单(4个清爽圆角选项)
		oled_draw_header("DATA", "1/3");
		oled_draw_menu_row(13, 11, "1. Result",   (sel_flag == 0));
		oled_draw_menu_row(26, 11, "2. Waveform", (sel_flag == 1));
		oled_draw_menu_row(39, 11, "3. Raw ADC",  (sel_flag == 2));
		oled_draw_menu_row(52, 11, "4. Record",   (sel_flag == 3));
	}
	else if(oled_flag == UI_PARA)
	{
		//主界面2：PARA下位机参数界面(手指状态、传感器、电流、串口)
		oled_draw_header("PARA", "2/3");

		sprintf(oled_text, "Finger : %-3s   100Hz", finger_flag ? "YES" : "NO");
		oled_show_str(4, 14, oled_text, 8, 1);

		sprintf(oled_text, "Sensor : 0x%02X  %s", part_id, (part_id == MAX30102_ID) ? "OK" : "ERR");
		oled_show_str(4, 26, oled_text, 8, 1);

		oled_draw_hline_dot(4, 123, 37);

		sprintf(oled_text, "LED  : %s", led_pa_str[led_level]);
		oled_draw_menu_row(40, 11, oled_text, (sel_flag == 0));

		sprintf(oled_text, "UART : %s 115200", (uart_mode == 0) ? "KV " : "CSV");
		oled_draw_menu_row(52, 11, oled_text, (sel_flag == 1));
	}
	else if(oled_flag == UI_AUTHOR)
	{
		//主界面3：作者Logo照片墙(左64x64全高照片 + 右侧标题/页码点，K2短按切图/长按反色)
		static const char *photo_title[PHOTO_CNT] = {"JUST", "OCEAN", "AUTHOR"};
		static const char *photo_sub[PHOTO_CNT]   = {"Est. 1933", "College", "Creator"};
		uint8_t idx = (photo_idx < PHOTO_CNT) ? photo_idx : 0;
		uint8_t tlen = (uint8_t)strlen(photo_title[idx]);
		uint8_t slen = (uint8_t)strlen(photo_sub[idx]);
		uint8_t tx = (uint8_t)(68 + (60 - tlen * 8) / 2);
		uint8_t sx = (uint8_t)(68 + (60 - slen * 6) / 2);

		oled_draw_bitmap(0, 0, PHOTO_W, PHOTO_H, author_photos[idx], photo_inv);
		oled_draw_line(65, 2, 65, 61, 1);

		oled_show_str(69, 1, "LOGO", 8, 1);
		oled_show_str(108, 1, "3/3", 8, 1);
		oled_draw_line(68, 10, 126, 10, 1);

		oled_show_str(tx, 16, photo_title[idx], 16, 1);
		oled_show_str(sx, 35, photo_sub[idx], 8, 1);

		//底部3点照片进度指示
		for(uint8_t d = 0; d < PHOTO_CNT; d++)
		{
			uint8_t dx = (uint8_t)(83 + d * 12);
			if(d == idx)
				oled_fill_rect(dx, 47, 5, 4, 1);
			else
				oled_draw_rect(dx, 47, 5, 4, 1);
		}
		oled_show_str(76, 55, "K2:Next", 8, 1);
	}
	else if(oled_flag == UI_RESULT)
	{
		//子界面1：整屏大字显示血氧(90~100%)与心率(40~200bpm)
		uint8_t sp_show = (disp_spo2_flag && disp_spo2 >= SPO2_MIN && disp_spo2 <= SPO2_MAX) ? 1 : 0;
		uint8_t hr_show = (disp_hr_flag && disp_hr >= HR_MIN && disp_hr <= HR_MAX) ? 1 : 0;
		const char *tag = hold_flag ? "HOLD" : (!finger_flag ? "NO FG" : ((sp_show || hr_show) ? "RUN" : "CALC"));
		oled_draw_header("RESULT", tag);

		oled_show_str(4, 16, "SpO2", 16, 1);
		if(sp_show)
			sprintf(oled_text, "%3ld %%", (long)disp_spo2);
		else
			sprintf(oled_text, " -- %%");
		oled_show_str(76, 16, oled_text, 16, 1);

		oled_draw_hline_dot(4, 123, 37);

		oled_draw_heart(4, 46, (finger_flag && led_bright < 120) ? 1 : 0);
		oled_show_str(18, 42, "HR", 16, 1);
		if(hr_show)
			sprintf(oled_text, "%3ld bpm", (long)disp_hr);
		else
			sprintf(oled_text, " -- bpm");
		oled_show_str(64, 42, oled_text, 16, 1);
	}
	else if(oled_flag == UI_WAVE_MENU)
	{
		//子界面2：波形通道选择菜单
		oled_draw_header("WAVEFORM", "K1:Back");
		oled_draw_menu_row(18, 15, "1. RED Wave 660nm", (sel_flag == 0));
		oled_draw_menu_row(39, 15, "2. IR  Wave 880nm", (sel_flag == 1));
	}
	else if(oled_flag == UI_WAVE_SHOW)
	{
		//三级界面：全屏49px高清实时PPG大波形
		const char *ch_title = (wave_mode == 0) ? "RED 660nm" : "IR 880nm";
		if(hold_flag)
			sprintf(oled_text, "HOLD");
		else if(disp_hr_flag && disp_hr >= HR_MIN && disp_hr <= HR_MAX)
			sprintf(oled_text, "HR:%ld", (long)disp_hr);
		else
			sprintf(oled_text, "HR:--");
		oled_draw_header(ch_title, oled_text);

		oled_draw_rect(0, 10, 128, 54, 1);
		if(finger_flag)
		{
			oled_draw_hline_dot(3, 124, 37);
			for(uint8_t i = 1; i < sizeof(wave_buf); i++)
			{
				oled_draw_line((uint8_t)(i + 1), wave_buf[i - 1], (uint8_t)(i + 2), wave_buf[i], 1);
			}
		}
		else
		{
			oled_show_str(16, 33, "No Finger Signal", 8, 1);
		}
	}
	else if(oled_flag == UI_RAW)
	{
		//子界面3：原始18位红光/红外ADC数值
		oled_draw_header("RAW ADC", hold_flag ? "HOLD" : "18-bit");

		sprintf(oled_text, "RED:%7lu", (unsigned long)disp_red);
		oled_show_str(6, 16, oled_text, 16, 1);

		sprintf(oled_text, "IR :%7lu", (unsigned long)disp_ir);
		oled_show_str(6, 35, oled_text, 16, 1);

		sprintf(oled_text, "PP:%-5lu  Finger:%-3s", (unsigned long)(red_max - red_min), finger_flag ? "YES" : "NO");
		oled_show_str(4, 55, oled_text, 8, 1);
	}
	else
	{
		//子界面4：历史测量极值统计(长按按键2清零)
		oled_draw_header("RECORD", "K2H:Clr");

		oled_show_str(4, 15, "Item    Min     Max", 8, 1);
		oled_draw_hline_dot(4, 123, 25);

		if(spo2_rec_max > 0)
			sprintf(oled_text, "SpO2   %3ld%%    %3ld%%", (long)spo2_rec_min, (long)spo2_rec_max);
		else
			sprintf(oled_text, "SpO2    --      -- ");
		oled_show_str(4, 30, oled_text, 8, 1);

		if(hr_rec_max > 0)
			sprintf(oled_text, "HR     %3ld     %3ld ", (long)hr_rec_min, (long)hr_rec_max);
		else
			sprintf(oled_text, "HR      --      -- ");
		oled_show_str(4, 42, oled_text, 8, 1);

		sprintf(oled_text, "Valid Count : %u", (unsigned int)rec_cnt);
		oled_show_str(4, 55, oled_text, 8, 1);
	}
}

//OLED分时调度(每200ms重绘显存，每10ms只发1页=2.9ms，绝不拖慢100Hz采样)
void oled_proc(void)
{
	if(oled_ok_flag == 0)
		return;

	oled_tick_cnt++;
	if(oled_tick_cnt >= 20)
	{
		oled_tick_cnt = 0;
		oled_draw_flag = 1;
	}

	if(oled_draw_flag && oled_page_idx >= 8)
	{
		oled_show();
		oled_draw_flag = 0;
		oled_page_idx = 0;
	}

	if(oled_page_idx < 8)
	{
		oled_refresh_page(oled_page_idx);
		oled_page_idx++;
	}
}

//串口打印开机自检信息(供上位机提取PartID)
void uart_banner(void)
{
	HAL_Delay(50);
	printf("\r\n======================================\r\n");
	printf(" STM32F103C8T6 + MAX30102 SpO2 / HR\r\n");
	printf(" UART1 115200 8-N-1\r\n");
	printf(" PartID = 0x%02X\r\n", part_id);
	if(part_id != MAX30102_ID)
		printf(" WARNING: PartID should be 0x15, check wiring!\r\n");
	else
		printf(" MAX30102 OK, PartID=0x15\r\n");
	printf("======================================\r\n");
	printf("red,ir,hr,hr_valid,spo2,spo2_valid,finger\r\n");
}

//串口数据上报与超时报错(支持在PARA界面切换KV/CSV格式，上位机均原生兼容)
void uart_proc(void)
{
	if(err_flag == 1)
	{
		err_flag = 0;
		printf("ERR: MAX30102 no data, check I2C/INT\r\n");
	}

	if(uart_mode == 0)
	{
		printf("red=%lu, ir=%lu, HR=%ld, HRvalid=%d, SpO2=%ld, SPO2Valid=%d, finger=%d\r\n",
			(unsigned long)red_val, (unsigned long)ir_val,
			(long)hr_val, (int)hr_valid_flag,
			(long)spo2_val, (int)spo2_valid_flag,
			(int)finger_flag);
	}
	else
	{
		printf("%lu,%lu,%ld,%d,%ld,%d,%d\r\n",
			(unsigned long)red_val, (unsigned long)ir_val,
			(long)hr_val, (int)hr_valid_flag,
			(long)spo2_val, (int)spo2_valid_flag,
			(int)finger_flag);
	}
}

//控制PC13板载LED(低电平点亮)：mode=1亮, mode=0灭
void led_show(uint8_t mode)
{
	if(mode)
		HAL_GPIO_WritePin(LED_HEARTBEAT_GPIO_Port, LED_HEARTBEAT_Pin, GPIO_PIN_RESET);
	else
		HAL_GPIO_WritePin(LED_HEARTBEAT_GPIO_Port, LED_HEARTBEAT_Pin, GPIO_PIN_SET);
}

void led_off(void)
{
	led_show(0);
}

//心跳指示灯动态闪烁处理
void led_proc(void)
{
	int32_t diff;
	int32_t range = (int32_t)(red_max - red_min);
	if(range <= 0)
		range = 1;

	if(red_val > red_old)
	{
		diff = (int32_t)(red_val - red_old);
		led_bright -= (diff * 255) / range;
		if(led_bright < 0)
			led_bright = 0;
	}
	else
	{
		diff = (int32_t)(red_old - red_val);
		led_bright += (diff * 255) / range;
		if(led_bright > 255)
			led_bright = 255;
	}

	//led_bright越小越接近波峰，点亮LED
	if(led_bright < 120)
		led_show(1);
	else
		led_show(0);
}

//printf串口重定向(Keil需勾选Use MicroLIB)
int fputc(int ch, FILE *f)
{
	(void)f;
	HAL_UART_Transmit(&huart1, (uint8_t *)&ch, 1, 50);
	return ch;
}
