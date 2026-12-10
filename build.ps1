# build.ps1 - 用 MinGW-w64 g++ 直接构建 FanPilot（无需 CMake）
# 用法:  pwsh -File build.ps1            # 构建 build\FanPilot.exe
#        pwsh -File build.ps1 -Headless  # 只构建控制台自检程序
param(
    [switch]$Headless,
    [switch]$Clean
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$gpp  = 'D:\Program Files\MinWG-w64\mingw64_14.2.0\bin\g++.exe'
if (-not (Test-Path $gpp)) {
    $gpp = (Get-Command g++ -ErrorAction SilentlyContinue).Source
}
if (-not $gpp) { throw 'g++ 未找到（检查 D:\Program Files\MinWG-w64）' }

$build = Join-Path $root 'build'
if ($Clean -and (Test-Path $build)) { Remove-Item $build -Recurse -Force }
New-Item -ItemType Directory -Force -Path $build | Out-Null

function Invoke-Gpp {
    param([string[]]$Arguments)
    Write-Host "g++ $($Arguments -join ' ')" -ForegroundColor DarkGray
    & $gpp @Arguments
    if ($LASTEXITCODE -ne 0) { throw "编译失败，退出码 $LASTEXITCODE" }
}

if ($Headless) {
    $args1 = @(
        '-std=c++17', '-O1', '-g0', '-DWIN32_LEAN_AND_MEAN', '-DNOMINMAX', '-DUNICODE', '-D_UNICODE',
        '-I', (Join-Path $root 'src'),
        '-I', (Join-Path $root 'third_party\nlohmann'),
        (Join-Path $root 'src\common.cpp'),
        (Join-Path $root 'src\ec\ec.cpp'),
        (Join-Path $root 'src\sensors\sensors.cpp'),
        (Join-Path $root 'src\control\control.cpp'),
        (Join-Path $root 'tools\headless.cpp'),
        '-o', (Join-Path $build 'fanpilot-headless.exe'),
        '-static', '-static-libgcc', '-static-libstdc++'
    )
    Invoke-Gpp $args1
    Write-Host "OK -> build\fanpilot-headless.exe" -ForegroundColor Green
    return
}

# ---- 资源（exe 图标）----
$windres = Join-Path (Split-Path $gpp) 'windres.exe'
$resObj = Join-Path $build 'app.res.o'
if (Test-Path $windres) {
    & $windres -I (Join-Path $root 'src') (Join-Path $root 'src\app.rc') -O coff -o $resObj
    if ($LASTEXITCODE -ne 0) { throw 'windres 编译 app.rc 失败' }
    Write-Host "res -> app.res.o" -ForegroundColor DarkGray
} else {
    Write-Host "windres 未找到，跳过图标资源" -ForegroundColor Yellow
    $resObj = $null
}

# ---- 后台服务（无 GUI，独立 exe）----
$svcSources = @(
    (Join-Path $root 'src\common.cpp'),
    (Join-Path $root 'src\shared.cpp'),
    (Join-Path $root 'src\ec\ec.cpp'),
    (Join-Path $root 'src\sensors\sensors.cpp'),
    (Join-Path $root 'src\sensors\gmwmi.cpp'),
    (Join-Path $root 'src\control\control.cpp'),
    (Join-Path $root 'src\svc.cpp')
)
$svcArgs = @(
    '-std=c++17', '-O2', '-g0', '-DNDEBUG',
    '-DWIN32_LEAN_AND_MEAN', '-DNOMINMAX', '-DUNICODE', '-D_UNICODE',
    '-I', (Join-Path $root 'src'),
    '-I', (Join-Path $root 'third_party\nlohmann')
) + $svcSources + @(
    '-o', (Join-Path $build 'FanPilotSvc.exe'),
    '-mwindows',
    '-luser32', '-ladvapi32', '-lshell32',
    '-lole32', '-loleaut32', '-lwbemuuid',
    '-static', '-static-libgcc', '-static-libstdc++'
)
Write-Host "building service..." -ForegroundColor Cyan
Invoke-Gpp $svcArgs
Write-Host "OK -> build\FanPilotSvc.exe" -ForegroundColor Green

$imgui = @('imgui.cpp', 'imgui_draw.cpp', 'imgui_tables.cpp', 'imgui_widgets.cpp') |
    ForEach-Object { Join-Path $root "third_party\imgui\$_" }
$backends = @('imgui_impl_win32.cpp', 'imgui_impl_dx11.cpp') |
    ForEach-Object { Join-Path $root "third_party\imgui\backends\$_" }
# GUI 不包含 svc.cpp（它有自己的 WinMain）
$srcs = Get-ChildItem (Join-Path $root 'src') -Recurse -Filter *.cpp | Where-Object { $_.Name -ne 'svc.cpp' } | ForEach-Object { $_.FullName }

$args2 = @(
    '-std=c++17', '-O2', '-g0', '-DNDEBUG', '-municode-none',
    '-DWIN32_LEAN_AND_MEAN', '-DNOMINMAX', '-DUNICODE', '-D_UNICODE',
    '-DIMGUI_DEFINE_MATH_OPERATORS',
    '-I', (Join-Path $root 'src'),
    '-I', (Join-Path $root 'third_party\imgui'),
    '-I', (Join-Path $root 'third_party\imgui\backends'),
    '-I', (Join-Path $root 'third_party\nlohmann')
) + $srcs + $imgui + $backends + ($(if ($resObj) { @($resObj) } else { @() })) + @(
    '-o', (Join-Path $build 'FanPilot.exe'),
    '-mwindows',
    '-ld3d11', '-ldxgi', '-ld3dcompiler', '-ldwmapi',
    '-luser32', '-lgdi32', '-lshell32', '-lole32', '-ladvapi32',
    '-lcomctl32', '-limm32', '-lshlwapi',
    '-loleaut32', '-lwbemuuid',
    '-static', '-static-libgcc', '-static-libstdc++'
)
$args2 = $args2 | Where-Object { $_ -ne '-municode-none' }
Invoke-Gpp $args2
Write-Host "OK -> build\FanPilot.exe" -ForegroundColor Green
Get-Item (Join-Path $build 'FanPilot.exe') | Select-Object Name, Length, LastWriteTime | Format-Table -AutoSize
