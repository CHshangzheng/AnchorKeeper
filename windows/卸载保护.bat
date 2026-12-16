@echo off
chcp 65001 >nul
setlocal
title AnchorFilter 内核防删除 - 卸载

echo ============================================================
echo   AnchorFilter 内核级防删除驱动  卸载
echo ============================================================
echo.

net session >nul 2>&1
if %errorlevel% neq 0 (
    echo [错误] 请以管理员身份运行本脚本。
    pause
    exit /b 1
)

echo [1/2] 停止并删除驱动服务...
sc stop AnchorFilter >nul 2>&1
if %errorlevel% equ 0 (
    echo        驱动已停止。
) else (
    echo        驱动当前已加载且不可热卸载（内核保护设计如此）。
    echo        服务将在重启后移除。
)
sc delete AnchorFilter
if %errorlevel% neq 0 (
    echo [警告] 删除服务失败：%errorlevel%
)

echo [2/2] 清理驱动文件...
del /f /q "%SystemRoot%\System32\drivers\AnchorFilter.sys" >nul 2>&1
if exist "%SystemRoot%\System32\drivers\AnchorFilter.sys" (
    echo        驱动文件仍被内核占用，将在重启后自动失效；请重启后再次运行本脚本删除。
) else (
    echo        驱动文件已删除。
)

echo.
echo ============================================================
echo   卸载完成（如提示重启，请重启后再次运行本脚本清理残留）。
echo ============================================================
echo.
pause
