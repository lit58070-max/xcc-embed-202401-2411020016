# xcc-embed-202401-2411020016

**202401-2411020016-杨柳**

## 实验列表

| 目录 | 实验内容 | 开发板 |
|---|---|---|
| `0501_LedWater` | LED 流水灯（GPIO 输出、数组遍历、延时控制） | STM32F407ZET6 |
| `0602_MatrixKey` | 4×3 矩阵键盘点灯（行列扫描、消抖、多键功能） | STM32F407ZET6 |
| `08-10_02_PWM_BreathingLED` | 定时中断驱动流水灯（TIM3 10ms 节拍）+ 外部中断换挡（PE0）+ PWM 呼吸灯（TIM10_CH1 / PF6） | STM32F407ZET6 |
| `1103_UART_Mobile_Web` | 数码管 + ILI9341 LCD 双显示时钟（TIM6 1Hz 走时 / TIM7 1kHz 扫描）+ DHT11 温湿度采集 + UART 校时协议 + 手机网页监控 | STM32F407ZET6 |

## 开发环境

| 项目 | 版本 / 说明 |
|---|---|
| IDE | STM32CubeIDE 1.19.0 |
| 配置工具 | STM32CubeMX 6.18 |
| HAL 库 | STM32Cube FW_F4 V1.28.3 |
| 主控 | STM32F407ZET6（LQFP144，512KB Flash） |
| 时钟 | 多数工程：HSE 8MHz → PLL → 168MHz（APB1 42MHz / APB2 84MHz） |
| 下载器 | DAP-Link（CMSIS-DAP，SWD 四线） |

> 说明：`08-10_02_PWM_BreathingLED` 使用的是 **HSI 16MHz** 经 PLL（M=8、N=168、P=2）倍频到 168MHz，
> 不依赖外部晶振。其余工程使用 HSE 8MHz。

## 目录说明

每个实验目录下：

```
XXXX_实验名/
├── Core/            应用代码（main.c 在 Core/Src 下）
├── Drivers/         HAL 库与 CMSIS
├── *.ioc            STM32CubeMX 工程配置
├── .cproject        CubeIDE 工程文件
├── README.md        实验说明
└── screenshots/     现象截图
```

编译产物（`Debug/`、`*.o`、`*.elf`、`*.hex` 等）已由 `.gitignore` 排除，不纳入版本管理。

### 1103_UART_Mobile_Web 的附加目录

| 目录 | 内容 |
|---|---|
| `web/` | Python 本地网页服务器（`server.py` + `static`），手机与 PC 在同一局域网内打开网页即可设置时间并下发到板子 |
| `Tools/` | PC 端校时脚本（`pc_set_time.py`、`sync_pc_time.ps1`、`auto_sync.py`），用于把电脑当前时间通过串口写入板子 |

运行网页服务前先安装依赖：

```bash
cd web
pip install -r requirements.txt
python server.py
```
