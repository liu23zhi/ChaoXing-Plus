@echo off
chcp 65001 >nul
setlocal
cd /d "%~dp0"
echo 正在启动考试模式全量诊断（中文日志 + 崩溃与按键观测）...
echo 提示：仅复制题库后台生成的 https:// 脚本地址，请勿粘贴 PowerShell 下载命令。
if not "%*"=="" echo 已透传附加宿主参数：%*
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0runtime\diagnose-launch.ps1" %*
echo.
echo 本次诊断已结束，请打开桌面 ExamTest-Logs 下的最新目录查看 SUMMARY.txt 与完整日志。
pause
