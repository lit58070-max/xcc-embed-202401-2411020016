/**
  ******************************************************************************
  * @file    web_report.h
  * @brief   向电脑上位机上报环境数据的文本行模块。
  *
  *          上行报文（每条以 CR LF 结尾，纯 ASCII，便于网页与串口助手阅读）：
  *              Hello,UART2                    上电一次，标识开发板复位
  *              ENV,<seq>,<temp>,<humi>,OK     一次有效测量一行，seq 从 1 递增
  *              ERR,DHT11,<code>               采集失败，code 为 DHT11_STATUS_*
  *
  *          说明：
  *          1. 上报只在主循环里做，中断不参与，绝不阻塞采样与显示；
  *          2. 失败时只发 ERR，不填 0，避免把故障伪装成一次 0 度测量；
  *          3. 所有行都走 UART_Proto_SendLine()，与 ACK/TIME 共用一条发送队列，
  *             整行原子入队，不会出现两条报文互相插字。
  ******************************************************************************
  */
#ifndef __WEB_REPORT_H
#define __WEB_REPORT_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

/**
  * @brief  上电初始化：清零序号与统计，并发出 Hello,UART2 复位标志行。
  * @note   必须在 UART_Proto_Init() 之后调用（发送队列在那里复位）。
  */
void WebReport_Init(void);

/**
  * @brief  主循环任务。轮询采样计数，有新结果才组一行上报，无新结果立即返回。
  */
void WebReport_Task(void);

/** @brief 当前上报序号，供 LCD 显示。 */
uint32_t WebReport_Seq(void);

/** @brief 取上报行数统计：env_lines = ENV 行，err_lines = ERR 行。 */
void WebReport_GetCounts(uint32_t *env_lines, uint32_t *err_lines);

#ifdef __cplusplus
}
#endif

#endif /* __WEB_REPORT_H */
