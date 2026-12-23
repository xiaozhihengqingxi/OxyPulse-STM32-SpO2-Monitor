#ifndef __OLED_H__
#define __OLED_H__

#include "headfile.h"

//1.3寸OLED(SH1106) I2C配置：与MAX30102共用I2C1(PB6/PB7)，地址不冲突
#define OLED_ADDR       0x78            //7位地址0x3C左移1位得0x78
#define OLED_WIDTH      128             //可视宽度128像素
#define OLED_HEIGHT     64              //可视高度64像素(8页)
#define OLED_COL_OFFSET 2               //SH1106内部132列，可视区从第2列开始

HAL_StatusTypeDef oled_init(void);
void oled_write_cmd(uint8_t cmd);
void oled_display_on(uint8_t on);
void oled_color_turn(uint8_t inv);
void oled_display_flip(uint8_t flip);

void oled_clear_buf(void);
void oled_clear(void);
void oled_refresh_page(uint8_t page);
void oled_refresh(void);

void oled_draw_point(uint8_t x, uint8_t y, uint8_t color);
void oled_draw_line(uint8_t x1, uint8_t y1, uint8_t x2, uint8_t y2, uint8_t color);
void oled_draw_hline_dot(uint8_t x1, uint8_t x2, uint8_t y);
void oled_draw_rect(uint8_t x, uint8_t y, uint8_t w, uint8_t h, uint8_t color);
void oled_fill_rect(uint8_t x, uint8_t y, uint8_t w, uint8_t h, uint8_t color);
void oled_fill_round_bar(uint8_t x, uint8_t y, uint8_t w, uint8_t h, uint8_t color);
void oled_draw_heart(uint8_t x, uint8_t y, uint8_t filled);
void oled_draw_bitmap(uint8_t x, uint8_t y, uint8_t w, uint8_t h, const uint8_t *bmp, uint8_t inv);
void oled_show_char(uint8_t x, uint8_t y, char ch, uint8_t size, uint8_t mode);
void oled_show_str(uint8_t x, uint8_t y, const char *str, uint8_t size, uint8_t mode);

#endif
