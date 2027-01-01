@echo off
chcp 65001 >nul
setlocal
echo 正在准备 Windows 考试测试沙盒环境...
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0internal\start-exam-sandbox.ps1"
if errorlevel 1 (
  echo.
  echo 准备考试测试沙盒失败，请查看上方错误提示。
  pause
)
