/**
  ******************************************************************************
  * @file    ui_lcd.h
  * @brief   LCD 界面：上半部白底显示标题/时间/日期，下半部蓝底显示温湿度与状态。
  *
  *          刷新策略：每行保存上次绘制的内容，只有内容或颜色变化时才重绘，
  *          避免每秒整屏刷新带来的闪烁，也减少 FSMC 写入时间。
  ******************************************************************************
  */
#ifndef __UI_LCD_H
#define __UI_LCD_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

void UI_Init(void);
void UI_Refresh(void);

#ifdef __cplusplus
}
#endif

#endif /* __UI_LCD_H */
