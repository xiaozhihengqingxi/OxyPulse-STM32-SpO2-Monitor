#ifndef __SPO2_H__
#define __SPO2_H__

//采样与算法窗口参数
#define SAMPLE_FS       100                 //采样率 100Hz
#define BUF_SIZE        (SAMPLE_FS * 5)     //5秒滑动窗口(500点)
#define PEAK_MAX        20                  //5秒内最大波峰数(200BPM最多17拍)
#define PEAK_RAW_MAX    64                  //粗找峰临时上限(防毛刺占满漏掉真峰)
#define MA4_LEN         4                   //4点滑动平均长度
#define HAMM_LEN        5                   //5点汉明窗长度

//生理有效范围约束(超出范围一律判无效不显示)
#define HR_MIN          40                  //有效心率下限(BPM)
#define HR_MAX          200                 //有效心率上限(BPM)
#define SPO2_MIN        90                  //有效血氧下限(%)
#define SPO2_MAX        100                 //有效血氧上限(%)
#define RR_MIN_PT       30                  //最小脉搏间距(0.30s -> 200BPM)
#define RR_MAX_PT       150                 //最大脉搏间距(1.50s -> 40BPM)

#include "headfile.h"

void spo2_calc(uint32_t *ir_data, int32_t len, uint32_t *red_data,
               int32_t *spo2_out, int8_t *spo2_ok,
               int32_t *hr_out, int8_t *hr_ok);
void find_peaks(int32_t *locs, int32_t *cnt, int32_t *data,
                int32_t size, int32_t min_h, int32_t min_dist, int32_t max_cnt);
void find_peaks_above(int32_t *locs, int32_t *cnt, int32_t *data,
                      int32_t size, int32_t min_h);
void remove_close_peaks(int32_t *locs, int32_t *cnt, int32_t *data, int32_t min_dist);
void sort_ascend(int32_t *arr, int32_t size);
void sort_idx_descend(int32_t *data, int32_t *idx, int32_t size);

#endif
