@echo off
rem Start the auto time-sync daemon for the STM32 board.
rem Double-click this file, or put a shortcut in shell:startup to run at logon.
cd /d "%~dp0"
"C:\Users\taojie\AppData\Local\Programs\Python\Python312\python.exe" auto_sync.py --keepalive 30
echo.
echo The daemon has stopped. Press any key to close this window.
pause >nul
