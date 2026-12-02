/**
  ******************************************************************************
  * @file    ui_lcd.c
  * @brief   LCD 界面实现。屏幕按 240x320 竖屏布局，坐标取自实验讲解课件第 18 页：
  *
  *              标题      居中   y= 24  16 像素   白底
  *              时间      居中   y= 64  32 像素   白底
  *              日期星期  居中   y=100  16 像素   白底
  *              温度      居中   y=120  24 像素   蓝底
  *              湿度      居中   y=144  24 像素   蓝底
  *              状态      居中   y=208  16 像素   蓝底
  *
  *          白底区 y=0..119，蓝底区 y=120..319。
  *          日期行固定输出 21 个字符（星期名不足 9 位用空格补齐），
  *          因此从 Wednesday 改成 Monday 时，多的字符会被空格覆盖，不会残留旧字。
  ******************************************************************************
  */

/* Includes ------------------------------------------------------------------*/
#include "ui_lcd.h"
#include "lcd.h"
#include "clock_time.h"
#include "dht11.h"
#include "uart_proto.h"
#include "web_report.h"
#include <stdio.h>
#include <string.h>

/* Private define ------------------------------------------------------------*/
#define UI_TOP_HEIGHT       120u     /* 白底区高度，其下为蓝底 */
#define UI_LINE_MAX         32u
#define UI_REFRESH_MS       50u      /* 刷新节流：20 帧/秒足够，避免空转 */

/* 行索引 */
#define UI_LINE_TITLE       0u
#define UI_LINE_TIME        1u
#define UI_LINE_DATE        2u
#define UI_LINE_TEMP        3u
#define UI_LINE_HUMI        4u
#define UI_LINE_STATUS      5u
#define UI_LINE_SENSOR      6u
#define UI_LINE_PACKET      7u
#define UI_LINE_LINK        8u
#define UI_LINE_COUNT       9u

/* Private types -------------------------------------------------------------*/
typedef struct
{
  uint16_t y;            /* 起始行坐标 */
  uint8_t  size;         /* 字高，ASCII 宽度为字高一半 */
  uint16_t fg;           /* 前景色 */
  uint16_t bg;           /* 背景色 */
  uint8_t  drawn;        /* 是否已经画过 */
  char     text[UI_LINE_MAX];
} UI_Line_t;

/* Private variables ---------------------------------------------------------*/
static UI_Line_t s_line[UI_LINE_COUNT] =
{
  {  24u, 16u, BLACK, WHITE, 0u, "" },   /* 标题      y= 24 */
  {  64u, 32u, RED,   WHITE, 0u, "" },   /* 时间      y= 64 */
  { 100u, 16u, BLACK, WHITE, 0u, "" },   /* 日期星期  y=100 */
  { 120u, 24u, WHITE, BLUE,  0u, "" },   /* 温度      y=120 */
  { 144u, 24u, WHITE, BLUE,  0u, "" },   /* 湿度      y=144 */
  { 208u, 16u, WHITE, BLUE,  0u, "" },   /* 状态      y=208 */
  { 230u, 16u, LGRAY, BLUE,  0u, "" },   /* 采样统计 */
  { 252u, 16u, LGRAY, BLUE,  0u, "" },   /* 串口统计 */
  { 276u, 16u, LGRAY, BLUE,  0u, "" }    /* 链路参数 */
};

/* Private functions ---------------------------------------------------------*/
/**
  * @brief  绘制一行：内容或颜色变化时才真正写屏，并自动水平居中。
  */
static void UI_DrawLine(uint8_t index, uint16_t fg)
{
  UI_Line_t *line = &s_line[index];
  uint16_t   len;
  uint16_t   width;
  uint16_t   x;

  if (index >= UI_LINE_COUNT)
  {
    return;
  }

  len = (uint16_t)strlen(line->text);
  width = (uint16_t)(len * (line->size / 2u));

  if (width >= lcddev.width)
  {
    x = 0u;
  }
  else
  {
    x = (uint16_t)((lcddev.width - width) / 2u);
  }

  line->fg = fg;
  LCD_ShowString(x, line->y, (const u8 *)line->text, fg, line->bg,
                 line->size, 0u);
  line->drawn = 1u;
}

/**
  * @brief  把新内容写入行缓冲；与旧内容相同则返回 0，表示无需重绘。
  */
static uint8_t UI_SetText(uint8_t index, const char *text)
{
  if (index >= UI_LINE_COUNT)
  {
    return 0u;
  }

  if (strncmp(s_line[index].text, text, UI_LINE_MAX) == 0)
  {
    return 0u;
  }

  (void)snprintf(s_line[index].text, UI_LINE_MAX, "%s", text);
  return 1u;
}

/**
  * @brief  根据传感器状态生成状态行文字与颜色。
  * @note   连续失败 1-2 次判为瞬时异常（多为调试暂停或总线干扰），
  *         连续失败 3 次及以上判为持续故障，两者显示不同，便于实验记录区分。
  */
static void UI_UpdateSensorStatus(void)
{
  char    text[UI_LINE_MAX];
  uint16_t color;

  if (dht11.valid == 0u)
  {
    if (dht11.attempts == 0u)
    {
      (void)snprintf(text, sizeof(text), "DHT11 WAIT");
      color = WHITE;
    }
    else
    {
      (void)snprintf(text, sizeof(text), "DHT11 FAIL C%u", (unsigned)dht11.status);
      color = MAGENTA;
    }
  }
  else if (dht11.consecutive == 0u)
  {
    (void)snprintf(text, sizeof(text), "DHT11 OK");
    color = GREEN;
  }
  else if (dht11.consecutive <= 2u)
  {
    (void)snprintf(text, sizeof(text), "DHT11 WARN C%u x%u",
                   (unsigned)dht11.status, (unsigned)dht11.consecutive);
    color = YELLOW;
  }
  else
  {
    (void)snprintf(text, sizeof(text), "DHT11 FAIL C%u x%u",
                   (unsigned)dht11.status, (unsigned)dht11.consecutive);
    color = MAGENTA;
  }

  if (UI_SetText(UI_LINE_STATUS, text) != 0u)
  {
    UI_DrawLine(UI_LINE_STATUS, color);
  }
  else if (s_line[UI_LINE_STATUS].fg != color)
  {
    UI_DrawLine(UI_LINE_STATUS, color);
  }
}

/* Exported functions --------------------------------------------------------*/
/**
  * @brief  画好底色与固定内容，之后由 UI_Refresh 做局部刷新。
  */
void UI_Init(void)
{
  uint8_t i;

  LCD_Clear(WHITE);                                     /* 先整屏白底 */
  /* 注意：LCD_Fill 的 xend / yend 是"结束坐标+1"，这里直接传宽高即可覆盖到底 */
  LCD_Fill(0u, UI_TOP_HEIGHT, lcddev.width, lcddev.height, BLUE);

  for (i = 0u; i < UI_LINE_COUNT; i++)
  {
    s_line[i].drawn = 0u;
    s_line[i].text[0] = '\0';
  }

  (void)UI_SetText(UI_LINE_TITLE, "USART Clock + DHT11 Monitor");
  UI_DrawLine(UI_LINE_TITLE, BLACK);

  (void)UI_SetText(UI_LINE_LINK, "USART1 115200 8N1");
  UI_DrawLine(UI_LINE_LINK, LGRAY);
}

/**
  * @brief  主循环调用的刷新入口。内部有 50 ms 节流，可以频繁调用。
  */
void UI_Refresh(void)
{
  static uint32_t last_tick = 0u;
  ClockTime_t     now;
  char            text[UI_LINE_MAX];
  uint32_t        tick = HAL_GetTick();

  if ((uint32_t)(tick - last_tick) < UI_REFRESH_MS)
  {
    return;
  }
  last_tick = tick;

  Clock_Get(&now);

  /* 大字体时间 */
  (void)snprintf(text, sizeof(text), "%02u:%02u:%02u",
                 (unsigned)now.hour, (unsigned)now.minute, (unsigned)now.second);
  if (UI_SetText(UI_LINE_TIME, text) != 0u)
  {
    UI_DrawLine(UI_LINE_TIME, RED);
  }

  /* 日期与星期：固定 21 字符，星期名右侧补空格，避免旧字符残留 */
  (void)snprintf(text, sizeof(text), "20%02u-%02u-%02u  %-9s",
                 (unsigned)now.year, (unsigned)now.month, (unsigned)now.day,
                 Clock_WeekdayName(now.weekday));
  if (UI_SetText(UI_LINE_DATE, text) != 0u)
  {
    UI_DrawLine(UI_LINE_DATE, BLACK);
  }

  /* 温度 / 湿度：无效时显示 --，有效时保持上次读数 */
  if (dht11.valid != 0u)
  {
    (void)snprintf(text, sizeof(text), "TEMP %2u C", (unsigned)dht11.raw[2]);
  }
  else
  {
    (void)snprintf(text, sizeof(text), "TEMP -- C");
  }
  if (UI_SetText(UI_LINE_TEMP, text) != 0u)
  {
    UI_DrawLine(UI_LINE_TEMP, WHITE);
  }

  if (dht11.valid != 0u)
  {
    (void)snprintf(text, sizeof(text), "HUMI %2u %%", (unsigned)dht11.raw[0]);
  }
  else
  {
    (void)snprintf(text, sizeof(text), "HUMI -- %%");
  }
  if (UI_SetText(UI_LINE_HUMI, text) != 0u)
  {
    UI_DrawLine(UI_LINE_HUMI, WHITE);
  }

  UI_UpdateSensorStatus();

  /* 采样统计：次数 / 成功 / 失败 */
  (void)snprintf(text, sizeof(text), "ATT %u OK %u F %u",
                 (unsigned)dht11.attempts, (unsigned)dht11.successes,
                 (unsigned)dht11.failures);
  if (UI_SetText(UI_LINE_SENSOR, text) != 0u)
  {
    UI_DrawLine(UI_LINE_SENSOR, LGRAY);
  }

  /* 串口统计：累计包数 / 合法 / 非法，以及最近一次拒绝原因 */
  {
    const UART_ProtoStats_t *stats = UART_Proto_GetStats();
    unsigned total = (unsigned)(stats->packets_ok + stats->packets_rejected);

    if (stats->packets_rejected == 0u)
    {
      (void)snprintf(text, sizeof(text), "PKT %u OK %u",
                     total, (unsigned)stats->packets_ok);
    }
    else
    {
      (void)snprintf(text, sizeof(text), "PKT %u OK %u REJ %u C%u",
                     total, (unsigned)stats->packets_ok,
                     (unsigned)stats->packets_rejected,
                     (unsigned)stats->last_reject);
    }
  }
  if (UI_SetText(UI_LINE_PACKET, text) != 0u)
  {
    UI_DrawLine(UI_LINE_PACKET, LGRAY);
  }

  /* 上报统计：串口参数 + 已发出的 ENV 行数 / ERR 行数 */
  {
    uint32_t env_lines = 0u;
    uint32_t err_lines = 0u;

    WebReport_GetCounts(&env_lines, &err_lines);
    (void)snprintf(text, sizeof(text), "115200 8N1 ENV%lu ERR%lu",
                   (unsigned long)env_lines, (unsigned long)err_lines);
  }
  if (UI_SetText(UI_LINE_LINK, text) != 0u)
  {
    UI_DrawLine(UI_LINE_LINK, LGRAY);
  }
}
