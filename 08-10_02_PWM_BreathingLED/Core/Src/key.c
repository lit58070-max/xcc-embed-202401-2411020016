#include "key.h"
#include "led.h"

/* 上一次"被认可"的按下时刻，单位 ms（HAL_GetTick 的时基） */
static uint32_t s_last_tick;

/**
  * @brief  按键初始化
  * @note   PE0 的 GPIO/EXTI/NVIC 配置已经在 MX_GPIO_Init() 里完成，
  *         这里只把时间戳"预热"一下：减掉一个消抖窗口，
  *         保证上电后第一次按键不会被当成抖动丢掉
  */
void Key_Init(void)
{
    s_last_tick = HAL_GetTick() - KEY_DEBOUNCE_MS;
}

/**
  * @brief  读按键当前电平：按下为 1，松开为 0
  */
uint8_t Key_IsPressed(void)
{
    return (HAL_GPIO_ReadPin(KEY_PORT, KEY_PIN) == GPIO_PIN_RESET) ? KEY_PRESSED : KEY_RELEASED;
}

/**
  * @brief  EXTI 中断回调（覆盖 HAL 里的 __weak 版本）
  * @param  GPIO_Pin 触发本次中断的引脚，这里只关心 GPIO_PIN_0
  *
  * @note   调用链：
  *           PE0 出现下降沿
  *             → EXTI0 挂起位置 1，NVIC 向内核发中断请求
  *             → 内核保存现场，跳向量表 0x00000058 处的 EXTI0_IRQHandler
  *             → HAL_GPIO_EXTI_IRQHandler(GPIO_PIN_0)：先清 EXTI->PR 挂起位
  *             → HAL_GPIO_EXTI_Callback(GPIO_PIN_0)：就是下面这个函数
  *         挂起位由 HAL 在调用本函数之前清掉，所以这里不需要再手动清除。
  *
  * @note   本函数运行在中断上下文，必须快进快出：
  *         ① 禁止 HAL_Delay / 任何阻塞等待——SysTick 优先级是 15（最低），
  *            在优先级 1 的 EXTI 里它涨不了，HAL_Delay 会直接死循环；
  *         ② 禁止 printf、malloc 等重操作；
  *         ③ 消抖只能用"时间戳比较"这种非阻塞方式。
  */
void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin)
{
    uint32_t now;

    if (GPIO_Pin != KEY_PIN)
    {
        return;                              /* 同一条 EXTI 线上还挂了别的脚时用来分流 */
    }

    /* ---------- ① 时间窗消抖：距上次认可不足 30ms 的边沿一律丢弃 ---------- */
    now = HAL_GetTick();
    if ((now - s_last_tick) < KEY_DEBOUNCE_MS)   /* 无符号相减，49.7 天回绕也正确 */
    {
        return;
    }

    /* ---------- ② 电平确认：把"按下瞬间的毛刺"和"松手抖动"挡掉 ---------- */
    if (Key_IsPressed() == KEY_RELEASED)
    {
        return;
    }

    s_last_tick = now;                       /* 只有真正有效的按下才刷新时间戳 */

    /* ---------- ③ 业务动作：切换 LED 常亮 / 闪烁 ---------- */
    LedMode_Toggle();
}
