#ifndef __FUN_H__
#define __FUN_H__

#include "headfile.h"

#define INVALID_VAL       (-999)    //心率/血氧无效占位值
#define FINGER_TH         30000UL   //手指检测红外阈值
#define SAMPLE_TIMEOUT    50U       //单点等待超时门限(ms)
#define KEY_LONG_MS       800U      //按键2长按判定时间(ms)

//成品级平稳滤波参数
#define HIST_LEN          5         //中值滑动历史窗长度
#define FINGER_BACKFILL   40U       //放指0.4秒后回填历史直流消台阶
#define FINGER_SETTLE_PT  250U      //放指2.5秒后开始进入平稳锁定
#define FINGER_LOSS_PT    30U       //离指0.3秒确认撤手并清空缓存
#define MISS_HOLD_MAX     6U        //短暂运动干扰保持原读数上限(6秒，覆盖5s滑动窗恢复期)

//OLED界面状态定义
#define UI_DATA_MENU      0         //主界面1：DATA菜单(1.结果 2.波形 3.原始值 4.统计)
#define UI_PARA           1         //主界面2：PARA下位机参数
#define UI_AUTHOR         2         //主界面3：作者Logo与照片墙(K2短按切图/长按反色)
#define UI_RESULT         3         //子界面：血氧与心率大字结果
#define UI_WAVE_MENU      4         //子界面：波形选择(RED / IR)
#define UI_WAVE_SHOW      5         //三级界面：全屏实时PPG大波形
#define UI_RAW            6         //子界面：原始红光/红外ADC数值
#define UI_RECORD         7         //子界面：测量极值统计

void led_init(void);
void led_show(uint8_t mode);
void led_off(void);
void led_proc(void);

uint8_t key_scan(void);
void key_proc(void);

void oled_start(void);
void oled_show(void);
void oled_proc(void);

void sensor_init(void);
void data_warmup(void);
void buf_shift(void);
void data_proc(void);
void spo2_proc(void);

void uart_banner(void);
void uart_proc(void);

#endif
