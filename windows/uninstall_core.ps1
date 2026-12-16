# uninstall_core.ps1 — AnchorCore 一键卸载（停服务、删服务、删驱动文件）
$ErrorActionPreference = 'Continue'
$SvcName = 'AnchorCore'
$logDir  = Join-Path $env:SystemDrive 'AnchorCore'

function Say([string]$m) { Write-Host $m }

$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) { Write-Host '需要管理员权限：请直接双击「一键卸载AnchorCore.bat」（会自动提权）。'; exit 1 }

Say '=== AnchorCore 一键卸载 ==='
$null = cmd.exe /c "sc.exe stop $SvcName" 2>&1
for ($i = 0; $i -lt 12; $i++) {
    $q = (cmd.exe /c "sc.exe query $SvcName" 2>&1 | Out-String)
    if ($q -notmatch 'RUNNING') { break }
    Start-Sleep -Milliseconds 600
}
$del = (cmd.exe /c "sc.exe delete $SvcName" 2>&1 | Out-String)
Say ("[1/2] " + ($del.Trim() -replace "`r?`n", ' '))

$drv = Join-Path $env:SystemRoot 'System32\drivers\AnchorCore.sys'
for ($i = 0; $i -lt 5; $i++) {
    if (-not (Test-Path -LiteralPath $drv)) { break }
    Remove-Item -LiteralPath $drv -Force -ErrorAction SilentlyContinue
    if (Test-Path -LiteralPath $drv) { Start-Sleep -Milliseconds 600 }
}
if (Test-Path -LiteralPath $drv) { Say "[2/2] 驱动文件仍被占用：重启后再运行一次本脚本即可删掉" }
else { Say '[2/2] 驱动文件已删除' }

if (Test-Path -LiteralPath $logDir) { Remove-Item -LiteralPath $logDir -Recurse -Force -ErrorAction SilentlyContinue }
Say '完成（测试签名开关保持原样，未改动；锚点文件也保留未动）'
exit 0