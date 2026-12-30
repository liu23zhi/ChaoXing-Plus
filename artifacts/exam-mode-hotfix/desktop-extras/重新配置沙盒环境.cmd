@echo off
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "C:\TestFiles\hotfix\internal\sandbox-setup.ps1"
if errorlevel 1 pause
