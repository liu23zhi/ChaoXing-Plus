@echo off
chcp 65001 >nul
setlocal enabledelayedexpansion
set "ROOT=%USERPROFILE%\Desktop\ExamTest-Logs"
if not exist "%ROOT%" (
  echo 尚未生成任何诊断日志目录，请先运行「正式考试诊断启动.bat」或「本地注入测试.bat」。
  pause
  exit /b 1
)
set "LATEST="
for /f "delims=" %%D in ('dir /b /ad /o-d "%ROOT%" 2^>nul') do if not defined LATEST set "LATEST=%%D"
if not defined LATEST (
  echo 在 ExamTest-Logs 中未找到任何诊断会话目录。
  pause
  exit /b 1
)
echo 正在打开最新诊断目录：%ROOT%\%LATEST%
start "" explorer.exe "%ROOT%\%LATEST%"
