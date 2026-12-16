@echo off
chcp 65001 >nul
setlocal
title AnchorFilter 内核防删除 - 安装

echo ============================================================
echo   AnchorFilter 内核级防删除驱动  安装
echo ============================================================
echo.

:: 1. 管理员检查
net session >nul 2>&1
if %errorlevel% neq 0 (
    echo [错误] 请以管理员身份运行本脚本（右键 - 以管理员身份运行）。
    echo.
    pause
    exit /b 1
)

:: 2. 测试签名检查
echo [1/4] 检查测试签名(test-signing)...
bcdedit /enum {current} 2>nul | findstr /i "testsigning" | findstr /i "Yes" >nul 2>&1
if %errorlevel% neq 0 (
    echo [警告] 当前未启用测试签名！自签名内核驱动将无法加载。
    echo        请先运行「启用测试签名.bat」并重启，再重新运行本脚本。
    echo.
    pause
    exit /b 2
)
echo        测试签名：已启用。

:: 3. 复制驱动
echo [2/4] 复制驱动到系统目录...
copy /y "%~dp0AnchorFilter_signed.sys" "%SystemRoot%\System32\drivers\AnchorFilter.sys" >nul
if %errorlevel% neq 0 (
    echo [错误] 复制驱动失败。
    pause
    exit /b 3
)
echo        已复制 -> %SystemRoot%\System32\drivers\AnchorFilter.sys

:: 4. 注册服务（system 启动，开机自保护）
echo [3/4] 注册驱动服务（开机自启动）...
sc stop AnchorFilter >nul 2>&1
sc delete AnchorFilter >nul 2>&1
sc create AnchorFilter type= kernel start= system binPath= "\SystemRoot\System32\drivers\AnchorFilter.sys" DisplayName= "AnchorFilter 内核防删除" >nul
if %errorlevel% neq 0 (
    echo [错误] 创建服务失败。
    pause
    exit /b 4
)

:: 5. 立即启动
echo [4/4] 立即加载驱动...
sc start AnchorFilter
if %errorlevel% neq 0 (
    echo [错误] 驱动加载失败。错误码 577 表示签名校验失败（测试签名未生效，需重启）。
    sc query AnchorFilter
    pause
    exit /b 5
)
sc query AnchorFilter
echo.
echo ============================================================
echo   安装成功！
echo   现在任何名为「锚点.dat」的文件都无法被删除或改名，
echo   直到重启并卸载本驱动。
echo.
echo   保护对象：任意盘符（含 U 盘 F:）上名为「锚点.dat」的文件。
echo ============================================================
echo.
pause
