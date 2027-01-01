@echo off
chcp 65001 >nul
setlocal
cd /d "%~dp0"
echo 正在启动本地注入测试（免脚本地址，使用原生客户端选择器）...
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0runtime\local-inject-launch.ps1" -Mode choose
if errorlevel 1 (
  echo.
  echo 本地注入测试启动失败，请查看上方提示。
  pause
)
