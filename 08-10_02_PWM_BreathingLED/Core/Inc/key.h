#ifndef __KEY_H__
#define __KEY_H__

#include "main.h"

/* PE0：上拉输入 + 下降沿触发。若板上是独立按键，一端接 PE0、一端接 GND */
#define KEY_PORT            GPIOE
#define KEY_PIN             GPIO_PIN_0
#define KEY_DEBOUNCE_MS     30U         /* 消抖时间窗，一般 20~50ms */

#define KEY_PRESSED         1U
#define KEY_RELEASED        0U

void    Key_Init(void);
uint8_t Key_IsPressed(void);

#endif
