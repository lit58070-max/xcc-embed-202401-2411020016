/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : USART 校时 + DHT11 环境监测。
  *
  *  硬件分工：
  *    USART1  PA9/PA10  115200 8N1   接收 7 字节校时包，逐字节返回累计计数
  *    TIM6    1 Hz      软件时钟走时（未使用 RTC）
  *    TIM7    1 kHz     板载 6 位数码管动态扫描（FSMC 0x68000000）
  *    FSMC    NE4       ILI9341 LCD（0x6C000000）
  *    PE0/1/2 下降沿    分别手动调整时 / 分 / 秒
  *    PC13    单总线    DHT11，EXTI 双沿 + DWT 时间戳，非阻塞采集
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "rtc.h"
#include "tim.h"
#include "usart.h"
#include "gpio.h"
#include "fsmc.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include "lcd.h"
#include "clock_time.h"
#include "uart_proto.h"
#include "dht11.h"
#include "ui_lcd.h"
#include "web_report.h"
#include "rtc.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
#define SEG_BASE_ADDR     0x68000000u   /* 数码管所在 FSMC Bank1 NE3 */
#define KEY_DEBOUNCE_MS   60u           /* 按键去抖窗口，中断里不做延时 */
/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/

/* USER CODE BEGIN PV */
static volatile uint16_t *const s_seg = (volatile uint16_t *)SEG_BASE_ADDR;

/* 共阳数码管段码：0-9 */
static const uint8_t s_seg_code[10] =
{
  0xC0u, 0xF9u, 0xA4u, 0xB0u, 0x99u, 0x92u, 0x82u, 0xF8u, 0x80u, 0x90u
};

/* 位选码：6 位依次有效（低电平选中） */
static const uint8_t s_seg_pos[6] =
{
  0xFEu, 0xFDu, 0xFBu, 0xF7u, 0xEFu, 0xDFu
};

/* 待扫描的 6 个数字：时十、时个、分十、分个、秒十、秒个 */
static volatile uint8_t s_seg_digit[6];
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
/* USER CODE BEGIN PFP */
static void Seg_Update(void);
/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */

/**
  * @brief  把当前时分秒拆成 6 个数字，供 TIM7 扫描使用。
  * @note   TIM6 的优先级(0)高于 TIM7(6)，写这 6 个字节时不会被扫描中断打断。
  */
static void Seg_Update(void)
{
  ClockTime_t now;

  Clock_Get(&now);

  s_seg_digit[0] = (uint8_t)(now.hour / 10u);
  s_seg_digit[1] = (uint8_t)(now.hour % 10u);
  s_seg_digit[2] = (uint8_t)(now.minute / 10u);
  s_seg_digit[3] = (uint8_t)(now.minute % 10u);
  s_seg_digit[4] = (uint8_t)(now.second / 10u);
  s_seg_digit[5] = (uint8_t)(now.second % 10u);
}

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_FSMC_Init();
  MX_TIM6_Init();
  MX_TIM7_Init();
  MX_USART1_UART_Init();
  MX_RTC_Init();
  /* USER CODE BEGIN 2 */
  LCD_Init();                 /* 内部有 50 ms 上电延时，依赖 SysTick */
  UI_Init();                  /* 白底 + 蓝底分区与固定文字 */

  Clock_Init(0u, 0u, 0u);     /* 首次上电的初始值：2026-01-01 Thursday 00:00:00；
                                 RTC 备份域有效时此值被忽略，直接沿用 RTC 走时 */
  Seg_Update();

  DHT11_Init();               /* 上电后第一次读取在 2.1 s 之后 */
  UART_Proto_Init();          /* 挂上 USART1 接收中断，并复位发送队列 */
  WebReport_Init();           /* 发一行 Hello,UART2 作为“板子已复位”标志 */

  HAL_TIM_Base_Start_IT(&htim6);
  HAL_TIM_Base_Start_IT(&htim7);
  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
    UART_Proto_Process();     /* 发送 ACK/TIME 文本行 + 装配 7 字节整包 */
    DHT11_Task();             /* 非阻塞推进传感器状态机 */
    WebReport_Task();         /* 有新读数就上报 ENV 行，无新读数立即返回 */
    UI_Refresh();             /* 差异刷新 LCD，内部 50 ms 节流 */
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Configure the main internal regulator output voltage
  */
  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE|RCC_OSCILLATORTYPE_LSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_ON;
  RCC_OscInitStruct.LSEState = RCC_LSE_ON;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLM = 4;
  RCC_OscInitStruct.PLL.PLLN = 168;
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
  RCC_OscInitStruct.PLL.PLLQ = 4;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV4;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV2;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_5) != HAL_OK)
  {
    Error_Handler();
  }
}

/* USER CODE BEGIN 4 */
/**
  * @brief  TIM6 1 Hz 走时 + TIM7 1 kHz 数码管扫描。
  */
void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
  static uint8_t scan_index = 0u;
  uint8_t digit;

  if (htim->Instance == TIM6)
  {
    Clock_Tick1Hz();
    Seg_Update();
    return;
  }

  if (htim->Instance == TIM7)
  {
    digit = s_seg_digit[scan_index];

    /* 第 2、4 位加小数点，形成 时.分.秒 的显示效果 */
    if ((scan_index == 1u) || (scan_index == 3u))
    {
      *s_seg = (uint16_t)(((uint16_t)s_seg_pos[scan_index] << 8) |
                          (s_seg_code[digit] & 0x7Fu));
    }
    else
    {
      *s_seg = (uint16_t)(((uint16_t)s_seg_pos[scan_index] << 8) |
                          s_seg_code[digit]);
    }

    scan_index++;
    if (scan_index >= 6u)
    {
      scan_index = 0u;
    }
  }
}

/**
  * @brief  按键中断：PE0/PE1/PE2 分别调整时、分、秒。
  * @note   用时间戳去抖，不在中断里调用 HAL_Delay。
  */
void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin)
{
  static uint32_t last_tick[3] = { 0u, 0u, 0u };
  uint32_t now = HAL_GetTick();
  uint8_t  index;

  switch (GPIO_Pin)
  {
    case GPIO_PIN_0:
      index = 0u;
      break;

    case GPIO_PIN_1:
      index = 1u;
      break;

    case GPIO_PIN_2:
      index = 2u;
      break;

    default:
      return;
  }

  if ((uint32_t)(now - last_tick[index]) < KEY_DEBOUNCE_MS)
  {
    return;                      /* 抖动，忽略 */
  }
  last_tick[index] = now;

  /* 上拉输入，按下为低电平 */
  if (HAL_GPIO_ReadPin(GPIOE, GPIO_Pin) == GPIO_PIN_RESET)
  {
    Clock_Adjust(index);         /* 0=时 1=分 2=秒，与 CLOCK_FIELD_* 一致 */
    Seg_Update();
  }
}
/* USER CODE END 4 */

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
