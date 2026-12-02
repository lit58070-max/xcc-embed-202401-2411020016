@echo off
chcp 65001 >nul
cd /d "%~dp0"
title UART2 上位机

echo ============================================================
echo   UART2 串口上报 + 网页监测  启动器
echo ============================================================
echo.

python -c "import serial" 2>nul
if errorlevel 1 (
    echo 未检测到 pyserial，正在安装……
    python -m pip install pyserial
    echo.
)

echo 当前电脑上的串口：
echo ------------------------------------------------------------
python server.py --list
echo ------------------------------------------------------------
echo.
echo 请填写开发板所在的串口名（例如 COM22）。
echo 直接按回车 = 进入演示模式（不需要开发板，页面数字是示意值）。
echo.
set /p PORT=串口名: 

echo.
if "%PORT%"=="" (
    echo [演示模式] 启动中……
    python server.py --demo
) else (
    echo [真实串口] 使用 %PORT% 启动中……
    python server.py --port %PORT%
)

echo.
echo 服务已退出。按任意键关闭窗口。
pause >nul
