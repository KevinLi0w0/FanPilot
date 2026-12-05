# uninstall.ps1 — FanPilot 卸载（自动提权）
#
# 双击同目录的「卸载.cmd」即可。
# 会：停止并删除后台服务 → 结束所有 FanPilot 进程 → 询问是否删除配置。

param(
    [switch]$Quiet,
    [switch]$PurgeConfig
)

$ErrorActionPreference = 'Stop'

function Say($msg, $color = 'Gray')  { Write-Host $msg -ForegroundColor $color }
function Step($msg) { Write-Host ""; Write-Host "==> $msg" -ForegroundColor Cyan }
function Ok($msg)   { Write-Host "    [OK] $msg" -ForegroundColor Green }
function Warn($msg) { Write-Host "    [!]  $msg" -ForegroundColor Yellow }
function Fail($msg) { Write-Host "    [X]  $msg" -ForegroundColor Red }

function PauseExit($code) {
    if (-not $Quiet) { Write-Host ""; Read-Host "按回车退出" | Out-Null }
    exit $code
}

Write-Host ""
Write-Host "============================================" -ForegroundColor Cyan
Write-Host "           FanPilot 卸载" -ForegroundColor Cyan
Write-Host "============================================" -ForegroundColor Cyan

$id = [Security.Principal.WindowsIdentity]::GetCurrent()
$pr = New-Object Security.Principal.WindowsPrincipal($id)
if (-not $pr.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Fail "需要管理员权限。请通过「卸载.cmd」启动（它会自动请求提权）。"
    PauseExit 1
}
Ok "管理员权限已确认"

# ---------- 1. 结束进程 ----------
Step "结束正在运行的进程"
$any = $false
foreach ($name in 'FanPilot','FanPilotSvc') {
    $ps = @(Get-Process -Name $name -ErrorAction SilentlyContinue)
    foreach ($p in $ps) {
        try { Stop-Process -Id $p.Id -Force -ErrorAction Stop; Ok "已结束 $name (PID $($p.Id))"; $any = $true }
        catch { Warn "结束 $name (PID $($p.Id)) 失败：$($_.Exception.Message)" }
    }
}
if (-not $any) { Ok "没有运行中的进程" }

# ---------- 2. 停止并删除服务 ----------
Step "移除后台服务"
$svc = Get-Service -Name FanPilotSvc -ErrorAction SilentlyContinue
if (-not $svc) {
    Ok "未安装后台服务，跳过"
} else {
    if ($svc.Status -ne 'Stopped') {
        & sc.exe stop FanPilotSvc | Out-Null
        for ($i = 0; $i -lt 25; $i++) {
            Start-Sleep -Milliseconds 300
            $svc.Refresh()
            if ($svc.Status -eq 'Stopped') { break }
        }
    }
    if ($svc.Status -eq 'Stopped') { Ok "服务已停止" } else { Warn "服务未能停止（$($svc.Status)）" }

    Start-Sleep -Milliseconds 500
    $rc = (& sc.exe delete FanPilotSvc 2>&1) -join ' '
    Say "    $rc" 'DarkGray'
    Start-Sleep -Milliseconds 700
    if (Get-Service -Name FanPilotSvc -ErrorAction SilentlyContinue) {
        Warn "服务定义仍存在，重启后会自动消失（已标记删除）"
    } else {
        Ok "服务已删除"
    }
}

# ---------- 3. 清理残留 ----------
Step "清理残留"
$svcReg = 'HKLM:\SYSTEM\CurrentControlSet\Services\FanPilotSvc'
if (Test-Path $svcReg) {
    try { Remove-Item $svcReg -Recurse -Force -ErrorAction Stop; Ok "已删除服务注册表项" }
    catch { Warn "服务注册表项删除失败（重启后自动消失）" }
}

# 计划任务（如果有）
Get-ScheduledTask -TaskName '*FanPilot*' -ErrorAction SilentlyContinue | ForEach-Object {
    try { Unregister-ScheduledTask -TaskName $_.TaskName -Confirm:$false -ErrorAction Stop; Ok "已删除计划任务 $($_.TaskName)" }
    catch { Warn "计划任务 $($_.TaskName) 删除失败" }
}

# ---------- 4. 配置目录 ----------
Step "运行数据"
$cfgDir = 'C:\ProgramData\FanPilot'
if (Test-Path $cfgDir) {
    $doPurge = $false
    if ($PurgeConfig) {
        $doPurge = $true
    } elseif (-not $Quiet) {
        Say "    配置目录：$cfgDir" 'DarkGray'
        Say "    里面是你的风扇曲线设置。删除后下次要重新调。" 'DarkGray'
        $ans = Read-Host "    要一起删除吗？(y/N)"
        if ($ans -match '^[Yy]') { $doPurge = $true }
    }
    if ($doPurge) {
        try { Remove-Item $cfgDir -Recurse -Force -ErrorAction Stop; Ok "配置目录已删除" }
        catch { Warn "配置目录删除失败：$($_.Exception.Message)" }
    } else {
        Ok "配置已保留（$cfgDir）"
    }
} else {
    Ok "没有配置目录"
}

# 用户日志目录（非 SYSTEM 的那份）
$userLog = Join-Path $env:APPDATA 'FanPilot'
if (Test-Path $userLog) {
    Say "    用户日志：$userLog（可以手动删除）" 'DarkGray'
}

# ---------- 5. 完成 ----------
Write-Host ""
Write-Host "============================================" -ForegroundColor Green
Write-Host "   卸载完成" -ForegroundColor Green
Write-Host "============================================" -ForegroundColor Green
Write-Host ""
Write-Host "  FanPilot.exe / FanPilotSvc.exe 本体文件需要你自己删除，"
Write-Host "  因为它们正被你运行着（脚本无法删除自己所在目录的程序）。"
Write-Host ""
Write-Host "  如果还想彻底清理 EC 状态（可选）："
Write-Host "    关机 → 拔电源 → 长按电源键 30 秒 → 开机" -ForegroundColor Cyan
Write-Host ""
Write-Host "  PawnIO 是独立软件，如不再需要可在「设置 → 应用」里卸载。" -ForegroundColor DarkGray

PauseExit 0
