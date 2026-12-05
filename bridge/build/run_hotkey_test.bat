@echo off
chcp 65001 >nul
title CSP Hotkey Test
rem 手工热键测试：循环启动事件客户端，断开后自动重连。
rem 放在 build/ 是为了让日志落在 build\*.log（.gitignore 已忽略），不会被误提交。
cd /d "%~dp0.."
:loop
python "%~dp0..\client\csp_event_client.py" --log "%~dp0hotkey_test_live.log" --wait 200
echo.
echo 客户端退出，3 秒后重启…
timeout /t 3 >nul
goto loop
