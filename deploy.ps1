# deploy.ps1 — 构建并部署 FanPilot（自动处理进程/服务占用）
#
# 用法（需要管理员）：
#   pwsh -File deploy.ps1              # 构建 + 部署 + 重启服务
#   pwsh -File deploy.ps1 -NoBuild     # 只部署 build 目录现有产物
#   pwsh -File deploy.ps1 -NoRestart   # 部署后不启动服务
#   pwsh -File deploy.ps1 -Headless    # 只构建 headless 自检
#
# 背景：FanPilot.exe 运行时会锁住 dist\FanPilot.exe，直接 Copy-Item 会失败
#       而且报错后整个部署中断，很容易在"以为已更新"的情况下实际还是旧版。
#       这个脚本先停进程/服务，复制失败会重试，并在最后校验文件哈希。

param(
    [switch]$NoBuild,
    [switch]$NoRestart,
    [switch]$Headless,
    [int]$Retry = 10,
    [string]$DistPath = ''
)

$ErrorActionPreference = 'Stop'
$root  = $PSScriptRoot
$build = Join-Path $root 'build'

# 发布目录解析顺序：
#   1. -DistPath 显式指定
#   2. app\dist（如果已存在）
#   3. ..\..\FanPilot-release\dist（本项目的实际发布仓库）
# 注意：绝不能对不存在的目录做 New-Item 兜底再当默认值，
#       否则会凭空造出 app\dist 并把产物扔进去，发布目录反而是旧的。
$dist = $DistPath
if (-not $dist) {
    $localDist = Join-Path $root 'dist'
    if (Test-Path $localDist) {
        $dist = $localDist
    } else {
        $repo = Join-Path (Split-Path (Split-Path $root -Parent) -Parent) 'FanPilot-release'
        $dist = Join-Path $repo 'dist'
    }
}

function Step($msg) { Write-Host "==> $msg" -ForegroundColor Cyan }
function Ok($msg)   { Write-Host "    $msg" -ForegroundColor Green }
function Warn($msg) { Write-Host "    $msg" -ForegroundColor Yellow }

# ---------- 0. 权限 ----------
$id = [Security.Principal.WindowsIdentity]::GetCurrent()
$pr = New-Object Security.Principal.WindowsPrincipal($id)
$isAdmin = $pr.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    Warn "当前不是管理员：可以构建，但停服务/写 dist 可能失败"
}

# ---------- 1. 构建 ----------
if (-not $NoBuild) {
    Step '构建'
    $buildScript = Join-Path $root 'build.ps1'
    if ($Headless) {
        & $buildScript -Headless
    } else {
        & $buildScript
    }
    if ($LASTEXITCODE -ne 0) { throw "构建失败（退出码 $LASTEXITCODE）" }
    Ok '构建完成'
}

# ---------- 2. 释放占用 ----------
Step '停止进程与服务'
$needRestart = $false

# 服务：记录原状态，以便部署后恢复
$svc = Get-Service -Name FanPilotSvc -ErrorAction SilentlyContinue
if ($svc -and $svc.Status -ne 'Stopped') {
    $needRestart = $true
    & sc.exe stop FanPilotSvc | Out-Null
    for ($i = 0; $i -lt 20; $i++) {
        Start-Sleep -Milliseconds 300
        $svc.Refresh()
        if ($svc.Status -eq 'Stopped') { break }
    }
    if ($svc.Status -ne 'Stopped') { Warn "服务未能停止（$($svc.Status)），继续尝试" }
    else { Ok 'FanPilotSvc 已停止' }
} else {
    Ok 'FanPilotSvc 未运行'
}

# GUI 进程
$guis = @(Get-Process -Name FanPilot -ErrorAction SilentlyContinue)
if ($guis.Count -gt 0) {
    foreach ($p in $guis) {
        try { Stop-Process -Id $p.Id -Force -ErrorAction Stop; Ok "已结束 FanPilot.exe (PID $($p.Id))" }
        catch { Warn "结束 PID $($p.Id) 失败：$($_.Exception.Message)" }
    }
} else {
    Ok 'FanPilot.exe 未运行'
}

# 等服务/进程真正释放文件句柄
Start-Sleep -Milliseconds 800

# ---------- 3. 复制产物 ----------
Step '部署到 dist'
New-Item -ItemType Directory -Force -Path $dist | Out-Null

$targets = if ($Headless) { @('fanpilot-headless.exe') } else { @('FanPilot.exe', 'FanPilotSvc.exe') }
foreach ($f in $targets) {
    $src = Join-Path $build $f
    $dst = Join-Path $dist  $f
    if (-not (Test-Path $src)) { throw "找不到构建产物：$src" }

    $copied = $false
    for ($i = 0; $i -lt $Retry; $i++) {
        try {
            Copy-Item $src $dst -Force -ErrorAction Stop
            $copied = $true
            break
        } catch {
            Start-Sleep -Milliseconds (300 + $i * 200)
        }
    }
    if (-not $copied) { throw "复制失败（重试 $Retry 次后仍被占用）：$dst" }

    $hs = (Get-FileHash $src -Algorithm SHA256).Hash
    $hd = (Get-FileHash $dst -Algorithm SHA256).Hash
    if ($hs -ne $hd) { throw "哈希不一致，复制可能损坏：$dst" }
    Ok ("{0}  {1:N0} 字节  SHA256 {2}" -f $f, (Get-Item $dst).Length, $hd.Substring(0,12))
}

# ---------- 4. 重启服务 ----------
if (-not $Headless) {
    if ($needRestart -and -not $NoRestart) {
        Step '启动服务'
        & sc.exe start FanPilotSvc | Out-Null
        Start-Sleep -Seconds 3
        $svc = Get-Service -Name FanPilotSvc -ErrorAction SilentlyContinue
        if ($svc -and $svc.Status -eq 'Running') { Ok 'FanPilotSvc 已启动' }
        else { Warn "FanPilotSvc 未能启动（$($svc.Status)）" }
    } elseif ($NoRestart) {
        Step '跳过服务启动（-NoRestart）'
    } else {
        Step '服务原本未运行，不自动启动'
    }
}

Write-Host ''
Write-Host '部署完成。' -ForegroundColor Green
if ($needRestart -and -not $NoRestart) {
    Write-Host '服务已用新版本重启。GUI 如需更新请手动打开（它不会自动重启）。' -ForegroundColor DarkGray
}
