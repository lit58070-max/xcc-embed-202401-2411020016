/**
  ******************************************************************************
  * @file    clock_time.c
  * @brief   时钟实现：7 字节校时协议的合法性检查、整包原子更新，以及走时来源。
  *
  *          走时来源由 clock_time.h 的 CLOCK_USE_RTC 决定：
  *            = 1  RTC 硬件走时（LSE + VBAT），断电保持、日期自动进位（拓展）
  *            = 0  TIM6 每秒递增（基础版），午夜日期保持原值
  *
  *          两种模式下对外接口完全一致，所以串口协议、按键调时、
  *          LCD 与数码管显示都不用改。
  *
  *          设计要点：
  *          1. 软件模式下 s_time 会被 TIM6 中断与主循环同时访问，
  *             多字节读写放在 PRIMASK 临界区里，避免读到半新半旧的值。
  *          2. 校时一律“先整包检查、全部合法再一次性写入”。任何一个字节越界，
  *             整包丢弃，原日期时间保持不变。
  ******************************************************************************
  */

/* Includes ------------------------------------------------------------------*/
#include "clock_time.h"

#if (CLOCK_USE_RTC != 0)
#include "rtc.h"

/* 定义在 rtc.c 的 USER CODE 段：MX_RTC_Init() 成功后置 1。
   放在那里是为了让 CubeMX 重新生成代码时不会被冲掉。 */
extern uint8_t g_rtc_ready;
#endif

/* Private define ------------------------------------------------------------*/
/* 备份寄存器里的标记：有它说明 RTC 已经初始化过，时间仍然可信 */
#define CLOCK_BKP_MAGIC         0xA5A5u

/* Private variables ---------------------------------------------------------*/
/* 软件模式的时钟状态；RTC 模式下它只作为“首次上电的初始值” */
static volatile ClockTime_t s_time =
{
  26u,                              /* year  : 2026 */
  1u,                               /* month : 1 */
  1u,                               /* day   : 1 */
  4u,                               /* weekday: 4 = Thursday */
  0u, 0u, 0u                        /* hour / minute / second */
};

/* 星期名称表，下标 0 对应星期 1，避免写成 WeekName[weekday] 时越界 */
static const char *const s_weekday_name[CLOCK_WEEKDAY_MAX] =
{
  "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"
};

#if (CLOCK_USE_RTC != 0)
static uint8_t s_use_rtc = 0u;      /* 1 = 本次运行确实在用 RTC */
#endif

/* Private functions ---------------------------------------------------------*/
/**
  * @brief  判断 year（相对 2000）是否为闰年。
  */
static uint8_t Clock_IsLeapYear(uint8_t year)
{
  uint16_t full = (uint16_t)(CLOCK_YEAR_BASE + year);

  if ((full % 4u) != 0u)
  {
    return 0u;
  }
  if ((full % 100u) != 0u)
  {
    return 1u;
  }
  return ((full % 400u) == 0u) ? 1u : 0u;
}

#if (CLOCK_USE_RTC != 0)
/**
  * @brief  从 RTC 读一份时间。
  * @retval 1 读取成功，0 失败（调用方应退回软件副本）。
  * @note   HAL 要求 GetTime 之后必须调用 GetDate，否则影子寄存器保持锁定，
  *         下次读到的还是旧值。
  */
static uint8_t Clock_ReadRtc(ClockTime_t *out)
{
  RTC_TimeTypeDef t = {0};
  RTC_DateTypeDef d = {0};

  if (HAL_RTC_GetTime(&hrtc, &t, RTC_FORMAT_BIN) != HAL_OK)
  {
    return 0u;
  }
  (void)HAL_RTC_GetDate(&hrtc, &d, RTC_FORMAT_BIN);

  out->hour    = (uint8_t)t.Hours;
  out->minute  = (uint8_t)t.Minutes;
  out->second  = (uint8_t)t.Seconds;
  out->year    = (uint8_t)d.Year;
  out->month   = (uint8_t)d.Month;
  out->day     = (uint8_t)d.Date;
  out->weekday = (uint8_t)d.WeekDay;
  return 1u;
}

/**
  * @brief  把一份时间写进 RTC。
  * @retval 1 成功，0 失败。
  */
static uint8_t Clock_WriteRtc(const ClockTime_t *value)
{
  RTC_TimeTypeDef t = {0};
  RTC_DateTypeDef d = {0};

  t.Hours   = value->hour;
  t.Minutes = value->minute;
  t.Seconds = value->second;
  t.DayLightSaving = RTC_DAYLIGHTSAVING_NONE;
  t.StoreOperation = RTC_STOREOPERATION_RESET;

  d.Year    = value->year;
  d.Month   = value->month;
  d.Date    = value->day;
  d.WeekDay = value->weekday;

  /* 先写时间再写日期，与 HAL 的内部顺序一致 */
  if (HAL_RTC_SetTime(&hrtc, &t, RTC_FORMAT_BIN) != HAL_OK)
  {
    return 0u;
  }
  if (HAL_RTC_SetDate(&hrtc, &d, RTC_FORMAT_BIN) != HAL_OK)
  {
    return 0u;
  }
  return 1u;
}
#endif /* CLOCK_USE_RTC */

/* Exported functions --------------------------------------------------------*/
/**
  * @brief  初始化时钟。有 RTC 且备份域仍有效时保留现场，否则写入初始值。
  */
void Clock_Init(uint8_t hour, uint8_t minute, uint8_t second)
{
  ClockTime_t init;
  uint32_t    primask;

  init.year    = s_time.year;
  init.month   = s_time.month;
  init.day     = s_time.day;
  init.weekday = s_time.weekday;
  init.hour    = (uint8_t)(hour   % 24u);
  init.minute  = (uint8_t)(minute % 60u);
  init.second  = (uint8_t)(second % 60u);

#if (CLOCK_USE_RTC != 0)
  s_use_rtc = 0u;

  if (g_rtc_ready != 0u)
  {
    s_use_rtc = 1u;

    if (HAL_RTCEx_BKUPRead(&hrtc, RTC_BKP_DR0) == CLOCK_BKP_MAGIC)
    {
      return;                        /* 电池没掉过：RTC 一直在走，直接用 */
    }

    /* 首次上电或电池没电：写入初始时间并做标记 */
    (void)Clock_WriteRtc(&init);
    HAL_RTCEx_BKUPWrite(&hrtc, RTC_BKP_DR0, CLOCK_BKP_MAGIC);
    return;
  }
#endif

  /* 软件计时：只设置时分秒，日期保持上电初始值 */
  primask = __get_PRIMASK();
  __disable_irq();
  s_time  = init;
  __set_PRIMASK(primask);
}

/**
  * @brief  检查并应用一包 7 字节校时数据。
  * @param  packet 指向 7 字节原始数据。
  * @retval CLOCK_PARSE_OK 表示已整体生效；其它值表示整包被拒绝。
  */
ClockParseResult_t Clock_ApplyPacket(const uint8_t *packet)
{
  ClockTime_t pending;
  uint32_t    primask;

  if (packet == NULL)
  {
    return CLOCK_PARSE_ERR_MONTH;
  }

  pending.year    = packet[0];
  pending.month   = packet[1];
  pending.day     = packet[2];
  pending.weekday = packet[3];
  pending.hour    = packet[4];
  pending.minute  = packet[5];
  pending.second  = packet[6];

  /* 年字节 0-99 恒对应 2000-2099，不会越界，因此不单独检查 */
  if ((pending.month < 1u) || (pending.month > 12u))
  {
    return CLOCK_PARSE_ERR_MONTH;
  }

  /* 先按月定上限，再和日比较：2026-02-30 在这里被整组拒绝 */
  if ((pending.day < 1u) || (pending.day > Clock_DaysInMonth(pending.year, pending.month)))
  {
    return CLOCK_PARSE_ERR_DAY;
  }

  /* 星期只检查范围，不做“该日期真实是星期几”的换算（基础版约定） */
  if ((pending.weekday < CLOCK_WEEKDAY_MIN) || (pending.weekday > CLOCK_WEEKDAY_MAX))
  {
    return CLOCK_PARSE_ERR_WEEKDAY;
  }

  if (pending.hour > 23u)
  {
    return CLOCK_PARSE_ERR_HOUR;
  }

  if (pending.minute > 59u)
  {
    return CLOCK_PARSE_ERR_MINUTE;
  }

  if (pending.second > 59u)
  {
    return CLOCK_PARSE_ERR_SECOND;
  }

#if (CLOCK_USE_RTC != 0)
  if (s_use_rtc != 0u)
  {
    return (Clock_WriteRtc(&pending) != 0u) ? CLOCK_PARSE_OK : CLOCK_PARSE_ERR_RTC;
  }
#endif

  /* 全部合法后才写入，且写入过程不可被 TIM6 打断 */
  primask = __get_PRIMASK();
  __disable_irq();
  s_time = pending;
  __set_PRIMASK(primask);

  return CLOCK_PARSE_OK;
}

/**
  * @brief  TIM6 每 1 秒调用一次。
  * @note   RTC 模式下什么都不做：时间由硬件走，日期自动进位（拓展行为）。
  *         软件模式下秒进位，分、时依次进位，日期不随午夜改变。
  */
void Clock_Tick1Hz(void)
{
  uint8_t second;
  uint8_t minute;
  uint8_t hour;

#if (CLOCK_USE_RTC != 0)
  if (s_use_rtc != 0u)
  {
    return;
  }
#endif

  second = (uint8_t)(s_time.second + 1u);
  minute = s_time.minute;
  hour   = s_time.hour;

  if (second >= 60u)
  {
    second = 0u;
    minute++;
    if (minute >= 60u)
    {
      minute = 0u;
      hour++;
      if (hour >= 24u)
      {
        hour = 0u;
      }
    }
  }

  s_time.hour   = hour;
  s_time.minute = minute;
  s_time.second = second;
}

/**
  * @brief  按键手动调整：只做循环加一，不改变日期。
  * @param  field CLOCK_FIELD_HOUR / _MINUTE / _SECOND。
  */
void Clock_Adjust(uint8_t field)
{
  ClockTime_t now;
  uint32_t    primask;

  Clock_Get(&now);

  switch (field)
  {
    case CLOCK_FIELD_HOUR:
      now.hour = (uint8_t)((now.hour + 1u) % 24u);
      break;

    case CLOCK_FIELD_MINUTE:
      now.minute = (uint8_t)((now.minute + 1u) % 60u);
      break;

    case CLOCK_FIELD_SECOND:
      now.second = (uint8_t)((now.second + 1u) % 60u);
      break;

    default:
      return;
  }

#if (CLOCK_USE_RTC != 0)
  if (s_use_rtc != 0u)
  {
    (void)Clock_WriteRtc(&now);
    return;
  }
#endif

  primask = __get_PRIMASK();
  __disable_irq();
  s_time.hour   = now.hour;
  s_time.minute = now.minute;
  s_time.second = now.second;
  __set_PRIMASK(primask);
}

/**
  * @brief  取当前时间的一份一致副本，供 LCD 与数码管使用。
  */
void Clock_Get(ClockTime_t *out)
{
  uint32_t primask;

  if (out == NULL)
  {
    return;
  }

#if (CLOCK_USE_RTC != 0)
  if (s_use_rtc != 0u)
  {
    if (Clock_ReadRtc(out) != 0u)
    {
      return;
    }
    /* RTC 读失败：退回软件副本，保证显示不会出现随机值 */
  }
#endif

  primask = __get_PRIMASK();
  __disable_irq();
  out->year    = s_time.year;
  out->month   = s_time.month;
  out->day     = s_time.day;
  out->weekday = s_time.weekday;
  out->hour    = s_time.hour;
  out->minute  = s_time.minute;
  out->second  = s_time.second;
  __set_PRIMASK(primask);
}

/**
  * @brief  返回指定年月的天数，月份非法时返回 0。
  */
uint8_t Clock_DaysInMonth(uint8_t year, uint8_t month)
{
  static const uint8_t days[12] =
  {
    31u, 28u, 31u, 30u, 31u, 30u, 31u, 31u, 30u, 31u, 30u, 31u
  };

  if ((month < 1u) || (month > 12u))
  {
    return 0u;
  }

  if ((month == 2u) && Clock_IsLeapYear(year))
  {
    return 29u;
  }

  return days[month - 1u];
}

/**
  * @brief  取星期名称。weekday 超出 1-7 时返回固定串，绝不越界访问数组。
  */
const char *Clock_WeekdayName(uint8_t weekday)
{
  if ((weekday < CLOCK_WEEKDAY_MIN) || (weekday > CLOCK_WEEKDAY_MAX))
  {
    return "Invalid";
  }

  return s_weekday_name[weekday - 1u];
}
