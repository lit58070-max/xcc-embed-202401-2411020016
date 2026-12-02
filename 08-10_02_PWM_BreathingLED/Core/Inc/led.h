#ifndef __LED_H__
#define __LED_H__

#include "main.h"

#define LED_NUM             8U      /* PF0~PF7 共 8 个 LED（低电平点亮） */

/* 三种工作模式：按键 PE0 依次循环切换，三种模式都只作用在 PF6 上 */
#define LED_MODE_BLINK      0U      /* 闪烁：PF6 亮 500ms / 灭 500ms          */
#define LED_MODE_STEADY     1U      /* 常亮：PF6 持续点亮，其余 LED 熄灭      */
#define LED_MODE_BREATH     2U      /* 呼吸：PF6 由 TIM10_CH1 输出 PWM        */
#define LED_MODE_NUM        3U      /* 模式总数                                */

/* ---- 单个 LED 操作（通用工具，模式状态机只用 PF6） ----------------------- */
void Led_On(uint8_t index);
void Led_Off(uint8_t index);
void Led_Toggle(uint8_t index);
void Led_All_On(void);
void Led_All_Off(void);

/* ---- 常亮 / 闪烁 / 呼吸 状态机（TIM3 10ms 中断驱动） --------------------- */
void    LedMode_Init(void);      /* 上电初始化，默认进入闪烁模式              */
void    LedMode_Tick(void);      /* 每 10ms 调用一次，处理闪烁翻转/PWM 占空比 */
void    LedMode_Toggle(void);    /* 切换 闪烁→常亮→呼吸（在 EXTI 回调里调用） */
uint8_t LedMode_Get(void);       /* 返回当前模式 LED_MODE_xxx                 */

#endif
