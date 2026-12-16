@echo off
chcp 65001 >nul
setlocal
title 启用测试签名 (test-signing)

echo ============================================================
echo   启用测试签名 (test-signing)
echo   用于加载自签名内核驱动（AnchorFilter）
echo ============================================================
echo.

net session >nul 2>&1
if %errorlevel% neq 0 (
    echo [错误] 请以管理员身份运行本脚本。
    pause
    exit /b 1
)

echo 正在启用测试签名...
bcdedit /set testsigning on
if %errorlevel% neq 0 (
    echo [错误] 启用失败（可能因安全启动 Secure Boot 开启，或系统策略限制）。
    pause
    exit /b 1
)

echo.
echo 测试签名已启用。需要重启才能生效。
echo.
choice /c YN /m "现在立即重启？(Y/N)"
if %errorlevel% equ 1 (
    shutdown /r /t 5 /c "重启以启用测试签名..."
    echo 系统将在 5 秒后重启。
) else (
    echo 已跳过重启。请稍后手动重启以生效。
)
pause
