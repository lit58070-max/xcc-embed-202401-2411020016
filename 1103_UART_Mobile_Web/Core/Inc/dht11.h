/**
  ******************************************************************************
  * @file    dht11.h
  * @brief   DHT11 单总线驱动（非阻塞版本）。
  *
  *          原始参考工程（第 17 章 1701 BitBand DHT11）用阻塞延时逐位读取，
  *          放进本实验会卡住软件时钟、串口接收和数码管扫描，因此改为：
  *          主循环推进状态机，EXTI 双沿中断只记录高电平宽度，DWT 提供微秒时间戳。
  *
  *          引脚：PC13，开漏输出 + 外部上拉（板载 R25），不占用 CPU 忙等。
  ******************************************************************************
  */
#ifndef __DHT11_H
#define __DHT11_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

/* 状态码：同时显示在 LCD 状态行，便于现场判断失败原因 */
#define DHT11_STATUS_OK          0u  /* 本帧读取成功 */
#define DHT11_STATUS_NO_RESP     1u  /* 没有收到 41 个脉冲：器件未接、断线或时序被打断 */
#define DHT11_STATUS_BAD_WIDTH   2u  /* 高电平宽度不合理：总线受干扰或 CPU 被长时间暂停 */
#define DHT11_STATUS_BAD_SUM     3u  /* 低 8 位求和不等于校验字节 */

/* 上电后等待时间与两次读取之间的最小间隔（毫秒），均大于手册要求的 2 秒 */
#define DHT11_POWERUP_MS         2100u
#define DHT11_INTERVAL_MS        2100u
/* 主机拉低总线的时间，手册要求至少 18 ms */
#define DHT11_START_LOW_MS       20u
/* 一帧最长等待时间，正常帧约 4-5 ms */
#define DHT11_FRAME_TIMEOUT_MS   10u

/**
  * @brief 传感器状态。valid 一旦置 1 就不再清零：读取失败时保留上次有效读数。
  */
typedef struct
{
  uint32_t attempts;      /* 采样次数 */
  uint32_t successes;     /* 成功次数 */
  uint32_t failures;      /* 失败次数 */
  uint16_t consecutive;   /* 连续失败次数：1-2 视为瞬时，>=3 视为持续故障 */
  uint8_t  raw[5];        /* 湿度整数、湿度小数、温度整数、温度小数、校验 */
  uint8_t  valid;         /* 是否存在有效历史读数 */
  uint8_t  status;        /* 最近一帧的状态码 */
} DHT11_State;

extern volatile DHT11_State dht11;

void DHT11_Init(void);
void DHT11_Task(void);
void DHT11_EdgeIRQ(void);

#ifdef __cplusplus
}
#endif

#endif /* __DHT11_H */
