@echo off
chcp 65001 >nul
powershell.exe -NoProfile -NoExit -ExecutionPolicy Bypass -Command "Set-Location C:\ExamTest; Write-Host '沙盒 PowerShell 已就绪（当前目录：C:\ExamTest，已启用 ExecutionPolicy Bypass）。'"
