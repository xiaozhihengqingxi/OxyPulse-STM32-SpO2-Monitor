#include "spo2.h"

//5点汉明窗定点系数(总和=1146)
static const uint16_t hamm_win[HAMM_LEN] = {41, 276, 512, 276, 41};

//血氧预计算查找表(由 -45.060*R^2 + 30.354*R + 94.845 生成，下标为R*100)
static const uint8_t spo2_table[184] = {
	 95,  95,  95,  96,  96,  96,  97,  97,  97,  97,  97,  98,  98,  98,  98,  98,  99,  99,  99,  99,
	 99,  99,  99,  99, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100, 100,
	100, 100, 100, 100,  99,  99,  99,  99,  99,  99,  99,  99,  98,  98,  98,  98,  98,  98,  97,  97,
	 97,  97,  96,  96,  96,  96,  95,  95,  95,  94,  94,  94,  93,  93,  93,  92,  92,  92,  91,  91,
	 90,  90,  89,  89,  89,  88,  88,  87,  87,  86,  86,  85,  85,  84,  84,  83,  82,  82,  81,  81,
	 80,  80,  79,  78,  78,  77,  76,  76,  75,  74,  74,  73,  72,  72,  71,  70,  69,  69,  68,  67,
	 66,  66,  65,  64,  63,  62,  62,  61,  60,  59,  58,  57,  56,  56,  55,  54,  53,  52,  51,  50,
	 49,  48,  47,  46,  45,  44,  43,  42,  41,  40,  39,  38,  37,  36,  35,  34,  33,  31,  30,  29,
	 28,  27,  26,  25,  23,  22,  21,  20,  19,  17,  16,  15,  14,  12,  11,  10,   9,   7,   6,   5,
	  3,   2,   1
};

//算法内部工作缓冲(放静态区，避免撑爆STM32默认的1KB栈空间)
static int32_t ir_diff[BUF_SIZE - MA4_LEN];     //红外差分与汉明窗结果
static int32_t ir_work[BUF_SIZE];               //红外临时缓冲
static int32_t red_work[BUF_SIZE];              //红光临时缓冲
static int32_t peak_raw_locs[PEAK_RAW_MAX];     //粗找峰缓冲(防噪点截断真实波峰)

//心率与血氧核心计算函数(基于MAXREFDES117纯定点改进：抗重搏波+中位离群剔除+生理范围限幅)
void spo2_calc(uint32_t *ir_data, int32_t len, uint32_t *red_data,
               int32_t *spo2_out, int8_t *spo2_ok,
               int32_t *hr_out, int8_t *hr_ok)
{
	uint32_t ir_mean;
	int32_t i, k, m, sum;
	int32_t diff_len, th, peak_cnt, min_val;
	int32_t peak_locs[PEAK_MAX];
	int32_t valley_locs[PEAK_MAX];
	int32_t exact_valleys[PEAK_MAX];
	int32_t rr_buf[PEAK_MAX];
	int32_t rr_cnt, rr_med, rr_lo, rr_hi;
	int32_t inlier_sum, inlier_cnt, hr_est;
	int32_t valley_cnt;

	int32_t red_ac, ir_ac;
	int32_t red_dc_max, ir_dc_max;
	int32_t red_max_idx, ir_max_idx;
	int32_t ratio_buf[12], ratio_cnt, ratio_avg, mid_idx;
	int32_t nume, denom, spo2_est;

	*hr_out = -999;
	*hr_ok = 0;
	*spo2_out = -999;
	*spo2_ok = 0;

	//1.红外信号去直流均值
	ir_mean = 0;
	for(k = 0; k < len; k++)
	{
		ir_mean += ir_data[k];
	}
	ir_mean = ir_mean / (uint32_t)len;

	for(k = 0; k < len; k++)
	{
		ir_work[k] = (int32_t)(ir_data[k] - ir_mean);
	}

	//2.红外4点滑动平均(去除50Hz与高频毛刺)
	for(k = 0; k < BUF_SIZE - MA4_LEN; k++)
	{
		denom = ir_work[k] + ir_work[k + 1] + ir_work[k + 2] + ir_work[k + 3];
		ir_work[k] = denom / 4;
	}

	//3.一阶差分
	for(k = 0; k < BUF_SIZE - MA4_LEN - 1; k++)
	{
		ir_diff[k] = ir_work[k + 1] - ir_work[k];
	}

	//4.差分2点平滑
	for(k = 0; k < BUF_SIZE - MA4_LEN - 2; k++)
	{
		ir_diff[k] = (ir_diff[k] + ir_diff[k + 1]) / 2;
	}

	//5.5点汉明窗卷积并取负翻转(把原始波谷翻成波峰方便检测)
	diff_len = BUF_SIZE - HAMM_LEN - MA4_LEN - 2;
	for(i = 0; i < diff_len; i++)
	{
		sum = 0;
		for(k = i; k < i + HAMM_LEN; k++)
		{
			sum -= ir_diff[k] * (int32_t)hamm_win[k - i];
		}
		ir_diff[i] = sum / 1146;
	}

	//6.计算自适应阈值(平均绝对值适当抬高至1.3倍，抑制重搏波与小毛刺)
	th = 0;
	for(k = 0; k < diff_len; k++)
	{
		th += (ir_diff[k] > 0) ? ir_diff[k] : (0 - ir_diff[k]);
	}
	th = (th / diff_len) * 13 / 10;
	if(th < 2)
		th = 2;

	//7.找峰(最小间距设为RR_MIN_PT=30点=0.30s，彻底杜绝>200BPM伪峰与400+异常心率)
	{
		int32_t raw_cnt = 0;
		find_peaks_above(peak_raw_locs, &raw_cnt, ir_diff, diff_len, th);
		peak_cnt = raw_cnt;
		remove_close_peaks(peak_raw_locs, &peak_cnt, ir_diff, RR_MIN_PT);

		//高频抖动门控：若原始毛刺峰数量远超去重后的生理峰(如400+BPM高频震荡)，判定为运动噪声
		if(peak_cnt < 3 || raw_cnt > (peak_cnt * 2 + 2))
			return;

		if(peak_cnt > PEAK_MAX)
			peak_cnt = PEAK_MAX;
		for(k = 0; k < peak_cnt; k++)
		{
			peak_locs[k] = peak_raw_locs[k];
		}
	}

	//7.5 按主波幅值一致性二次剔除残留重搏波(保留>=次高峰42%的真收缩期主峰)
	if(peak_cnt >= 3)
	{
		int32_t amp_buf[PEAK_MAX];
		int32_t ref_amp, amp_th, keep_cnt = 0;
		for(k = 0; k < peak_cnt; k++)
		{
			amp_buf[k] = ir_diff[peak_locs[k]];
		}
		sort_ascend(amp_buf, peak_cnt);
		ref_amp = amp_buf[peak_cnt - 2];
		amp_th = (ref_amp * 42) / 100;
		for(k = 0; k < peak_cnt; k++)
		{
			if(ir_diff[peak_locs[k]] >= amp_th)
			{
				peak_locs[keep_cnt++] = peak_locs[k];
			}
		}
		peak_cnt = keep_cnt;
	}

	//局部剧烈运动门控：真脉搏应覆盖5秒窗至少2.4秒，若仅挤在局部短脉冲内则丢弃本次窗口
	if(peak_cnt < 3 || (peak_locs[peak_cnt - 1] - peak_locs[0]) < 240)
		return;

	//8.心率稳健估计算法：生理间距过滤(40~200BPM) -> 中位数 -> ±20%内点均值
	rr_cnt = 0;
	if(peak_cnt >= 3)
	{
		for(k = 1; k < peak_cnt; k++)
		{
			int32_t rr = peak_locs[k] - peak_locs[k - 1];
			if(rr >= RR_MIN_PT && rr <= RR_MAX_PT)
			{
				rr_buf[rr_cnt++] = rr;
			}
		}
	}

	if(rr_cnt >= 2)
	{
		sort_ascend(rr_buf, rr_cnt);
		if((rr_cnt & 1) == 0)
			rr_med = (rr_buf[rr_cnt / 2 - 1] + rr_buf[rr_cnt / 2]) / 2;
		else
			rr_med = rr_buf[rr_cnt / 2];

		//仅保留落在中位数±20%以内的一致心动周期，剔除漏检与运动伪差
		rr_lo = (rr_med * 80) / 100;
		rr_hi = (rr_med * 120) / 100;
		inlier_sum = 0;
		inlier_cnt = 0;
		for(k = 0; k < rr_cnt; k++)
		{
			if(rr_buf[k] >= rr_lo && rr_buf[k] <= rr_hi)
			{
				inlier_sum += rr_buf[k];
				inlier_cnt++;
			}
		}

		//至少一半以上周期一致才认为本次心率可信
		if(inlier_cnt >= 2 && (inlier_cnt * 2) >= rr_cnt && inlier_sum > 0)
		{
			hr_est = (6000 * inlier_cnt + inlier_sum / 2) / inlier_sum;
			if(hr_est >= HR_MIN && hr_est <= HR_MAX)
			{
				*hr_out = hr_est;
				*hr_ok = 1;
			}
		}
	}

	//补偿汉明窗中心偏移，还原粗略波谷下标
	for(k = 0; k < peak_cnt; k++)
	{
		valley_locs[k] = peak_locs[k] + HAMM_LEN / 2;
	}

	//9.重新载入未去直流的原始红光和红外数据
	for(k = 0; k < len; k++)
	{
		ir_work[k] = (int32_t)ir_data[k];
		red_work[k] = (int32_t)red_data[k];
	}

	//10.在粗谷位前后5点内搜索真实最低点
	valley_cnt = 0;
	for(k = 0; k < peak_cnt; k++)
	{
		m = valley_locs[k];
		min_val = 16777216;
		if(m + 5 < diff_len && m - 5 > 0)
		{
			int32_t found = 0;
			int32_t min_idx = 0;
			for(i = m - 5; i < m + 5; i++)
			{
				if(ir_work[i] < min_val)
				{
					min_val = ir_work[i];
					min_idx = i;
					found = 1;
				}
			}
			if(found && valley_cnt < PEAK_MAX)
			{
				exact_valleys[valley_cnt] = min_idx;
				valley_cnt++;
			}
		}
	}

	if(valley_cnt < 2)
		return;

	//11.红光与红外同步做4点滑动平均
	for(k = 0; k < BUF_SIZE - MA4_LEN; k++)
	{
		ir_work[k] = (ir_work[k] + ir_work[k + 1] + ir_work[k + 2] + ir_work[k + 3]) / 4;
		red_work[k] = (red_work[k] + red_work[k + 1] + red_work[k + 2] + red_work[k + 3]) / 4;
	}

	//12.逐有效心动周期计算光吸收比值 R*100
	ratio_avg = 0;
	ratio_cnt = 0;
	for(k = 0; k < 12; k++)
	{
		ratio_buf[k] = 0;
	}

	for(k = 0; k < valley_cnt; k++)
	{
		if(exact_valleys[k] >= BUF_SIZE - MA4_LEN)
			return;
	}

	for(k = 0; k < valley_cnt - 1; k++)
	{
		int32_t v0 = exact_valleys[k];
		int32_t v1 = exact_valleys[k + 1];
		red_dc_max = -16777216;
		ir_dc_max = -16777216;
		red_max_idx = 0;
		ir_max_idx = 0;

		if((v1 - v0) >= RR_MIN_PT && (v1 - v0) <= RR_MAX_PT)
		{
			//查找两谷之间的红光与红外最大值
			for(i = v0; i < v1; i++)
			{
				if(ir_work[i] > ir_dc_max)
				{
					ir_dc_max = ir_work[i];
					ir_max_idx = i;
				}
				if(red_work[i] > red_dc_max)
				{
					red_dc_max = red_work[i];
					red_max_idx = i;
				}
			}

			//两谷连线线性插值去基线，得到交流分量AC
			red_ac = (red_work[v1] - red_work[v0]) * (red_max_idx - v0);
			red_ac = red_work[v0] + red_ac / (v1 - v0);
			red_ac = red_work[red_max_idx] - red_ac;

			ir_ac = (ir_work[v1] - ir_work[v0]) * (ir_max_idx - v0);
			ir_ac = ir_work[v0] + ir_ac / (v1 - v0);
			ir_ac = ir_work[ir_max_idx] - ir_ac;

			//先右移7位防32位乘法溢出，再放大100倍
			if(red_ac > 0 && ir_ac > 0 && red_dc_max > 0 && ir_dc_max > 0)
			{
				nume = (red_ac * ir_dc_max) >> 7;
				denom = (ir_ac * red_dc_max) >> 7;

				if(denom > 0 && nume > 0 && ratio_cnt < 12)
				{
					int32_t r_cur = (nume * 100) / denom;
					if(r_cur > 2 && r_cur < 184)
					{
						ratio_buf[ratio_cnt++] = r_cur;
					}
				}
			}
		}
	}

	if(ratio_cnt < 1)
		return;

	//13.对各周期R值升序排序并取中位数
	sort_ascend(ratio_buf, ratio_cnt);
	mid_idx = ratio_cnt / 2;

	if(ratio_cnt >= 2 && (ratio_cnt & 1) == 0)
		ratio_avg = (ratio_buf[mid_idx - 1] + ratio_buf[mid_idx]) / 2;
	else
		ratio_avg = ratio_buf[mid_idx];

	//14.查表得出最终血氧百分比，并严格限制在90~100%有效范围内
	if(ratio_avg > 2 && ratio_avg < 184)
	{
		spo2_est = (int32_t)spo2_table[ratio_avg];
		if(spo2_est >= SPO2_MIN && spo2_est <= SPO2_MAX)
		{
			*spo2_out = spo2_est;
			*spo2_ok = 1;
		}
	}
}

//波峰检测入口：全窗超阈值找峰 -> 剔除过近伪峰 -> 限制峰数上限
void find_peaks(int32_t *locs, int32_t *cnt, int32_t *data,
                int32_t size, int32_t min_h, int32_t min_dist, int32_t max_cnt)
{
	int32_t raw_cnt = 0;
	int32_t k;

	find_peaks_above(peak_raw_locs, &raw_cnt, data, size, min_h);
	remove_close_peaks(peak_raw_locs, &raw_cnt, data, min_dist);
	if(raw_cnt > max_cnt)
		raw_cnt = max_cnt;

	for(k = 0; k < raw_cnt; k++)
	{
		locs[k] = peak_raw_locs[k];
	}
	*cnt = raw_cnt;
}

//查找所有高于门限min_h的局部极大值
void find_peaks_above(int32_t *locs, int32_t *cnt, int32_t *data,
                      int32_t size, int32_t min_h)
{
	int32_t i = 1;
	int32_t width;
	*cnt = 0;

	while(i < size - 1)
	{
		if(data[i] > min_h && data[i] > data[i - 1])
		{
			width = 1;
			while(i + width < size && data[i] == data[i + width])
			{
				width++;
			}
			if(i + width < size && data[i] > data[i + width] && (*cnt) < PEAK_RAW_MAX)
			{
				locs[(*cnt)++] = i;
				i += width + 1;
			}
			else
			{
				i += width;
			}
		}
		else
		{
			i++;
		}
	}
}

//剔除间距小于min_dist的次生小峰(保留更高的峰)
void remove_close_peaks(int32_t *locs, int32_t *cnt, int32_t *data, int32_t min_dist)
{
	int32_t i, j, old_cnt, dist;

	sort_idx_descend(data, locs, *cnt);

	for(i = 0; i < *cnt; i++)
	{
		old_cnt = *cnt;
		*cnt = i + 1;
		for(j = i + 1; j < old_cnt; j++)
		{
			dist = locs[j] - locs[i];
			if(dist >= min_dist || dist <= -min_dist)
			{
				locs[(*cnt)++] = locs[j];
			}
		}
	}

	sort_ascend(locs, *cnt);
}

//升序插入排序
void sort_ascend(int32_t *arr, int32_t size)
{
	int32_t i, j, temp;
	for(i = 1; i < size; i++)
	{
		temp = arr[i];
		for(j = i; j > 0 && temp < arr[j - 1]; j--)
		{
			arr[j] = arr[j - 1];
		}
		arr[j] = temp;
	}
}

//按data数值对下标数组idx做降序插入排序
void sort_idx_descend(int32_t *data, int32_t *idx, int32_t size)
{
	int32_t i, j, temp;
	for(i = 1; i < size; i++)
	{
		temp = idx[i];
		for(j = i; j > 0 && data[temp] > data[idx[j - 1]]; j--)
		{
			idx[j] = idx[j - 1];
		}
		idx[j] = temp;
	}
}
