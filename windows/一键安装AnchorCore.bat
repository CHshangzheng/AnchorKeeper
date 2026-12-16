@echo off
chcp 65001 >nul
setlocal
title AnchorCore 一键安装
net session >nul 2>&1
if %errorlevel% neq 0 (
  powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
  exit /b
)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install_core.ps1" %*
echo.
timeout /t 15 /nobreak >nul