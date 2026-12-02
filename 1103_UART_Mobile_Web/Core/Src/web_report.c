/**
  ******************************************************************************
  * @file    web_report.c
  * @brief   环境数据文本上报实现。
  *
  *          触发方式：主循环轮询 dht11.successes / dht11.failures 的变化。
  *          DHT11 采样间隔 2.1 s，而主循环一圈远快于 1 ms，所以轮询不会漏事件，
  *          也不需要改动 dht11.c 里的中断代码（那里只打时间戳，不做任何打印）。
  ******************************************************************************
  */

/* Includes ------------------------------------------------------------------*/
#include "web_report.h"
#include "dht11.h"
#include "uart_proto.h"
#include <stdio.h>

/* Private variables ---------------------------------------------------------*/
static uint32_t s_seq;              /* ENV 序号，从 1 开始 */
static uint32_t s_env_lines;        /* 成功入队的 ENV 行数 */
static uint32_t s_err_lines;        /* 成功入队的 ERR 行数 */
static uint32_t s_seen_successes;   /* 上一次看到的成功计数 */
static uint32_t s_seen_failures;    /* 上一次看到的失败计数 */

/* Private functions ---------------------------------------------------------*/
/**
  * @brief  组一条 ENV 行并排队发送。
  * @note   DHT11 数据布局见 dht11.h：raw[0] 湿度整数、raw[1] 湿度小数、
  *         raw[2] 温度整数、raw[3] 温度小数，所以这里可直接拼成 "14.2"。
  */
static void WebReport_SendEnv(void)
{
  char line[48];

  s_seq++;

  (void)snprintf(line, sizeof(line), "ENV,%lu,%u.%u,%u.%u,OK",
                 (unsigned long)s_seq,
                 (unsigned)dht11.raw[2], (unsigned)dht11.raw[3],
                 (unsigned)dht11.raw[0], (unsigned)dht11.raw[1]);

  if (UART_Proto_SendLine(line) != 0u)
  {
    s_env_lines++;
  }
}

/**
  * @brief  组一条 ERR 行并排队发送。错误码沿用 DHT11_STATUS_*：1 无响应、2 位宽错、3 校验错。
  */
static void WebReport_SendErr(void)
{
  char line[24];

  (void)snprintf(line, sizeof(line), "ERR,DHT11,%u", (unsigned)dht11.status);

  if (UART_Proto_SendLine(line) != 0u)
  {
    s_err_lines++;
  }
}

/* Exported functions --------------------------------------------------------*/
void WebReport_Init(void)
{
  s_seq            = 0u;
  s_env_lines      = 0u;
  s_err_lines      = 0u;
  s_seen_successes = dht11.successes;
  s_seen_failures  = dht11.failures;

  /* 复位标志行：上位机看到 Hello 就知道板子重启过，
     应把"已校时"的旧结论清掉，等待新的 TIME,OK。 */
  (void)UART_Proto_SendLine("Hello,UART2");
}

void WebReport_Task(void)
{
  uint32_t ok   = dht11.successes;
  uint32_t fail = dht11.failures;

  if (ok != s_seen_successes)
  {
    s_seen_successes = ok;
    WebReport_SendEnv();       /* 成功优先：先把这次真实读数发出去 */
    return;
  }

  if (fail != s_seen_failures)
  {
    s_seen_failures = fail;
    WebReport_SendErr();
  }
}

uint32_t WebReport_Seq(void)
{
  return s_seq;
}

void WebReport_GetCounts(uint32_t *env_lines, uint32_t *err_lines)
{
  if (env_lines != NULL)
  {
    *env_lines = s_env_lines;
  }

  if (err_lines != NULL)
  {
    *err_lines = s_err_lines;
  }
}
