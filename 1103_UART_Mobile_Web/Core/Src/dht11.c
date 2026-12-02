/**
  ******************************************************************************
  * @file    dht11.c
  * @brief   DHT11 单总线驱动的非阻塞实现。
  *
  *          帧结构（一次完整读取）：
  *              主机拉低 ≥18 ms → 释放 → 从机 80 us 低 + 80 us 高应答
  *              → 40 位数据，每位 50 us 低 + 高电平（26-28 us 表示 0，70 us 表示 1）
  *          因此一次读取共出现 41 个下降沿：第 1 个是应答脉冲，后 40 个是数据位。
  *
  *          时间戳用 DWT->CYCCNT，频率等于内核时钟（168 MHz），1 us = 168 个计数。
  *
  *          三种失败状态码的区分，对应实验要求“调试暂停与持续失败要分开记录”：
  *              status=1 没有 41 个脉冲：器件未接或总线被长时间占用
  *              status=2 脉宽不合理：多为总线干扰，或调试器暂停 CPU 期间帧被拉长
  *              status=3 校验和不符：数据在传输中被破坏
  *          再配合 dht11.consecutive 连续失败计数，1-2 次判为瞬时异常，≥3 次判为持续故障。
  ******************************************************************************
  */

/* Includes ------------------------------------------------------------------*/
#include "dht11.h"

/* Private define ------------------------------------------------------------*/
#define DHT11_DQ_PORT       GPIOC
#define DHT11_DQ_PIN        GPIO_PIN_13

/* PC13 的 ODR 位带别名：写 1 释放总线，写 0 拉低总线，单条指令完成，无读改写风险 */
#define DHT11_DQ_OUT        (*(volatile uint32_t *)(PERIPH_BB_BASE + \
                             ((GPIOC_BASE + 0x14u - PERIPH_BASE) * 32u) + (13u * 4u)))

/* 状态机阶段 */
#define DHT11_PHASE_IDLE    0u   /* 等待下一次采样间隔 */
#define DHT11_PHASE_START   1u   /* 正在拉低总线 */
#define DHT11_PHASE_FRAME   2u   /* 已释放总线，等待 41 个脉冲收完 */

/* 位宽判定门限（微秒）：0 位约 26-28 us，1 位约 70 us */
#define DHT11_BIT_LOW_US    15u
#define DHT11_BIT_HIGH_US   100u
#define DHT11_BIT_THRESH_US 48u

/* Private variables ---------------------------------------------------------*/
volatile DHT11_State dht11;

/* 中断与主循环共享的采集现场 */
static volatile uint32_t s_pulse[41];      /* 每个高电平的宽度（DWT 计数） */
static volatile uint32_t s_rise;           /* 最近一次上升沿时刻 */
static volatile uint8_t  s_pulse_count;    /* 已记录的下降沿个数 */
static volatile uint8_t  s_armed;          /* 1 表示允许记录边沿 */
static volatile uint8_t  s_saw_rise;
static volatile uint8_t  s_saw_low;

static uint8_t  s_phase;
static uint32_t s_stamp;

/* Private functions ---------------------------------------------------------*/
/**
  * @brief  根据已采集的脉冲宽度还原 5 个字节，并更新状态与统计。
  * @note   调用时 s_armed 已清零，中断不会再改动 s_pulse。
  */
static void DHT11_Evaluate(void)
{
  uint8_t  raw[5] = { 0u, 0u, 0u, 0u, 0u };
  uint8_t  status = DHT11_STATUS_NO_RESP;
  uint32_t cycles_per_us;
  uint32_t width_us;
  uint32_t i;

  cycles_per_us = SystemCoreClock / 1000000u;
  if (cycles_per_us == 0u)
  {
    cycles_per_us = 168u;            /* 时钟未初始化时的兜底，正常不会走到 */
  }

  if (s_pulse_count == 41u)
  {
    status = DHT11_STATUS_OK;

    /* s_pulse[0] 是从机应答脉冲，数据位从 s_pulse[1] 开始，高位在前 */
    for (i = 0u; i < 40u; i++)
    {
      width_us = s_pulse[i + 1u] / cycles_per_us;

      if ((width_us < DHT11_BIT_LOW_US) || (width_us > DHT11_BIT_HIGH_US))
      {
        status = DHT11_STATUS_BAD_WIDTH;
      }

      raw[i / 8u] = (uint8_t)((raw[i / 8u] << 1) |
                              ((width_us > DHT11_BIT_THRESH_US) ? 1u : 0u));
    }

    /* 校验：前 4 字节低 8 位求和应等于第 5 字节 */
    if ((uint8_t)(raw[0] + raw[1] + raw[2] + raw[3]) != raw[4])
    {
      status = DHT11_STATUS_BAD_SUM;
    }
  }

  if (status == DHT11_STATUS_OK)
  {
    for (i = 0u; i < 5u; i++)
    {
      dht11.raw[i] = raw[i];
    }
    dht11.valid = 1u;               /* 有效数据一旦建立就保留 */
    dht11.successes++;
    dht11.consecutive = 0u;
  }
  else
  {
    dht11.failures++;
    if (dht11.consecutive < 0xFFFFu)
    {
      dht11.consecutive++;          /* 失败时不清 raw、不清 valid，沿用上次读数 */
    }
  }

  dht11.status = status;
}

/* Exported functions --------------------------------------------------------*/
/**
  * @brief  初始化 PC13、DWT 与 EXTI。需在 MX_GPIO_Init 之后调用。
  */
void DHT11_Init(void)
{
  GPIO_InitTypeDef gpio = { 0 };
  uint32_t i;

  __HAL_RCC_GPIOC_CLK_ENABLE();
  __HAL_RCC_SYSCFG_CLK_ENABLE();

  /* 使能 DWT 周期计数器，用作微秒时间戳 */
  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->CYCCNT = 0u;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

  dht11.attempts = 0u;
  dht11.successes = 0u;
  dht11.failures = 0u;
  dht11.consecutive = 0u;
  dht11.valid = 0u;
  dht11.status = DHT11_STATUS_NO_RESP;
  for (i = 0u; i < 5u; i++)
  {
    dht11.raw[i] = 0u;
  }

  /* 总线空闲态：开漏输出且输出 1，等价于释放总线 */
  DHT11_DQ_OUT = 1u;
  gpio.Pin = DHT11_DQ_PIN;
  gpio.Mode = GPIO_MODE_OUTPUT_OD;
  gpio.Pull = GPIO_NOPULL;
  gpio.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(DHT11_DQ_PORT, &gpio);

  HAL_NVIC_SetPriority(EXTI15_10_IRQn, 1u, 0u);
  HAL_NVIC_EnableIRQ(EXTI15_10_IRQn);

  s_phase = DHT11_PHASE_IDLE;
  s_stamp = HAL_GetTick();
  s_armed = 0u;
}

/**
  * @brief  主循环调用的非阻塞状态机。任何阶段都立即返回，不占用 CPU 等待。
  */
void DHT11_Task(void)
{
  GPIO_InitTypeDef gpio = { 0 };
  uint32_t now = HAL_GetTick();

  switch (s_phase)
  {
    case DHT11_PHASE_IDLE:
      /* 上电后与每次读取后都要等够间隔，满足“至少 2 秒”的要求 */
      if ((uint32_t)(now - s_stamp) < DHT11_INTERVAL_MS)
      {
        return;
      }

      EXTI->IMR &= ~DHT11_DQ_PIN;   /* 进入输出前先关中断，避免自己触发边沿 */
      s_armed = 0u;
      DHT11_DQ_OUT = 0u;            /* 先置 0，切到输出即拉低总线 */
      gpio.Pin = DHT11_DQ_PIN;
      gpio.Mode = GPIO_MODE_OUTPUT_OD;
      gpio.Pull = GPIO_NOPULL;
      gpio.Speed = GPIO_SPEED_FREQ_LOW;
      HAL_GPIO_Init(DHT11_DQ_PORT, &gpio);

      s_stamp = now;
      s_phase = DHT11_PHASE_START;
      dht11.attempts++;
      break;

    case DHT11_PHASE_START:
      if ((uint32_t)(now - s_stamp) < DHT11_START_LOW_MS)
      {
        return;
      }

      /* 先释放总线，再切成双沿中断输入：次序保证释放瞬间没有毛刺 */
      DHT11_DQ_OUT = 1u;
      s_pulse_count = 0u;
      s_saw_low = 0u;
      s_saw_rise = 0u;
      s_armed = 1u;
      __HAL_GPIO_EXTI_CLEAR_IT(DHT11_DQ_PIN);

      gpio.Pin = DHT11_DQ_PIN;
      gpio.Mode = GPIO_MODE_IT_RISING_FALLING;
      gpio.Pull = GPIO_NOPULL;      /* 依赖外部上拉 R25 */
      gpio.Speed = GPIO_SPEED_FREQ_LOW;
      HAL_GPIO_Init(DHT11_DQ_PORT, &gpio);  /* 切输入后总线由上拉拉高 */

      s_stamp = now;
      s_phase = DHT11_PHASE_FRAME;
      break;

    default:
      /* 41 个脉冲收齐，或超过一帧最长等待时间，就结束本次采样 */
      if ((s_pulse_count < 41u) &&
          ((uint32_t)(now - s_stamp) < DHT11_FRAME_TIMEOUT_MS))
      {
        return;
      }

      s_armed = 0u;
      EXTI->IMR &= ~DHT11_DQ_PIN;
      DHT11_Evaluate();

      s_stamp = HAL_GetTick();
      s_phase = DHT11_PHASE_IDLE;
      break;
  }
}

/**
  * @brief  EXTI13 双沿中断的采集函数，由 EXTI15_10_IRQHandler 调用。
  * @note   只记录时间戳与脉宽，不发送、不打印、不延时。
  */
void DHT11_EdgeIRQ(void)
{
  uint32_t now;

  if (s_armed == 0u)
  {
    return;
  }

  now = DWT->CYCCNT;

  if ((DHT11_DQ_PORT->IDR & DHT11_DQ_PIN) != 0u)
  {
    /* 上升沿：记录高电平起点 */
    if (s_saw_low != 0u)
    {
      s_rise = now;
      s_saw_rise = 1u;
    }
  }
  else
  {
    /* 下降沿：高电平结束，宽度即本位的持续时间 */
    s_saw_low = 1u;
    if ((s_saw_rise != 0u) && (s_pulse_count < 41u))
    {
      s_pulse[s_pulse_count] = now - s_rise;
      s_pulse_count++;
      s_saw_rise = 0u;
    }
  }
}
