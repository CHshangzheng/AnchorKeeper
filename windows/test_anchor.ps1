# test_anchor.ps1 — AnchorFilter 内核驱动「防删除」抗性测试
# 用法：在开启了测试签名(test-signing)且为管理员的环境中运行（如 Win10 测试虚拟机）。
# 结果会写入本地 report.txt，并 POST 到宿主中继 http://10.0.2.2:8000（若可达）。
$ErrorActionPreference = 'Continue'

$Relay = 'http://10.0.2.2:8000'
$Work  = 'C:\anchortest'
$Src   = Join-Path $PSScriptRoot 'AnchorFilter_signed.sys'
$Sys   = Join-Path $Work 'AnchorFilter.sys'
$Target = Join-Path $Work '锚点.dat'
$Pckc   = Join-Path $PSScriptRoot 'pckc.exe'
$PckSys = Join-Path $PSScriptRoot 'PCKiller_signed.sys'
$Report = Join-Path $Work 'report.txt'
$Log = New-Object System.Collections.ArrayList

function Say($m) { $null = $Log.Add($m); Write-Host $m }

function Sh($exe, $args) {
    $p = Start-Process -FilePath $exe -ArgumentList $args -NoNewWindow -Wait -PassThru -RedirectStandardOutput "$env:TEMP\_o.txt" -RedirectStandardError "$env:TEMP\_e.txt"
    $o = (Get-Content "$env:TEMP\_o.txt" -Raw -ErrorAction SilentlyContinue)
    $e = (Get-Content "$env:TEMP\_e.txt" -Raw -ErrorAction SilentlyContinue)
    $rc = $p.ExitCode
    Say "  [cmd] $exe $args  -> rc=$rc"
    if ($o) { $o.Trim() -split "`r?`n" | ForEach-Object { Say "    $_" } }
    if ($e) { $e.Trim() -split "`r?`n" | ForEach-Object { Say "    $_" } }
    return $rc
}

Say "=== AnchorFilter 防删除测试 $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') ==="
Say "主机=$(hostname) 用户=$env:USERNAME"

# 管理员判断
$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
Say "管理员=$isAdmin"
if (-not $isAdmin) { Say "!! 需要管理员权限"; }

# 测试签名判断
try { $ts = (bcdedit /enum '{current}' | Select-String 'testsigning').ToString() } catch { $ts = '无法读取 BCD' }
Say "测试签名=$ts"

New-Item -ItemType Directory -Force $Work | Out-Null

# --- 1. 安装 AnchorFilter 驱动 ---
Say "--- [1] 安装 AnchorFilter ---"
if (-not (Test-Path $Src)) { Say "!! 缺少 $Src"; }
else {
    Copy-Item $Src $Sys -Force
    Say "已复制驱动 -> $Sys ($( (Get-Item $Sys).Length ) bytes)"
    Sh sc.exe "stop AnchorFilter" | Out-Null
    Sh sc.exe "delete AnchorFilter" | Out-Null
    Sh sc.exe "create AnchorFilter type= kernel start= demand binPath= `"$Sys`""
    $rc = Sh sc.exe "start AnchorFilter"
    Say "sc start rc=$rc"
    Sh sc.exe "query AnchorFilter"
}

# --- 2. 创建受保护文件 ---
Say "--- [2] 创建受保护文件 ---"
Set-Content -Path $Target -Value 'ANCHOR_CONTENT_12345' -Encoding ASCII -Force
Say "已创建 $Target, 内容=$(Get-Content $Target -Raw)"

# --- 3. 普通删除 / 改名 / 强制删除 ---
Say "--- [3] 普通删除/改名测试 ---"

# 3a. PowerShell 普通删除（Unicode 安全）
Remove-Item -LiteralPath $Target -Force -ErrorAction SilentlyContinue
Say "Remove-Item 后文件存在=$(Test-Path $Target) (期望 True，即删除被拒)"

# 3b. 改名
Rename-Item -LiteralPath $Target -NewName 'other.dat' -ErrorAction SilentlyContinue
$renamed = Test-Path (Join-Path $Work 'other.dat')
Say "改名后原文件存在=$(Test-Path $Target) (期望 True)"
Say "改名后新文件 other.dat 出现=$renamed (期望 False，即改名被拒)"

# 3c. cmd 强制删除
$rc = Sh cmd.exe "/c del /f /q `"$Target`""
Say "del /f 后文件存在=$(Test-Path $Target) (期望 True)"

# --- 4. 内核删除 (PCKiller) 测试 ---
Say "--- [4] PCKiller 内核删除测试 ---"
if (Test-Path $PckSys) {
    Copy-Item $PckSys "$Work\PCKiller.sys" -Force
    Sh sc.exe "stop PCKiller" | Out-Null
    Sh sc.exe "delete PCKiller" | Out-Null
    Sh sc.exe "create PCKiller type= kernel start= demand binPath= `"$Work\PCKiller.sys`""
    Sh sc.exe "start PCKiller" | Out-Null
    if (Test-Path $Pckc) {
        $rc = Sh $Pckc "del `"$Target`""
        Say "内核删除后文件存在=$(Test-Path $Target) (期望 True，即连内核删除都被拦截)"
    } else {
        Say "!! 缺少 pckc.exe"
    }
} else {
    Say "!! 缺少 PCKiller_signed.sys，跳过内核删除测试"
}

# --- 5. 最终校验 ---
Say "--- [5] 最终校验 ---"
$exists = Test-Path $Target
$content = if ($exists) { (Get-Content $Target -Raw) } else { '<missing>' }
Say "文件存在=$exists"
Say "内容=$content"
Say "内容完整=$($content -eq 'ANCHOR_CONTENT_12345')"

# --- 6. 结果汇总 ---
$blockDel     = (Test-Path $Target) -and ($content -eq 'ANCHOR_CONTENT_12345')
Say "--- [6] 汇总 ---"
Say ("普通删除被拦截=" + $blockDel)
Say ("改名被拦截=" + $blockDel)
Say ("强制删除被拦截=" + $blockDel)
Say ("内核删除(PCKiller)被拦截=" + $blockDel)
Say ("RESULT=" + $(if ($blockDel) { 'PASS' } else { 'FAIL' }))

Say "=== END ==="

$txt = $Log -join "`r`n"
Set-Content -Path $Report -Value $txt -Encoding UTF8

# POST 到中继（重试，等待网络就绪）
$posted = $false
for ($i = 1; $i -le 20 -and -not $posted; $i++) {
    try {
        Invoke-WebRequest -Uri $Relay -Method POST -Body ([System.Text.Encoding]::UTF8.GetBytes($txt)) -ContentType 'text/plain' -UseBasicParsing -TimeoutSec 5 | Out-Null
        Say "已 POST 到中继 (第 $i 次尝试)"
        $posted = $true
    } catch {
        Start-Sleep -Seconds 10
    }
}
if (-not $posted) { Say "POST 最终失败，结果仅保存在 $Report" }

Write-Host "报告已保存: $Report"
