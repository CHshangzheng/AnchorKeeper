# test_core.ps1 — AnchorCore 自测脚本（VM 内管理员 PowerShell 运行）
# 验证点：
#   A. 服务/过滤器挂载
#   B. 全路径保护：目标目录 锚点.dat 的删除/改名/Remove-Item 必须被拒
#   C. 其他目录同名 锚点.dat 与普通文件必须仍可删（证明只保护配置的完整路径）
#   D. FILE_DELETE_ON_CLOSE（打开即删）必须被拒
#   E. anchorctl stats 计数正确、最近路径正确
#   F. 停止服务后锚点恢复可删（说明卸载干净、没有残留句柄）
$ErrorActionPreference = 'Continue'
$Relay  = 'http://10.0.2.2:8000'
$Work   = Join-Path $env:USERPROFILE 'anchortest'
$Sys    = Join-Path $Work 'AnchorCore.sys'
$Ctl    = Join-Path $Work 'anchorctl.exe'
$Target = Join-Path $Work '锚点.dat'
$OtherDir = Join-Path $Work 'other'
$Other  = Join-Path $OtherDir '锚点.dat'
$Normal = Join-Path $Work 'normal.txt'
$SvcName = 'AnchorCore'
$SvcKey  = "HKLM:\SYSTEM\CurrentControlSet\Services\$SvcName"
$Log = New-Object System.Collections.ArrayList
$script:pass = 0
$script:fail = 0
$script:LastOut = ''

function Say($m) { $null = $Log.Add([string]$m); Write-Host $m }
function Check($name, $cond) {
  if ($cond) { $script:pass++; Say "  [PASS] $name" }
  else       { $script:fail++; Say "  [FAIL] $name" }
}
function RunCmd($c) {
  $o = Join-Path $Work '_out.txt'
  if (Test-Path -LiteralPath $o) { Remove-Item -LiteralPath $o -Force }
  $null = cmd.exe /c "$c > `"$o`" 2>&1"
  $rc = $LASTEXITCODE
  $script:LastOut = ''
  if (Test-Path -LiteralPath $o) { $script:LastOut = [string](Get-Content -LiteralPath $o -Raw -ErrorAction SilentlyContinue) }
  Say "  [rc=$rc] $c"
  if ($script:LastOut) {
    ($script:LastOut -split "`r?`n") | ForEach-Object { if ($_.Trim()) { Say "    $($_.Trim())" } }
  }
  return $rc
}

$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
Say "=== AnchorCore minifilter test $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') ==="
Say "admin=$admin  work=$Work"

if (-not $admin) {
  Say "RESULT=FAIL (not admin)"
} else {
  New-Item -ItemType Directory -Force $Work | Out-Null
  New-Item -ItemType Directory -Force $OtherDir | Out-Null

  # 0. 清掉旧服务（AnchorCore 以及之前遗留的 AnchorMini）
  foreach ($old in @('AnchorCore','AnchorMini')) {
    $null = cmd.exe /c "sc stop $old >nul 2>&1"
    $null = cmd.exe /c "sc delete $old >nul 2>&1"
  }
  Start-Sleep -Seconds 1

  # 1. 下载驱动与工具
  foreach ($f in @($Sys, $Ctl)) { if (Test-Path -LiteralPath $f) { Remove-Item -LiteralPath $f -Force -ErrorAction SilentlyContinue } }
  try {
    Invoke-WebRequest -Uri "$Relay/AnchorCore.sys" -OutFile $Sys -UseBasicParsing -TimeoutSec 20
    Invoke-WebRequest -Uri "$Relay/anchorctl.exe" -OutFile $Ctl -UseBasicParsing -TimeoutSec 20
    Say ("downloaded: sys=" + (Get-Item -LiteralPath $Sys).Length + "B ctl=" + (Get-Item -LiteralPath $Ctl).Length + "B")
  } catch { Say "download failed: $($_.Exception.Message)" }

  if (-not (Test-Path -LiteralPath $Sys) -or -not (Test-Path -LiteralPath $Ctl)) {
    Say "missing downloaded files"
    Say "RESULT=FAIL"
  } else {
    # 2. 准备锚点文件
    if (-not (Test-Path -LiteralPath $Target)) { Set-Content -LiteralPath $Target -Value 'ANCHOR_CONTENT_12345' -NoNewline -Encoding UTF8 }
    Say "锚点存在=$(Test-Path -LiteralPath $Target) 内容=$((Get-Content -LiteralPath $Target -Raw).Trim())"

    # 3. 计算 NT 设备路径：C:\Users\ADMIN\anchortest\锚点.dat -> \Device\HarddiskVolumeN\Users\ADMIN\anchortest\锚点.dat
    try {
      Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class DosDev {
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern uint QueryDosDeviceW(string lpDeviceName, StringBuilder lpTargetPath, uint ucchMax);
    public static string Query(string name) {
        StringBuilder sb = new StringBuilder(1024);
        uint n = QueryDosDeviceW(name, sb, (uint)sb.Capacity);
        if (n == 0) return null;
        return sb.ToString();
    }
}
"@
    } catch { Say "Add-Type: $($_.Exception.Message)" }
    $ntDev = $null
    try { $ntDev = [DosDev]::Query('C:') } catch { Say "QueryDosDevice error: $($_.Exception.Message)" }
    Say "NT 设备名(C:) = $ntDev"
    $ntPath = $null
    if ($ntDev) {
      $rel = $Target.Substring(3)   # Users\ADMIN\anchortest\锚点.dat（去掉 C:\）
      $ntPath = "$($ntDev.TrimEnd('\'))\$rel"
    }
    Say "ProtectedPath = $ntPath"
    if (-not $ntPath) { Say "无法计算 NT 路径" }

    # 4. 安装 minifilter 服务 + 注册表（ProtectedPath + Instances/Altitude）
    RunCmd "sc create $SvcName type= filesys binPath= `"$Sys`" start= demand"
    New-Item -Path "$SvcKey\Instances" -Force | Out-Null
    Set-ItemProperty -Path "$SvcKey\Instances" -Name "DefaultInstance" -Value "$SvcName Instance"
    New-Item -Path "$SvcKey\Instances\$SvcName Instance" -Force | Out-Null
    Set-ItemProperty -Path "$SvcKey\Instances\$SvcName Instance" -Name "Altitude" -Value "370000"
    Set-ItemProperty -Path "$SvcKey\Instances\$SvcName Instance" -Name "Flags" -Value 0 -Type DWord
    New-Item -Path "$SvcKey\Parameters" -Force | Out-Null
    if ($ntPath) { Set-ItemProperty -Path "$SvcKey\Parameters" -Name "ProtectedPath" -Value $ntPath -Type String }
    Say "注册表已写: ProtectedPath=$( (Get-ItemProperty -Path "$SvcKey\Parameters").ProtectedPath )"
    Say "            Altitude=$( (Get-ItemProperty -Path "$SvcKey\Instances\$SvcName Instance").Altitude )"

    RunCmd "sc start $SvcName"
    Start-Sleep -Seconds 2
    $rcQ = RunCmd "sc query $SvcName"
    Check "服务状态 RUNNING" ($script:LastOut -match 'RUNNING')
    $rcF = RunCmd "fltmc filters"
    Check "fltmc filters 列出 AnchorCore" ($script:LastOut -match 'AnchorCore')
    RunCmd "fltmc instances -f $SvcName"

    # 5. [1] del /f /q 应被拒
    Say "--- [1] del /f /q 锚点.dat（应被拒） ---"
    $rc = RunCmd "del /f /q `"$Target`""
    Say "  (del 返回码 $rc，仅作记录；关键看文件是否还在)"
    Check "del 后锚点仍存在" (Test-Path -LiteralPath $Target)

    # 6. [2] ren 应被拒
    Say "--- [2] ren 锚点.dat 锚点2.dat（应被拒） ---"
    $newName = Join-Path $Work '锚点2.dat'
    $rc = RunCmd "ren `"$Target`" `"锚点2.dat`""
    Check "ren 返回非0" ($rc -ne 0)
    Check "原名仍在" (Test-Path -LiteralPath $Target)
    Check "新名不存在" (-not (Test-Path -LiteralPath $newName))

    # 7. [3] PowerShell Remove-Item 应被拒
    Say "--- [3] Remove-Item 锚点.dat（应被拒） ---"
    $denied = $false
    try { Remove-Item -LiteralPath $Target -Force -ErrorAction Stop; Say "  Remove-Item 竟然成功了" }
    catch { $denied = $true; Say "  Remove-Item 被拒: $($_.Exception.Message)" }
    Check "Remove-Item 被拒" $denied
    Check "Remove-Item 后锚点仍存在" (Test-Path -LiteralPath $Target)

    # 8. [4] 其他目录同名文件 + 普通文件 应可删（验证全路径匹配）
    Say "--- [4] 其他目录同名 锚点.dat / normal.txt（应可删） ---"
    Set-Content -LiteralPath $Other  -Value 'OTHER'  -NoNewline -Encoding UTF8
    Set-Content -LiteralPath $Normal -Value 'NORMAL' -NoNewline -Encoding UTF8
    $okOther = $false
    try { Remove-Item -LiteralPath $Other -Force -ErrorAction Stop; $okOther = $true } catch { Say "  other 删除异常: $($_.Exception.Message)" }
    Check "other\锚点.dat 可删（全路径匹配生效）" ($okOther -and -not (Test-Path -LiteralPath $Other))
    $okNormal = $false
    try { Remove-Item -LiteralPath $Normal -Force -ErrorAction Stop; $okNormal = $true } catch { Say "  normal 删除异常: $($_.Exception.Message)" }
    Check "normal.txt 可删" ($okNormal -and -not (Test-Path -LiteralPath $Normal))

    # 9. [5] FILE_DELETE_ON_CLOSE（打开即删）应被拒
    Say "--- [5] FileStream DeleteOnClose 打开锚点（应被拒） ---"
    $docDenied = $false
    try {
      $fs = [System.IO.FileStream]::new($Target, [System.IO.FileMode]::Open, [System.IO.FileAccess]::ReadWrite, [System.IO.FileShare]::None, 1, [System.IO.FileOptions]::DeleteOnClose)
      $fs.Close()
      Say "  打开成功（未被拦）"
    } catch {
      $docDenied = $true
      Say "  被拒: $($_.Exception.Message)"
    }
    Check "DeleteOnClose 打开被拒" $docDenied
    Check "DeleteOnClose 后锚点仍存在" (Test-Path -LiteralPath $Target)

    # 10. [6] anchorctl stats
    Say "--- [6] anchorctl stats ---"
    $statFile = Join-Path $Work 'anc_stats.txt'
    if (Test-Path -LiteralPath $statFile) { Remove-Item -LiteralPath $statFile -Force }
    $rc = RunCmd "`"$Ctl`" stats `"$statFile`""
    Check "anchorctl 返回 0" ($rc -eq 0)
    $stOut = $script:LastOut
    $statMatch = ($stOut -match 'setinfo=(\d+) create=(\d+) deny=(\d+) delete=(\d+) docdeny=(\d+) qfail=(\d+) pathmode=(\d+) lastlen=(\d+)')
    Check "stats 行解析成功" $statMatch
    if ($statMatch) {
      $nSet = [int]$Matches[1]; $nCreate = [int]$Matches[2]; $nDeny = [int]$Matches[3]
      $nDel = [int]$Matches[4]; $nDoc = [int]$Matches[5]; $nQf = [int]$Matches[6]; $nMode = [int]$Matches[7]
      Say "  parsed: setinfo=$nSet create=$nCreate deny=$nDeny delete=$nDel docdeny=$nDoc qfail=$nQf pathmode=$nMode"
      Check "pathmode=1（全路径模式）" ($nMode -eq 1)
      Check "setinfo>=3" ($nSet -ge 3)
      Check "deny>=3" ($nDeny -ge 3)
      Check "delete(删除/改名被拒)>=2" ($nDel -ge 2)
      Check "docdeny>=1" ($nDoc -ge 1)
      Check "qfail 仅为少量(<=50)" ($nQf -le 50)
    }
    if (Test-Path -LiteralPath $statFile) {
      $stTxt = [string](Get-Content -LiteralPath $statFile -Raw -Encoding UTF8)
      Say "  anc_stats.txt => $($stTxt.Trim())"
      Check "last 记录了锚点目录下的完整 NT 路径" ($stTxt -match 'last=\\Device\\HarddiskVolume2\\Users\\ADMIN\\anchortest\\')
    } else { Check "anc_stats.txt 已生成" $false }

    # 11. [7] 内容完整
    $content = ''
    if (Test-Path -LiteralPath $Target) { $content = [string](Get-Content -LiteralPath $Target -Raw).Trim() }
    Check "锚点内容完整" ($content -eq 'ANCHOR_CONTENT_12345')

    # 12. [8] 停止服务 -> 卸载 -> 恢复可删
    Say "--- [7] sc stop 后锚点应恢复可删 ---"
    RunCmd "sc stop $SvcName"
    for ($i = 0; $i -lt 15; $i++) {
      $q = [string](cmd.exe /c "sc query $SvcName 2>&1")
      if ($q -notmatch 'RUNNING') { break }
      Start-Sleep -Milliseconds 800
    }
    Start-Sleep -Seconds 1
    RunCmd "sc query $SvcName"
    RunCmd "fltmc filters"
    $afterStop = $false
    try { Remove-Item -LiteralPath $Target -Force -ErrorAction Stop; $afterStop = $true } catch { Say "  停止后仍被拒: $($_.Exception.Message)" }
    Check "停止后锚点可删（卸载干净）" ($afterStop -and -not (Test-Path -LiteralPath $Target))
    RunCmd "sc delete $SvcName"

    Say "PASSCOUNT=$script:pass FAILCOUNT=$script:fail"
    Say ("RESULT=" + $(if ($script:fail -eq 0 -and $script:pass -gt 0) { 'PASS' } else { 'FAIL' }))
  }
}
Say "=== END ==="

$txt = $Log -join "`r`n"
$posted = $false
for ($i = 1; $i -le 20 -and -not $posted; $i++) {
  try {
    Invoke-WebRequest -Uri $Relay -Method POST -Body ([System.Text.Encoding]::UTF8.GetBytes($txt)) -ContentType 'text/plain' -UseBasicParsing -TimeoutSec 5 | Out-Null
    $posted = $true
  } catch { Start-Sleep -Seconds 10 }
}
Write-Host "done posted=$posted"