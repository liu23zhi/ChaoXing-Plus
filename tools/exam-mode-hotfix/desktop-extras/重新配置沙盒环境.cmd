@echo off
chcp 65001 >nul
echo 正在重新配置沙盒测试环境...
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "C:\TestFiles\hotfix\internal\sandbox-setup.ps1"
if errorlevel 1 pause
