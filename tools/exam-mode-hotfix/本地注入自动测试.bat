@echo off
chcp 65001 >nul
setlocal
cd /d "%~dp0"
echo 正在启动本地注入自动冒烟测试（免脚本地址）...
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0runtime\local-inject-launch.ps1" -Mode auto
if errorlevel 1 (
  echo.
  echo 本地注入自动测试失败，请查看上方提示。
  pause
)
