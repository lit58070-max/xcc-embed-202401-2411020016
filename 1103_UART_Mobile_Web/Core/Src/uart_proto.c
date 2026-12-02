/**
  ******************************************************************************
  * @file    uart_proto.c
  * @brief   USART1 校时链路实现（ACL 改为文本行版本）。
  *
  *          职责划分（与实验要求“主循环与中断合理分工”对应）：
  *          中断里做最快、最短的事：收 1 字节、入队、生成一行 "ACK,<n>" 入发送队列、
  *          再挂接收。主循环里做耗时的事：把队列里的字节发出去、装配 7 字节整包、
  *          校验、回报 "TIME,OK" / "TIME,INVALID,<code>"、刷新显示。
  *          任何一步都不会在中断里等待串口发送完成。
  ******************************************************************************
  */

/* Includes ------------------------------------------------------------------*/
#include "uart_proto.h"
#include "clock_time.h"
#include "usart.h"
#include <stdio.h>

/* Private define ------------------------------------------------------------*/
#define UART_PROTO_RX_MASK      (UART_PROTO_RX_SIZE - 1u)
#define UART_PROTO_TX_MASK      (UART_PROTO_TX_SIZE - 1u)
#define UART_PROTO_TX_TIMEOUT   50u

/* Private variables ---------------------------------------------------------*/
/* 接收环形队列：中断写 head，主循环写 tail */
static uint8_t           s_rx_buf[UART_PROTO_RX_SIZE];
static volatile uint16_t s_rx_head;
static volatile uint16_t s_rx_tail;
static uint8_t           s_rx_byte;

/* 发送环形队列（存字节，内容是可以混排的完整文本行）：中断与主循环都写 head，
   主循环写 tail */
static uint8_t           s_tx_buf[UART_PROTO_TX_SIZE];
static volatile uint16_t s_tx_head;
static volatile uint16_t s_tx_tail;

/* 累计计数：每收到 1 字节加 1，低 8 位即协议要求的回绕计数 */
static volatile uint32_t s_ack_count;

/* 整包装配缓冲 */
static uint8_t           s_packet[CLOCK_PACKET_LEN];
static uint8_t           s_packet_len;
static uint32_t          s_last_rx_tick;

static UART_ProtoStats_t s_stats;

/* Private functions ---------------------------------------------------------*/
/**
  * @brief  把 1 个字节写入发送队列。调用者必须已进入临界区。
  */
static void UART_Proto_PutByte(uint8_t value)
{
  s_tx_buf[s_tx_head] = value;
  __DMB();                        /* 先写数据，再发布头指针 */
  s_tx_head = (uint16_t)((s_tx_head + 1u) & UART_PROTO_TX_MASK);
}

/**
  * @brief  生成一行 "ACK,<n>" 并入队。中断里手工转十进制，不调用 printf。
  */
static void UART_Proto_QueueAck(uint8_t value)
{
  char    line[8];
  uint8_t n = 0u;
  uint8_t v = value;

  line[n++] = 'A';
  line[n++] = 'C';
  line[n++] = 'K';
  line[n++] = ',';

  if (v >= 100u)
  {
    line[n++] = (char)('0' + (v / 100u));
    v = (uint8_t)(v % 100u);
    line[n++] = (char)('0' + (v / 10u));
    line[n++] = (char)('0' + (v % 10u));
  }
  else if (v >= 10u)
  {
    line[n++] = (char)('0' + (v / 10u));
    line[n++] = (char)('0' + (v % 10u));
  }
  else
  {
    line[n++] = (char)('0' + v);
  }

  line[n] = '\0';
  (void)UART_Proto_SendLine(line);
}

/**
  * @brief  主循环发送队列内容，每次最多 UART_PROTO_TX_BATCH 个字节。
  */
static void UART_Proto_FlushAck(void)
{
  uint8_t  batch[UART_PROTO_TX_BATCH];
  uint16_t head;
  uint16_t tail;
  uint16_t count = 0u;
  uint16_t next_tail;

  head = s_tx_head;
  tail = s_tx_tail;

  while ((tail != head) && (count < UART_PROTO_TX_BATCH))
  {
    batch[count] = s_tx_buf[tail];
    count++;
    tail = (uint16_t)((tail + 1u) & UART_PROTO_TX_MASK);
  }

  if (count == 0u)
  {
    return;
  }

  /* 只有真正发送成功才推进尾指针，失败时下一轮重试 */
  if (HAL_UART_Transmit(&huart1, batch, count, UART_PROTO_TX_TIMEOUT) == HAL_OK)
  {
    next_tail = (uint16_t)((s_tx_tail + count) & UART_PROTO_TX_MASK);
    __DMB();
    s_tx_tail = next_tail;
  }
}

/**
  * @brief  取出一包完整数据交给时钟模块检查、生效，并把结果以文本回报。
  */
static void UART_Proto_DispatchPacket(void)
{
  ClockParseResult_t result;
  char               line[24];

  result = Clock_ApplyPacket(s_packet);

  if (result == CLOCK_PARSE_OK)
  {
    s_stats.packets_ok++;
    s_stats.last_result = 0u;
    (void)UART_Proto_SendLine("TIME,OK");
  }
  else
  {
    s_stats.packets_rejected++;
    s_stats.last_reject = (uint8_t)result;
    s_stats.last_result = (uint8_t)result;
    (void)snprintf(line, sizeof(line), "TIME,INVALID,%u", (unsigned)result);
    (void)UART_Proto_SendLine(line);
  }
}

/**
  * @brief  主循环侧：从接收队列取字节，凑满 7 个就整包处理。
  */
static void UART_Proto_ConsumeRx(void)
{
  uint16_t head;
  uint16_t tail;
  uint8_t  byte;

  head = s_rx_head;
  tail = s_rx_tail;

  while (tail != head)
  {
    byte = s_rx_buf[tail];
    tail = (uint16_t)((tail + 1u) & UART_PROTO_RX_MASK);

    s_last_rx_tick = HAL_GetTick();

    if (s_packet_len < CLOCK_PACKET_LEN)
    {
      s_packet[s_packet_len] = byte;
      s_packet_len++;

      if (s_packet_len >= CLOCK_PACKET_LEN)
      {
        UART_Proto_DispatchPacket();
        s_packet_len = 0u;        /* 固定 7 字节一组，组间天然对齐 */
      }
    }
  }

  s_rx_tail = tail;
  __DMB();
}

/* Exported functions --------------------------------------------------------*/
/**
  * @brief  启动接收中断。此函数必须在 USART1 初始化之后调用。
  * @note   本函数只负责挂接收；上电问候行由 WebReport_Init() 以文本行发出，
  *         因为上行文本与下行 7 字节分组是两条独立方向，互不影响。
  */
void UART_Proto_Init(void)
{
  s_rx_head = 0u;
  s_rx_tail = 0u;
  s_tx_head = 0u;
  s_tx_tail = 0u;
  s_ack_count = 0u;
  s_packet_len = 0u;
  s_last_rx_tick = HAL_GetTick();

  s_stats.rx_bytes = 0u;
  s_stats.ack_lines = 0u;
  s_stats.ack_value = 0u;
  s_stats.packets_ok = 0u;
  s_stats.packets_rejected = 0u;
  s_stats.last_reject = 0u;
  s_stats.tx_dropped = 0u;
  s_stats.last_result = 0u;

  if (HAL_UART_Receive_IT(&huart1, &s_rx_byte, 1u) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief  主循环任务：先发队列里的文本，再装配整包。
  */
void UART_Proto_Process(void)
{
  /* 半包静默超时：防止少发 1 个字节后，后续数据永远错位 */
  if ((s_packet_len > 0u) &&
      ((uint32_t)(HAL_GetTick() - s_last_rx_tick) > UART_PROTO_IDLE_RESET_MS))
  {
    s_packet_len = 0u;
  }

  UART_Proto_FlushAck();
  UART_Proto_ConsumeRx();
}

const UART_ProtoStats_t *UART_Proto_GetStats(void)
{
  return &s_stats;
}

uint8_t UART_Proto_SendLine(const char *line)
{
  uint16_t len = 0u;
  uint16_t used;
  uint16_t free_bytes;
  uint16_t i;
  uint32_t primask;

  if (line == NULL)
  {
    return 0u;
  }

  while ((line[len] != '\0') && (len < UART_PROTO_LINE_MAX))
  {
    len++;
  }

  primask = __get_PRIMASK();
  __disable_irq();

  used       = (uint16_t)((s_tx_head - s_tx_tail) & UART_PROTO_TX_MASK);
  free_bytes = (uint16_t)((UART_PROTO_TX_SIZE - 1u) - used);

  if (free_bytes < (uint16_t)(len + 2u))
  {
    /* 空间不足就整行丢弃：宁可丢一整行，也不能让上位机收到半行 */
    s_stats.tx_dropped++;
    if (primask == 0u)
    {
      __enable_irq();
    }
    return 0u;
  }

  for (i = 0u; i < len; i++)
  {
    UART_Proto_PutByte((uint8_t)line[i]);
  }
  UART_Proto_PutByte((uint8_t)'\r');
  UART_Proto_PutByte((uint8_t)'\n');

  if (primask == 0u)
  {
    __enable_irq();
  }
  return 1u;
}

/* HAL callbacks -------------------------------------------------------------*/
/**
  * @brief  USART1 接收完成回调（由 HAL_UART_IRQHandler 调用）。
  * @note   这里只做 4 件短事：入接收队列、累加计数、生成一行 ACK 入队、重新挂接收。
  */
void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)
{
  uint16_t next;

  if (huart->Instance != USART1)
  {
    return;
  }

  next = (uint16_t)((s_rx_head + 1u) & UART_PROTO_RX_MASK);

  if (next != s_rx_tail)
  {
    s_rx_buf[s_rx_head] = s_rx_byte;
    __DMB();
    s_rx_head = next;
  }

  s_stats.rx_bytes++;

  /*
    应答 = 累计计数 & 0xFF，以文本 "ACK,<n>" 发出。第 1 个字节回 ACK,1，
    第 256 个字节回 ACK,0，因此 40 组 7 字节共 280 个应答，可以看到计数回绕一次。
    注意：上位机应当在一次事务里数"收到几行 ACK"，而不是拿计数值除以 7。
  */
  s_ack_count++;
  s_stats.ack_value = (uint8_t)(s_ack_count & 0xFFu);
  UART_Proto_QueueAck(s_stats.ack_value);
  s_stats.ack_lines++;

  /* 必须再次挂接收，否则只能收到第一个字节 */
  (void)HAL_UART_Receive_IT(&huart1, &s_rx_byte, 1u);
}

/**
  * @brief  串口错误回调：溢出等错误会中止当前接收，这里清标志并重新挂接收。
  */
void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart)
{
  if (huart->Instance == USART1)
  {
    __HAL_UART_CLEAR_OREFLAG(huart);
    (void)HAL_UART_Receive_IT(&huart1, &s_rx_byte, 1u);
  }
}
