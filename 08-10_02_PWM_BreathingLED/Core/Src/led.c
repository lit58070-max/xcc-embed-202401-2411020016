#include "led.h"
#include "tim.h"                /* 呼吸灯要用 htim10 */

/*==============================================================================
 * 硬件相关配置：换板子只改这一段
 *============================================================================*/
#define LED_PORT            GPIOF
#define LED_ON_LEVEL        GPIO_PIN_RESET          /* 灌电流接法：低电平点亮 */
#define LED_OFF_LEVEL       GPIO_PIN_SET
#define LED_ALL_PINS        (GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 | \
                             GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_6 | GPIO_PIN_7)

/* PF6 同时是"普通 LED"和"TIM10_CH1 的 PWM 输出脚"：
 * 常亮/闪烁模式下它是普通推挽输出，呼吸模式下要切成 AF3 复用 */
#define LED_PWM_PIN         GPIO_PIN_6
#define LED_PWM_PORT        GPIOF

/*==============================================================================
 * 时间相关配置
 *   TICK_MS 必须和 tim.c 里 TIM3 的定时周期一致：
 *   84MHz / 8400 = 10kHz，10kHz / 100 = 100Hz → 10ms 一次更新中断
 *============================================================================*/
#define TICK_MS             10U
#define BLINK_HALF_TICKS    50U     /* 闪烁：亮 50 × 10ms = 500ms，灭 500ms
                                       即 1Hz 方波 */

/*==============================================================================
 * 呼吸灯参数
 *   TIM10: 168MHz/168 = 1MHz 计数，ARR=999 → PWM 频率 1kHz
 *   CCR 0~1000 对应占空比 0~100%，配合 OCPolarity=LOW，
 *   CCR 越大 → 低电平越久 → 灯越亮
 *   每 10ms 调一次占空比，1000/10 = 100 步 → 单向 1s，呼吸周期 2s
 *============================================================================*/
#define PWM_MAX             1000U
#define BREATH_STEP         10U

static const uint16_t led_pins[LED_NUM] = {
    GPIO_PIN_0, GPIO_PIN_1, GPIO_PIN_2, GPIO_PIN_3,
    GPIO_PIN_4, GPIO_PIN_5, GPIO_PIN_6, GPIO_PIN_7,
};

/*-----------------------------------------------------------------------------
 * 这几个变量会被两个中断服务程序同时访问：
 *   EXTI0 回调（抢占优先级 1）写 s_mode
 *   TIM3  回调（抢占优先级 2）读 s_mode，读写其余变量
 * ① 必须 volatile：否则编译器优化后可能把它们放进寄存器，中断里改了另一个上下文看不到；
 * ② 都是 ≤32 位的自然对齐变量：Cortex-M4 用一条 LDR/STR 就能读完或写完，
 *    不会出现"读到一半被改"的撕裂，因此这里不需要关中断做临界区。
 *---------------------------------------------------------------------------*/
static volatile uint8_t  s_mode;    /* LED_MODE_BLINK / STEADY / BREATH      */
static volatile uint8_t  s_applied; /* 已经生效的模式，用来检测"模式变了"    */
static volatile uint8_t  s_on;      /* 闪烁模式下当前是否处于"亮"的半周期    */
static volatile uint16_t s_tick;    /* 10ms 节拍计数                         */
static volatile uint16_t s_duty;    /* 呼吸灯当前占空比 0~PWM_MAX            */
static volatile int8_t   s_dir;     /* 呼吸灯方向：+1 变亮，-1 变暗           */

/*==============================================================================
 * 单个 LED 操作（通用工具，模式状态机本身只用 PF6）
 *============================================================================*/
void Led_On(uint8_t index)
{
    if (index < LED_NUM)
    {
        HAL_GPIO_WritePin(LED_PORT, led_pins[index], LED_ON_LEVEL);
    }
}

void Led_Off(uint8_t index)
{
    if (index < LED_NUM)
    {
        HAL_GPIO_WritePin(LED_PORT, led_pins[index], LED_OFF_LEVEL);
    }
}

void Led_Toggle(uint8_t index)
{
    if (index < LED_NUM)
    {
        if (HAL_GPIO_ReadPin(LED_PORT, led_pins[index]) == LED_ON_LEVEL)
        {
            HAL_GPIO_WritePin(LED_PORT, led_pins[index], LED_OFF_LEVEL);
        }
        else
        {
            HAL_GPIO_WritePin(LED_PORT, led_pins[index], LED_ON_LEVEL);
        }
    }
}

void Led_All_On(void)
{
    /* HAL_GPIO_WritePin 内部就是一条 BSRR 写操作，8 个脚同时翻转，中间不会出现半亮状态 */
    HAL_GPIO_WritePin(LED_PORT, LED_ALL_PINS, LED_ON_LEVEL);
}

void Led_All_Off(void)
{
    HAL_GPIO_WritePin(LED_PORT, LED_ALL_PINS, LED_OFF_LEVEL);
}

/*==============================================================================
 * PF6 的两种身份切换
 *   常亮/闪烁：推挽输出，直接写电平
 *   呼吸灯  ：AF3 复用，交给 TIM10_CH1 输出 PWM
 *============================================================================*/
static void Led_PwmPin_On(void)
{
    HAL_GPIO_WritePin(LED_PWM_PORT, LED_PWM_PIN, LED_ON_LEVEL);
}

static void Led_PwmPin_Off(void)
{
    HAL_GPIO_WritePin(LED_PWM_PORT, LED_PWM_PIN, LED_OFF_LEVEL);
}

static void Led_PwmPin_AsGpio(void)
{
    GPIO_InitTypeDef GPIO_InitStruct = {0};

    Led_PwmPin_Off();                   /* 先写输出寄存器：切回输出后立即是"灭" */
    GPIO_InitStruct.Pin   = LED_PWM_PIN;
    GPIO_InitStruct.Mode  = GPIO_MODE_OUTPUT_PP;
    GPIO_InitStruct.Pull  = GPIO_NOPULL;
    GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(LED_PWM_PORT, &GPIO_InitStruct);
}

static void Led_PwmPin_AsAf(void)
{
    GPIO_InitTypeDef GPIO_InitStruct = {0};

    GPIO_InitStruct.Pin       = LED_PWM_PIN;
    GPIO_InitStruct.Mode      = GPIO_MODE_AF_PP;
    GPIO_InitStruct.Pull      = GPIO_NOPULL;
    GPIO_InitStruct.Speed     = GPIO_SPEED_FREQ_LOW;
    GPIO_InitStruct.Alternate = GPIO_AF3_TIM10;
    HAL_GPIO_Init(LED_PWM_PORT, &GPIO_InitStruct);
}

/*==============================================================================
 * 模式切换的"执行"部分：把 PF6 接到新模式上
 *   只在 Tick 里调用，不在 EXTI 回调里做，避免中断里重配 GPIO
 *============================================================================*/
static void LedMode_Apply(uint8_t mode)
{
    if (mode == LED_MODE_BREATH)
    {
        Led_All_Off();                      /* 其余 LED 全部熄灭，只留 PF6 */
        Led_PwmPin_AsAf();                  /* PF6 交给 TIM10_CH1 */
        s_duty = 0U;
        s_dir  = 1;
        __HAL_TIM_SET_COMPARE(&htim10, TIM_CHANNEL_1, 0U);
        HAL_TIM_PWM_Start(&htim10, TIM_CHANNEL_1);
    }
    else
    {
        HAL_TIM_PWM_Stop(&htim10, TIM_CHANNEL_1);
        Led_PwmPin_AsGpio();                /* PF6 收回普通推挽输出 */
        Led_All_Off();                      /* 8 个灯先全灭 */
        if (mode == LED_MODE_STEADY)
        {
            Led_PwmPin_On();                /* 常亮：PF6 立即点亮 */
        }
    }
}

/*==============================================================================
 * 常亮 / 闪烁 / 呼吸 状态机
 *   三种模式都只作用在 PF6 上
 *============================================================================*/
void LedMode_Init(void)
{
    s_mode    = LED_MODE_BLINK;     /* 上电默认闪烁 */
    s_applied = LED_MODE_BLINK;
    s_on      = 1U;
    s_tick    = 0U;
    s_duty    = 0U;
    s_dir     = 1;

    LedMode_Apply(LED_MODE_BLINK);
    Led_PwmPin_On();                /* 从"亮"的半周期开始 */
}

/**
  * @brief  状态机心跳，由 TIM3 更新中断每 10ms 调用一次
  * @note   常亮：PF6 每个节拍重刷一次"亮"；
  *         闪烁：每 500ms 翻转一次 PF6 电平；
  *         呼吸：每 10ms 改一次 TIM10 的比较值
  */
void LedMode_Tick(void)
{
    /* ① 模式变了：先把 PF6 接到新模式上（放在这里执行，EXTI 里只改 s_mode） */
    if (s_applied != s_mode)
    {
        LedMode_Apply(s_mode);
        s_applied = s_mode;

        if (s_mode != LED_MODE_BREATH)
        {
            s_on   = 1U;            /* 常亮/闪烁都从"亮"开始 */
            s_tick = 0U;
            Led_PwmPin_On();
        }
    }

    switch (s_mode)
    {
        case LED_MODE_STEADY:
            /* 常亮：每个节拍重刷一次，保证 PF6 持续点亮 */
            Led_PwmPin_On();
            break;

        case LED_MODE_BREATH:
            /* 呼吸灯：占空比 0 → 1000 → 0，单向 1s，周期 2s（参数未改动） */
            {
                int32_t duty = (int32_t)s_duty + (int32_t)s_dir * (int32_t)BREATH_STEP;

                if (duty >= (int32_t)PWM_MAX)
                {
                    duty  = (int32_t)PWM_MAX;
                    s_dir = -1;
                }
                else if (duty <= 0)
                {
                    duty  = 0;
                    s_dir = 1;
                }
                s_duty = (uint16_t)duty;
                __HAL_TIM_SET_COMPARE(&htim10, TIM_CHANNEL_1, s_duty);
            }
            break;

        default: /* LED_MODE_BLINK 闪烁 */
            if (++s_tick < BLINK_HALF_TICKS)
            {
                break;
            }
            s_tick = 0U;

            s_on = (s_on != 0U) ? 0U : 1U;
            if (s_on != 0U)
            {
                Led_PwmPin_On();
            }
            else
            {
                Led_PwmPin_Off();
            }
            break;
    }
}

/**
  * @brief  循环切换 闪烁 → 常亮 → 呼吸，在 EXTI0 回调（按键按下）里调用
  * @note   只改状态、不写 IO；引脚/定时器的切换由 TIM3 回调统一完成
  */
void LedMode_Toggle(void)
{
    s_mode = (uint8_t)((s_mode + 1U) % LED_MODE_NUM);

    if (s_mode == LED_MODE_BREATH)
    {
        s_duty = 0U;
        s_dir  = 1;
    }
}

uint8_t LedMode_Get(void)
{
    return s_mode;
}

/*==============================================================================
 * HAL 的弱回调：TIM3 更新中断最终走到这里
 *   TIM3_IRQHandler → HAL_TIM_IRQHandler(&htim3) → HAL_TIM_PeriodElapsedCallback()
 *============================================================================*/
void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
    if (htim->Instance == TIM3)
    {
        LedMode_Tick();
    }
}
