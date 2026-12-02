/**
  ******************************************************************************
  * @file    uart_proto.h
  * @brief   USART1 校时链路：中断收字节、逐字节累计应答、主循环装配完整包。
  *
  *          与回显实验的区别：
  *          回显把收到的字节原样送回；本实验每收到 1 个字节，返回一行文本
  *          "ACK,<n>"（n = 1,2,3,...,255,0,1,... 自然回绕），让上位机确认
  *          收齐了几个字节；字节本身的含义由 7 字节下行协议解释。
  *
  *          校时结果同样以文本回报：
  *              TIME,OK              整包合法并已生效
  *              TIME,INVALID,<code>  整包被拒，code = ClockParseResult_t 的 1..7
  *
  *          改用文本应答的原因：二进制计数字节与 ASCII 报文混在一条链路上时，
  *          上位机无法区分"计数值 0x45"和字符 'E'，调试与抓包都不可读。
  ******************************************************************************
  */
#ifndef __UART_PROTO_H
#define __UART_PROTO_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

/* 接收 / 发送缓冲区长度（2 的幂，便于取模） */
#define UART_PROTO_RX_SIZE      128u
#define UART_PROTO_TX_SIZE      512u

/* 每次主循环最多连续发送的字节数，避免长时间占用主循环 */
#define UART_PROTO_TX_BATCH     32u

/* 半包静默超时：超过该时间没有新字节，丢弃未凑满的残包（毫秒）。
   只丢弃"半个包"，不改变 7 字节整包语义；用于从少发、误发中自动恢复。 */
#define UART_PROTO_IDLE_RESET_MS 500u

/* 单行文本的最大字符数（不含 CR LF）。超过则整行丢弃，防止半行上总线。 */
#define UART_PROTO_LINE_MAX     64u

/**
  * @brief 校时链路统计，供 LCD 状态行与实验记录使用。
  */
typedef struct
{
  volatile uint32_t rx_bytes;         /* 累计收到的字节数 */
  volatile uint32_t ack_lines;        /* 累计发出的 ACK 文本行数 */
  volatile uint8_t  ack_value;        /* 最近一行 ACK 里的计数（0..255 回绕） */
  uint32_t          packets_ok;       /* 合法并已生效的整包数 */
  uint32_t          packets_rejected; /* 被整包拒绝的包数 */
  uint8_t           last_reject;      /* 最近一次拒绝原因（ClockParseResult_t，0 表示成功） */
  uint32_t          tx_dropped;       /* 发送队列满导致整行被丢弃的次数 */
  uint8_t           last_result;      /* 最近一次校时结果，0 = OK */
} UART_ProtoStats_t;

void                     UART_Proto_Init(void);
void                     UART_Proto_Process(void);
const UART_ProtoStats_t *UART_Proto_GetStats(void);

/**
  * @brief  把一整行文本排队发送，函数自动补 CR LF。
  * @param  line 以 '\0' 结尾、长度不超过 UART_PROTO_LINE_MAX 的 ASCII 字符串
  * @retval 1 = 已整行入队；0 = 空间不足被整行丢弃（计入 tx_dropped）
  * @note   可在主循环和中断中调用；队列满时绝不写半行。
  */
uint8_t                  UART_Proto_SendLine(const char *line);

#ifdef __cplusplus
}
#endif

#endif /* __UART_PROTO_H */
