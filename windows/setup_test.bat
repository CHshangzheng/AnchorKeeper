@echo off
chcp 65001 >nul
setlocal
title AnchorFilter 测试准备

:: 自提权：若非管理员，则用 UAC 重新以管理员启动自己
net session >nul 2>&1
if %errorlevel% neq 0 (
    echo 正在请求管理员权限...
    powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
    exit /b
)

echo === AnchorFilter 测试准备 ===
echo [1/5] 启用测试签名...
bcdedit /set testsigning on
if %errorlevel% neq 0 (
    echo [错误] 启用测试签名失败。若安全启动 Secure Boot 开启则无法使用测试签名。
    pause
    exit /b 1
)

echo [2/5] 下载测试包...
mkdir C:\anchortest 2>nul
powershell -NoProfile -c "$ProgressPreference='SilentlyContinue'; iwr http://10.0.2.2:8000/AnchorFilter_signed.sys -OutFile C:\anchortest\AnchorFilter_signed.sys -UseBasicParsing"
powershell -NoProfile -c "$ProgressPreference='SilentlyContinue'; iwr http://10.0.2.2:8000/PCKiller_signed.sys -OutFile C:\anchortest\PCKiller_signed.sys -UseBasicParsing"
powershell -NoProfile -c "$ProgressPreference='SilentlyContinue'; iwr http://10.0.2.2:8000/pckc.exe -OutFile C:\anchortest\pckc.exe -UseBasicParsing"
powershell -NoProfile -c "$ProgressPreference='SilentlyContinue'; iwr http://10.0.2.2:8000/test_anchor.ps1 -OutFile C:\anchortest\test_anchor.ps1 -UseBasicParsing"
dir C:\anchortest

echo [3/5] 注册开机测试任务（SYSTEM）...
schtasks /create /tn AnchorTest /tr "powershell -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File C:\anchortest\test_anchor.ps1" /sc onstart /ru SYSTEM /rl highest /f
if %errorlevel% neq 0 (
    echo [错误] 注册计划任务失败。
    pause
    exit /b 1
)

echo [4/5] 提示: 测试将在重启后自动执行并回传结果
echo [5/5] 重启...
shutdown /r /t 5
