# install_core.ps1 — AnchorCore 一键安装（全自动，无交互按键）
# 用法：双击「一键安装AnchorCore.bat」；或在管理员 PowerShell 里：
#   .\install_core.ps1                保护 C:\锚点.dat
#   .\install_core.ps1 -Target D:\xxx\锚点.dat   保护指定文件
param([string]$Target = "$env:SystemDrive\锚点.dat")

$ErrorActionPreference = 'Continue'
$root    = Split-Path -Parent $MyInvocation.MyCommand.Path
$logDir  = Join-Path $env:SystemDrive 'AnchorCore'
$logFile = Join-Path $logDir 'install_log.txt'
$SvcName = 'AnchorCore'

function Say([string]$m) {
    Write-Host $m
    try { Add-Content -LiteralPath $logFile -Value $m -Encoding UTF8 } catch {}
}

$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) { Write-Host '需要管理员权限：请直接双击「一键安装AnchorCore.bat」（会自动提权）。'; exit 1 }

New-Item -ItemType Directory -Force $logDir | Out-Null
Say ("=== AnchorCore 一键安装 " + (Get-Date -Format 'yyyy-MM-dd HH:mm:ss') + " ===")

try {
    $sysSrc = Join-Path $root 'AnchorCore_signed.sys'
    $ctlSrc = Join-Path $root 'anchorctl.exe'
    $crtSrc = Join-Path $root 'leaf.crt'
    foreach ($f in @($sysSrc, $ctlSrc, $crtSrc)) {
        if (-not (Test-Path -LiteralPath $f)) { throw "缺少文件：$f （请确认 windows 文件夹完整解压）" }
    }

    # 1. 测试证书导入信任区
    $null = cmd.exe /c "certutil -addstore -f Root `"$crtSrc`""
    $null = cmd.exe /c "certutil -addstore -f TrustedPublisher `"$crtSrc`""
    Say '[1/6] 测试证书已导入信任区'

    # 2. 测试签名（自签名驱动必须）
    $tsOut = (cmd.exe /c 'bcdedit /enum {current}' 2>&1 | Out-String)
    $alreadyOn = ($tsOut -match 'testsigning\s+(Yes|是)')
    $needReboot = $false
    if (-not $alreadyOn) {
        $null = cmd.exe /c 'bcdedit /set testsigning on' 2>&1
        if ($LASTEXITCODE -eq 0) { $needReboot = $true; Say '[2/6] 已开启测试签名（需重启一次生效）' }
        else { Say '[2/6] 开启测试签名失败：多半是 BIOS 里 Secure Boot 还开着，请先关掉 Secure Boot' }
    } else {
        Say '[2/6] 测试签名：已开启'
    }

    # 3. 停旧服务、复制驱动与查询工具
    $null = cmd.exe /c "sc.exe stop $SvcName" 2>&1
    $null = cmd.exe /c "sc.exe delete $SvcName" 2>&1
    Start-Sleep -Milliseconds 800
    $drvDst = Join-Path $env:SystemRoot 'System32\drivers\AnchorCore.sys'
    Copy-Item -LiteralPath $sysSrc -Destination $drvDst -Force
    Copy-Item -LiteralPath $ctlSrc -Destination (Join-Path $logDir 'anchorctl.exe') -Force
    Say "[3/6] 驱动已复制到 $drvDst"

    # 4. 锚点文件 + NT 路径
    if (-not (Test-Path -LiteralPath $Target)) {
        $dir2 = Split-Path -Parent $Target
        if ($dir2 -and -not (Test-Path -LiteralPath $dir2)) { New-Item -ItemType Directory -Force $dir2 | Out-Null }
        Set-Content -LiteralPath $Target -Value 'ANCHOR' -NoNewline -Encoding UTF8
    }
    $full = (Get-Item -LiteralPath $Target).FullName
    $qual = Split-Path -Qualifier $full
    if (-not $qual) { throw "不支持的路径：$Target" }

    if (-not ('DosDevQ' -as [type])) {
        Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class DosDevQ {
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern uint QueryDosDeviceW(string lpDeviceName, StringBuilder lpTargetPath, uint ucchMax);
    public static string Query(string name) {
        StringBuilder sb = new StringBuilder(1024);
        uint n = QueryDosDeviceW(name, sb, (uint)sb.Capacity);
        return n == 0 ? null : sb.ToString();
    }
}
"@
    }
    $dev = [DosDevQ]::Query($qual)
    if (-not $dev) { throw "取不到 $qual 的 NT 设备名" }
    $ntPath = $dev.TrimEnd('\') + '\' + $full.Substring(3)
    Say "[4/6] 保护对象：$full"

    # 5. 注册服务 + 实例注册表 + 保护路径
    $null = cmd.exe /c "sc.exe create $SvcName type= filesys start= system binPath= \SystemRoot\System32\drivers\AnchorCore.sys DisplayName= AnchorCore" 2>&1
    $key = "HKLM:\SYSTEM\CurrentControlSet\Services\$SvcName"
    New-Item -Path "$key\Instances" -Force | Out-Null
    Set-ItemProperty -Path "$key\Instances" -Name 'DefaultInstance' -Value "$SvcName Instance"
    New-Item -Path "$key\Instances\$SvcName Instance" -Force | Out-Null
    Set-ItemProperty -Path "$key\Instances\$SvcName Instance" -Name 'Altitude' -Value '370000'
    Set-ItemProperty -Path "$key\Instances\$SvcName Instance" -Name 'Flags' -Value 0 -Type DWord
    New-Item -Path "$key\Parameters" -Force | Out-Null
    Set-ItemProperty -Path "$key\Parameters" -Name 'ProtectedPath' -Value $ntPath -Type String
    Say '[5/6] 服务与注册表写入完成（开机自动加载）'

    # 6. 立即启动
    $null = cmd.exe /c "sc.exe start $SvcName" 2>&1
    Start-Sleep -Seconds 2
    $q = (cmd.exe /c "sc.exe query $SvcName" 2>&1 | Out-String)
    if ($q -match 'RUNNING') {
        Say '[6/6] AnchorCore 已启动，保护生效！'
        & (Join-Path $logDir 'anchorctl.exe') stats 2>&1 | ForEach-Object { Say ("      " + $_) }
        Say "成功：$full 现在无法被删除 / 改名。"
    } else {
        Say '[6/6] 服务已安装，驱动尚未加载（测试签名刚开启时正常）。'
        Say '      重启电脑一次即可：重启后驱动自动加载、自动生效，无需再点任何东西。'
    }
} catch {
    Say ("失败：" + $_.Exception.Message)
}
exit 0