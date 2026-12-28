# setup.ps1 - FanPilot 安装 / 升级（自动提权）
#
# 普通用户不需要理解服务、权限这些东西：
#   双击同目录的「安装或升级.cmd」即可，UAC 点"是"，脚本会处理全部细节。
#
# 覆盖的场景：
#   1. 全新安装：没有任何 FanPilot 服务 -> 创建并启动
#   2. 从 v1.0 升级：检测到旧服务 -> 停旧服务、备份旧 exe、用当前目录的版本重建
#   3. 重复运行：幂等，先清理再重建，不会报错
#
# 关键点（v1.0 用户最容易踩的坑）：
#   · 服务在运行时 FanPilotSvc.exe 被锁，直接覆盖会失败 -> 必须先停服务
#   · 服务可能指向别的目录（用户把新包解压到新文件夹）-> 要重定向
#   · 装完必须做 EC 复位，否则 v1.0 留下的 800MHz 锁频可能残留

param(
    [switch]$Quiet
)

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
# exe 在 tools 的上一级（dist 根目录）
$dist = Split-Path $here -Parent

function Say($msg, $color = 'Gray')  { Write-Host $msg -ForegroundColor $color }
function Step($msg) { Write-Host ""; Write-Host "==> $msg" -ForegroundColor Cyan }
function Ok($msg)   { Write-Host "    [OK] $msg" -ForegroundColor Green }
function Warn($msg) { Write-Host "    [!]  $msg" -ForegroundColor Yellow }
function Fail($msg) { Write-Host "    [X]  $msg" -ForegroundColor Red }

function PauseExit($code) {
    if (-not $Quiet) { Write-Host ""; Read-Host "Press Enter to exit / 按回车退出" | Out-Null }
    exit $code
}

Write-Host ""
Write-Host "============================================" -ForegroundColor Cyan
Write-Host "        FanPilot 安装 / 升级" -ForegroundColor Cyan
Write-Host "============================================" -ForegroundColor Cyan

# ---------- 0. 权限 ----------
$id = [Security.Principal.WindowsIdentity]::GetCurrent()
$pr = New-Object Security.Principal.WindowsPrincipal($id)
if (-not $pr.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Fail "需要管理员权限。请通过「安装或升级.cmd」启动（它会自动请求提权）。"
    PauseExit 1
}
Ok "管理员权限已确认"

# ---------- 1. 检查文件 ----------
Step "检查安装文件"
$exeGui = Join-Path $dist 'FanPilot.exe'
$exeSvc = Join-Path $dist 'FanPilotSvc.exe'
$missing = @()
if (-not (Test-Path $exeGui)) { $missing += 'FanPilot.exe' }
if (-not (Test-Path $exeSvc)) { $missing += 'FanPilotSvc.exe' }
if ($missing.Count -gt 0) {
    Fail "找不到文件: $($missing -join ', ')"
    Fail "请确认 zip 已完整解压，且脚本在解压后的根目录里（不要在压缩包里直接运行）。"
    PauseExit 2
}
Ok "FanPilot.exe       $([math]::Round((Get-Item $exeGui).Length/1MB,2)) MB"
Ok "FanPilotSvc.exe    $([math]::Round((Get-Item $exeSvc).Length/1MB,2)) MB"
Say "    安装目录: $dist" 'DarkGray'

# ---------- 2. 检测 PawnIO ----------
Step "检查 PawnIO 运行库"
$pawnioSvc = Get-Service -Name PawnIO -ErrorAction SilentlyContinue
$pawnioDll = @(
    'C:\Program Files\PawnIO\PawnIOLib.dll',
    'C:\Program Files (x86)\PawnIO\PawnIOLib.dll'
) | Where-Object { Test-Path $_ } | Select-Object -First 1

if ($pawnioDll) {
    Ok "已安装: $pawnioDll"
    if ($pawnioSvc -and $pawnioSvc.StartType -eq 'Disabled') {
        Warn "PawnIO 服务被禁用，正在改为手动启动"
        & sc.exe config PawnIO start= demand | Out-Null
    }
} else {
    Warn "未检测到 PawnIO。程序需要它才能访问 EC（风扇寄存器）。"
    Warn "请先安装: https://pawnio.eu/    或执行  winget install namazso.PawnIO"
    Say ""
    if ($Quiet) {
        Fail "缺少 PawnIO，已中止。"
        PauseExit 3
    }
    $go = Read-Host "    现在就打开下载页吗？(Y/n)"
    if ($go -notmatch '^[Nn]') { Start-Process 'https://pawnio.eu/' }
    Say ""
    Read-Host "    装好 PawnIO 后按回车继续（或直接关窗口稍后再来）" | Out-Null
    if (-not (Test-Path 'C:\Program Files\PawnIO\PawnIOLib.dll')) {
        Fail "仍未检测到 PawnIO，已中止。装好后再运行本脚本。"
        PauseExit 3
    }
}

# ---------- 3. 检测旧版本 ----------
Step "检测现有安装"
$oldSvc = Get-CimInstance Win32_Service -Filter "Name='FanPilotSvc'" -ErrorAction SilentlyContinue
$isUpgrade = $false
$oldPath = ''
if ($oldSvc) {
    $isUpgrade = $true
    if ($oldSvc.PathName -match '"([^"]+)"') { $oldPath = $matches[1] }
    $oldDir = if ($oldPath) { Split-Path $oldPath -Parent } else { '' }
    Warn "发现已安装的 FanPilot 服务"
    Say "        服务状态: $($oldSvc.State)" 'DarkGray'
    if ($oldDir) { Say "        程序位置: $oldDir" 'DarkGray' }
    if ($oldDir -and ($oldDir.TrimEnd('\') -ne $dist.TrimEnd('\'))) {
        Say ""
        Warn "新版本在另一个目录: $dist"
        Warn "安装后服务会指向新目录，旧目录（$oldDir）里的文件可以手动删除。"
    }
} else {
    Ok "未发现旧服务，按全新安装处理"
}

# 结束正在运行的 GUI
$guis = @(Get-Process -Name FanPilot -ErrorAction SilentlyContinue)
if ($guis.Count -gt 0) {
    foreach ($p in $guis) {
        try { Stop-Process -Id $p.Id -Force -ErrorAction Stop; Ok "已结束运行中的 FanPilot.exe (PID $($p.Id))" }
        catch { Warn "结束 PID $($p.Id) 失败" }
    }
}

# ---------- 4. 停旧服务 ----------
if ($oldSvc) {
    Step "停止旧服务"
    if ($oldSvc.State -ne 'Stopped') {
        & sc.exe stop FanPilotSvc | Out-Null
        for ($i = 0; $i -lt 25; $i++) {
            Start-Sleep -Milliseconds 300
            $s = Get-Service -Name FanPilotSvc -ErrorAction SilentlyContinue
            if (-not $s -or $s.Status -eq 'Stopped') { break }
        }
    }
    $s = Get-Service -Name FanPilotSvc -ErrorAction SilentlyContinue
    if ($s -and $s.Status -ne 'Stopped') {
        Warn "服务未能停止（$($s.Status)），尝试强制结束进程"
        Get-Process -Name FanPilotSvc -ErrorAction SilentlyContinue | Stop-Process -Force
        Start-Sleep -Seconds 1
    }
    Ok "旧服务已停止"
}

# ---------- 5. 删除旧服务定义 ----------
if ($oldSvc) {
    Step "移除旧服务定义"
    & sc.exe delete FanPilotSvc | Out-Null
    Start-Sleep -Milliseconds 800
    if (Get-Service -Name FanPilotSvc -ErrorAction SilentlyContinue) {
        Warn "服务定义仍在（可能需重启），继续尝试重建"
    } else {
        Ok "旧服务定义已删除"
    }
}

# ---------- 6. 备份旧 exe（原地升级时）----------
if ($oldPath) {
    $oldDir = Split-Path $oldPath -Parent
    if ($oldDir -and ($oldDir.TrimEnd('\') -eq $dist.TrimEnd('\'))) {
        Step "备份旧程序（原地升级）"
        $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
        foreach ($f in 'FanPilot.exe','FanPilotSvc.exe') {
            $p = Join-Path $dist $f
            if (Test-Path $p) {
                $b = "$p.old-$stamp"
                try { Copy-Item $p $b -Force -ErrorAction Stop; Ok "$f -> $(Split-Path $b -Leaf)" }
                catch { Warn "$f 备份失败（不影响继续）" }
            }
        }
    }
}

# ---------- 7. 创建并启动服务 ----------
#
# 为什么不用 New-Service：PowerShell 5.1 的 New-Service 在 DisplayName 含中文时
#   会返回 "The stub received bad data"，服务建不出来。
# 为什么不用 & sc.exe 直接传参：PowerShell 会把 binPath= 的值重新加引号，
#   sc.exe 收到畸形参数后打印用法说明而失败（实测踩过）。
# 因此这里用 cmd /c 把整行交给 cmd.exe —— 它的引号规则与 sc.exe 完全一致。
#
Step "安装后台服务"
$scLine = 'sc.exe create FanPilotSvc binPath= "\"' + $exeSvc + '\"" start= auto DisplayName= "FanPilot Fan Control Service"'
Say "    $scLine" 'DarkGray'
$out = (cmd /c $scLine 2>&1) -join ' '
$scExit = $LASTEXITCODE
Say "    $out" 'DarkGray'

# 不要按输出文本判断成功与否：简体中文系统 sc.exe 输出的是「成功」而不是 SUCCESS，
# 之前的 -notmatch 'SUCCESS' 会把已经创建成功的服务误判为失败。
$svcAfterCreate = Get-CimInstance Win32_Service -Filter "Name='FanPilotSvc'" -ErrorAction SilentlyContinue
if (-not $svcAfterCreate) {
    Fail "创建服务失败（sc 退出码 $scExit）。"
    Fail "常见原因：杀毒软件拦截了服务创建（被当作提权持久化行为）。"
    Fail "请把 FanPilot.exe / FanPilotSvc.exe 加入杀软白名单后重试。"
    PauseExit 4
}

# 服务可能已存在但指向旧目录（旧服务没删干净）——确认路径是当前安装目录
$svcPathNow = ($svcAfterCreate.PathName -replace '^"|"$','').Trim()
if ($svcPathNow -ne $exeSvc) {
    Say "    服务路径指向旧位置，重新配置: $svcPathNow" 'Yellow'
    $cfgLine = 'sc.exe config FanPilotSvc binPath= "\"' + $exeSvc + '\""'
    cmd /c $cfgLine | Out-Null
    Start-Sleep -Milliseconds 400
    $svcAfterCreate = Get-CimInstance Win32_Service -Filter "Name='FanPilotSvc'" -ErrorAction SilentlyContinue
    $svcPathNow = if ($svcAfterCreate) { ($svcAfterCreate.PathName -replace '^"|"$','').Trim() } else { '' }
}
if (-not $svcAfterCreate -or $svcPathNow -ne $exeSvc) {
    Fail "服务路径不是当前安装目录：$svcPathNow"
    Fail "请重启电脑后重新运行安装脚本，或手动运行 卸载.cmd 再安装。"
    PauseExit 4
}
Ok "服务已创建（自动启动）"

# 描述单独设置，失败不影响功能
try {
    $descOut = (cmd /c 'sc.exe description FanPilotSvc "FanPilot fan curve control (EC 0x2C/0x2D)"' 2>&1) -join ' '
} catch { }

Start-Sleep -Milliseconds 600
& sc.exe start FanPilotSvc | Out-Null
$started = $false
for ($i = 0; $i -lt 25; $i++) {
    Start-Sleep -Milliseconds 400
    $s = Get-Service -Name FanPilotSvc -ErrorAction SilentlyContinue
    if ($s -and $s.Status -eq 'Running') { $started = $true; break }
}
if ($started) {
    Ok "服务已启动"
} else {
    Fail "服务已创建但启动失败。"
    Fail "请查看日志: C:\Windows\system32\config\systemprofile\AppData\Roaming\FanPilot\fanpilot.log"
    Fail "常见原因：PawnIO 未安装 / 被杀毒软件拦截 / 缺少 FanPilotSvc.exe。"
    PauseExit 5
}

# ---------- 8. 验证 ----------
Step "验证"
Start-Sleep -Seconds 2
$proc = Get-Process -Name FanPilotSvc -ErrorAction SilentlyContinue
if ($proc) { Ok "服务进程运行中（PID $($proc.Id)）" }
else { Warn "未发现服务进程，请稍后在任务管理器确认" }

$svcNow = Get-CimInstance Win32_Service -Filter "Name='FanPilotSvc'" -ErrorAction SilentlyContinue
if ($svcNow) {
    Ok "启动类型: $($svcNow.StartMode)    状态: $($svcNow.State)"
    Say "    程序路径: $($svcNow.PathName)" 'DarkGray'
}

# ---------- 9. 完成提示 ----------
Write-Host ""
if ($isUpgrade) {
    Write-Host "============================================" -ForegroundColor Yellow
    Write-Host "   升级完成 —— 还有最后一步必做！" -ForegroundColor Yellow
    Write-Host "============================================" -ForegroundColor Yellow
    Write-Host ""
    Write-Host "  旧版本可能已经把错误的功耗状态写进了 EC 芯片的 RAM，" -ForegroundColor White
    Write-Host "  新版只能保证以后不再写坏，但清不掉已经存在的问题。" -ForegroundColor White
    Write-Host ""
    Write-Host "  请按顺序做一次 EC 复位：" -ForegroundColor White
    Write-Host ""
    Write-Host "    1. 完全关机（不是重启，是关机）" -ForegroundColor Cyan
    Write-Host "    2. 拔掉电源适配器" -ForegroundColor Cyan
    Write-Host "    3. 长按电源键 30 秒不要松手" -ForegroundColor Cyan
    Write-Host "    4. 插上电源，开机" -ForegroundColor Cyan
    Write-Host ""
    Write-Host "  不复位的话，插电时 CPU 被锁在 800MHz 的问题可能还会残留一次。" -ForegroundColor Yellow
} else {
    Write-Host "============================================" -ForegroundColor Green
    Write-Host "   安装完成" -ForegroundColor Green
    Write-Host "============================================" -ForegroundColor Green
    Write-Host ""
    Write-Host "  以后直接双击 FanPilot.exe 即可，不需要管理员权限。" -ForegroundColor White
    Write-Host "  开机时后台服务会自动运行。" -ForegroundColor White
}

Write-Host ""
Say "日志: C:\Windows\system32\config\systemprofile\AppData\Roaming\FanPilot\fanpilot.log" 'DarkGray'
Say "配置: C:\ProgramData\FanPilot\config.json" 'DarkGray'

PauseExit 0
