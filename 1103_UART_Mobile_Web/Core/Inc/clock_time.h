/**
  ******************************************************************************
  * @file    clock_time.h
  * @brief   软件时钟：7 字节校时协议的合法性检查、整包原子更新与 TIM6 走时。
  *
  *          协议字段顺序（共 7 字节，无帧头、无长度、无校验字节）：
  *              byte0 年（0x00-0x63 表示 2000-2099）
  *              byte1 月（0x01-0x0C）
  *              byte2 日（按月份与闰年检查）
  *              byte3 星期（0x01-0x07 对应周一至周日）
  *              byte4 时（0x00-0x17）
  *              byte5 分（0x00-0x3B）
  *              byte6 秒（0x00-0x3B）
  ******************************************************************************
  */
#ifndef __CLOCK_TIME_H
#define __CLOCK_TIME_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

/* ── 计时方式选择 ────────────────────────────────────────────────────────────
   1 = 使用 RTC 走时：需要 LSE 32.768 kHz 晶振与 VBAT 电池。
       断电后时间继续走，日期随午夜自动进位（实验的拓展内容）。
   0 = 基础版：TIM6 每秒递增，午夜日期保持原值，断电后回到初始日期时间。

   两版的 7 字节协议、合法性检查、应答方式、LCD 布局完全相同，
   只有“谁在走时”和“日期是否进位”两点不同。
   ────────────────────────────────────────────────────────────────────────── */
#ifndef CLOCK_USE_RTC
#define CLOCK_USE_RTC           1
#endif

/* 协议固定长度：7 个原始字节 */
#define CLOCK_PACKET_LEN        7u

/* 协议年份范围 2000-2099，字节值为相对 2000 的偏移 */
#define CLOCK_YEAR_BASE         2000u
#define CLOCK_YEAR_MAX_OFFSET   99u

/* 调时字段编号，与 PE0/PE1/PE2 一一对应 */
#define CLOCK_FIELD_HOUR        0u
#define CLOCK_FIELD_MINUTE      1u
#define CLOCK_FIELD_SECOND      2u

/* 星期编号：1=周一 ... 7=周日（与协议一致，基础版不做日期换算） */
#define CLOCK_WEEKDAY_MIN       1u
#define CLOCK_WEEKDAY_MAX       7u

/**
  * @brief 时钟状态。字段与协议字节一一对应，year 仍是相对 2000 的偏移量。
  */
typedef struct
{
  uint8_t year;      /* 0-99，对应 2000-2099 */
  uint8_t month;     /* 1-12 */
  uint8_t day;       /* 1-31 */
  uint8_t weekday;   /* 1-7 */
  uint8_t hour;      /* 0-23 */
  uint8_t minute;    /* 0-59 */
  uint8_t second;    /* 0-59 */
} ClockTime_t;

/**
  * @brief 整包检查结果。非 0 值同时用作 LCD 上的拒绝原因代码。
  */
typedef enum
{
  CLOCK_PARSE_OK = 0,          /* 整包合法，已写入时钟状态 */
  CLOCK_PARSE_ERR_MONTH = 1,   /* 月份越界 */
  CLOCK_PARSE_ERR_DAY = 2,     /* 日期越界（含 2 月 30 日这类不存在日期） */
  CLOCK_PARSE_ERR_WEEKDAY = 3, /* 星期越界 */
  CLOCK_PARSE_ERR_HOUR = 4,    /* 时越界 */
  CLOCK_PARSE_ERR_MINUTE = 5,  /* 分越界 */
  CLOCK_PARSE_ERR_SECOND = 6,  /* 秒越界 */
  CLOCK_PARSE_ERR_RTC = 7      /* 数据合法但写 RTC 失败（硬件问题） */
} ClockParseResult_t;

void             Clock_Init(uint8_t hour, uint8_t minute, uint8_t second);
ClockParseResult_t Clock_ApplyPacket(const uint8_t *packet);
void             Clock_Tick1Hz(void);
void             Clock_Adjust(uint8_t field);
void             Clock_Get(ClockTime_t *out);
uint8_t          Clock_DaysInMonth(uint8_t year, uint8_t month);
const char      *Clock_WeekdayName(uint8_t weekday);

#ifdef __cplusplus
}
#endif

#endif /* __CLOCK_TIME_H */
