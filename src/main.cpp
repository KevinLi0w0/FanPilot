// main.cpp — FanPilot 入口：窗口 / D3D11 / ImGui / 采样控制循环 / 托盘 / 看门狗
#include "common.h"
#include "app.h"
#include "ui/ui.h"
#include "platform/tray.h"
#include "platform/autostart.h"

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

#include <d3d11.h>
#include <shellapi.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cwchar>
#include <string>
#include <algorithm>

using namespace fanpilot;

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// ------------------------------------------------------------------ 全局
static AppState g_st;
static bool     g_running = true;
static bool     g_headless = false;
static bool     g_minimized = false;
static bool     g_hidden = false;

// 第二个实例发给第一个实例的自定义消息：请把已有窗口带到前台。
//
// 为什么不能让第二个实例直接 ShowWindow：
//   窗口虽然被 ShowWindow 变成可见，但第一个实例进程内的 g_hidden 仍然是 true，
//   渲染循环里的 `if (g_hidden) { Sleep(80); continue; }` 会继续跳过所有帧，
//   于是屏幕上只剩一个「从未被绘制过」的空壳窗口——看起来就是透明/黑块，
//   必须双击托盘图标走 CMD_SHOW 才能让 g_hidden 复位、渲染恢复。
// 因此改为让本实例自己处理：收到消息后复位 g_hidden 再前置窗口。
static const UINT WM_FANPILOT_SHOW = WM_APP + 0x51;
static char     g_csvPath[MAX_PATH * 2] = {0};
static int64_t  g_lastTick = 0;
static int64_t  g_lastGpuPoll = 0;
static int64_t  g_lastTray = 0;

static ID3D11Device*           g_dev = nullptr;
static ID3D11DeviceContext*    g_ctx = nullptr;
static IDXGISwapChain*         g_swap = nullptr;
static ID3D11RenderTargetView* g_rtv = nullptr;
static UINT                    g_resizeW = 0, g_resizeH = 0;
static bool                    g_occluded = false;

static const wchar_t* kClass = L"FanPilotWnd";

// ------------------------------------------------------------------ D3D11
static bool CreateDeviceD3D(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd;
    memset(&sd, 0, sizeof(sd));
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL fls[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got;
    HRESULT hr = ::D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, fls, 2, D3D11_SDK_VERSION,
        &sd, &g_swap, &g_dev, &got, &g_ctx);
    if (FAILED(hr)) {
        hr = ::D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, fls, 2, D3D11_SDK_VERSION,
            &sd, &g_swap, &g_dev, &got, &g_ctx);
    }
    if (FAILED(hr)) { LogLine("D3D11: 创建失败 0x%08lX", (unsigned long)hr); return false; }
    return true;
}

static void CreateRtv() {
    ID3D11Texture2D* back = nullptr;
    g_swap->GetBuffer(0, IID_PPV_ARGS(&back));
    if (back) {
        g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
        back->Release();
    }
}

static void CleanupRtv() {
    if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
}

static void CleanupD3D() {
    CleanupRtv();
    if (g_swap) { g_swap->Release(); g_swap = nullptr; }
    if (g_ctx) { g_ctx->Release(); g_ctx = nullptr; }
    if (g_dev) { g_dev->Release(); g_dev = nullptr; }
}

// ------------------------------------------------------------------ 心跳 / CSV
static std::string HeartbeatPath() { return AppDataDir() + "\\heartbeat.txt"; }

static void WriteHeartbeat() {
    std::string p = HeartbeatPath();
    std::string s = std::to_string(NowMs());
    HANDLE h = ::CreateFileW(U2W(p).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD w = 0;
        ::WriteFile(h, s.data(), (DWORD)s.size(), &w, nullptr);
        ::CloseHandle(h);
    }
}

static void DeleteHeartbeat() { ::DeleteFileW(U2W(HeartbeatPath()).c_str()); }

static void CsvInit() {
    SYSTEMTIME st;
    ::GetLocalTime(&st);
    char name[128];
    snprintf(name, sizeof(name), "\\fan-%04d%02d%02d.csv", st.wYear, st.wMonth, st.wDay);
    std::string p = LogsDir() + name;
    strncpy_s(g_csvPath, sizeof(g_csvPath), p.c_str(), _TRUNCATE);
    if (::GetFileAttributesW(U2W(p).c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::string hdr = "time,cpuC,gpuC,cap,dutyCPU,dutyGPU,mode,hard\n";
        HANDLE h = ::CreateFileW(U2W(p).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                 OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD w = 0;
            ::SetFilePointer(h, 0, nullptr, FILE_END);
            ::WriteFile(h, hdr.data(), (DWORD)hdr.size(), &w, nullptr);
            ::CloseHandle(h);
        }
    }
}

static void CsvAppend() {
    if (!g_csvPath[0]) return;
    SYSTEMTIME st;
    ::GetLocalTime(&st);
    char line[256];
    snprintf(line, sizeof(line), "%02d:%02d:%02d,%d,%d,%d,%d,%d,%d,%d\n",
             st.wHour, st.wMinute, st.wSecond, g_st.cpuTemp, g_st.gpuTemp, g_st.writtenCap,
             g_st.dutyC, g_st.dutyG, (int)g_st.cfg.mode, g_st.hardActive ? 1 : 0);
    HANDLE h = ::CreateFileW(U2W(g_csvPath).c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                             OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD w = 0;
        ::WriteFile(h, line, (DWORD)strlen(line), &w, nullptr);
        ::CloseHandle(h);
    }
}

// ------------------------------------------------------------------ 控制循环
static void ControlTick(bool force) {
    int64_t now = NowMs();

    // ---- 后台服务在跑：GUI 只做显示与配置下发，不碰 EC ----
    if (g_st.useService) {
        SharedState s;
        if (g_st.shm.snapshot(s) && s.svcRunning) {
            g_st.ecOk      = (s.ecOk != 0);
            g_st.cpuTemp   = s.cpuTemp;
            g_st.gpuTemp   = s.gpuTemp;
            g_st.boardTemp = s.boardTemp;      // EC 0x59 主板/供电区
            g_st.boardUsed = (s.boardUsed != 0);
            g_st.tempUsed  = s.tempUsed;
            g_st.dutyC     = s.dutyC;
            g_st.dutyG     = s.dutyG;
            g_st.writtenCap = s.capCpu;
            g_st.targetCap = s.targetCap;
            g_st.writeFails = s.writeFails;
            g_st.hardActive = (s.hardActive != 0);
            g_st.gpuTakenOver = (s.fanTaken != 0);

            Sample smp;
            smp.ms = now;
            smp.cpuT = s.cpuTemp;
            smp.gpuT = s.gpuTemp;
            smp.dutyC = s.dutyC;
            smp.dutyG = s.dutyG;
            smp.cap = s.capCpu;
            g_st.history.push_back(smp);
            while (g_st.history.size() > 60) g_st.history.pop_front();
            return;
        }
        g_st.useService = false;
        g_st.toastMsg("后台服务已停止，切换到本地控制", 5000);
    }

    if (force) {
        g_st.writtenCap = -1;
        g_st.ctl.reset();
    }

    // ---- 采样（失败保持上次值，不清 -1，避免界面闪烁）----
    // 节流：EC 总线与 BIOS 共享。原来的实现每个 tick 都读温度，
    // 与 BIOS 的 EC 事务撞车后会造成 ACPI 事件 13/15。这里降到 2 秒一次。
    uint8_t v = 0;
    if (g_st.ecOk) {
        static int64_t lastTemp = 0;
        if (now - lastTemp >= 2000) {
            lastTemp = now;
            if (g_st.ec.read(ecr::TEMP_CPU, v)) {
                g_st.cpuEcTemp = v;
                if (g_st.cpuStale > 0) g_st.cpuStale = 0;
            } else {
                if (g_st.cpuStale < 1000) g_st.cpuStale++;
            }
        }
        g_st.cpuStaleBad = (g_st.cpuStale >= 5);
        // 占空比只是展示用，8 秒读一次足够，少占 EC 总线
        static int64_t lastDuty = 0;
        if (now - lastDuty >= 8000) {
            if (g_st.ec.read(ecr::DUTY_CPU, v)) g_st.dutyC = v;
            if (g_st.ec.read(ecr::DUTY_GPU, v)) g_st.dutyG = v;
            if (g_st.ec.read(ecr::TEMP_2, v) && v > 0) g_st.boardTemp = v;   // 主板/供电区
            lastDuty = now;

            // GPU 风扇是否被别的程序（MSI Afterburner 等）接管：
            // 实际占空比明显高于我们写的上限，说明有人在我们之后又写了一笔。
            if (g_st.writtenCap >= 0 && g_st.writtenCap != 0xFF && g_st.dutyG >= 0) {
                g_st.gpuTakenOver = (g_st.dutyG > g_st.writtenCap + 20);
            } else {
                g_st.gpuTakenOver = false;
            }
        }
    } else {
        g_st.cpuTemp = -1;
        g_st.dutyC = g_st.dutyG = -1;
    }

    // CPU 内核温度：每 2 秒一次（core max 要遍历逻辑处理器，稍慢）
    if (g_st.msrOk) {
        static int64_t lastMsr = 0;
        if (now - lastMsr >= 2000) {
            int pk = g_st.msr.readPackageTemp();
            int cm = g_st.msr.readCoreMaxTemp();
            int best = std::max(pk, cm);
            if (best > 0) {
                g_st.cpuCoreTemp = best;
                if (g_st.msrStale > 0) g_st.msrStale = 0;
            } else if (g_st.msrStale < 1000) {
                g_st.msrStale++;
            }
            lastMsr = now;
        }
    }

    // CPU 有效温度：内核温度优先（更接近 MSI/HWiNFO），失败回退 EC
    g_st.useCoreTemp = (g_st.cpuCoreTemp > 0) && (g_st.msrStale < 2);
    g_st.cpuTemp = g_st.useCoreTemp ? g_st.cpuCoreTemp : g_st.cpuEcTemp;

    if (now - g_lastGpuPoll >= 2000) {
        int gt = g_st.gpu.read();
        if (gt > 0) { g_st.gpuTemp = gt; g_st.gpuStale = 0; }
        else if (g_st.gpuStale < 1000) g_st.gpuStale++;
        g_st.gpuStaleBad = (g_st.gpuStale >= 5);
        g_lastGpuPoll = now;
    }

    // 有效性：某一路连续 5 次读失败才算失效；单次抖动沿用上次值
    bool cpuOk = (g_st.cpuTemp > 0) && (!g_st.cpuStaleBad);
    bool gpuOk = (g_st.gpuTemp > 0) && (!g_st.gpuStaleBad);
    int used = 0;
    if (cpuOk && gpuOk)      used = std::max(g_st.cpuTemp, g_st.gpuTemp);
    else if (cpuOk)          used = g_st.cpuTemp;
    else if (gpuOk)          used = g_st.gpuTemp;

    // 主板/供电区兜底（EC 0x59）：大热容慢速传感器，只在明显偏高时抬升目标。
    // 实测 CPU 满载 90 秒它仅上升 2~3°C，因此不参与实时跟随。
    const int kBoardTempFloor = 55;
    g_st.boardUsed = false;
    if (g_st.boardTemp > 0 && g_st.boardTemp >= kBoardTempFloor && g_st.boardTemp > used) {
        used = g_st.boardTemp;
        g_st.boardUsed = true;
    }

    bool valid = (cpuOk || gpuOk) && used >= 15 && used <= 110;
    if (g_st.dryRun && !g_st.ecOk) { valid = true; used = 55; }

    // 控制输入加校准补偿（EC 0x58 一般比 CPU 核心 DTS 低几度）
    int ctlTemp = used + g_st.cfg.tempOffset;
    if (ctlTemp < 0) ctlTemp = 0;
    g_st.tempUsed = valid ? ctlTemp : -1;

    // ---- 决策 ----
    int cap = g_st.ctl.compute(valid ? (double)ctlTemp : 0.0, valid);
    g_st.capNow = cap;
    g_st.hardActive = g_st.ctl.hardActive();

    // ---- 写入 ----
    bool mayWrite = g_st.ecOk && !g_st.dryRun && g_st.cfg.mode != Mode::Paused;
    if (mayWrite) {
        int target = cap;
        bool need = (g_st.writtenCap < 0) ||
                    (std::abs(target - g_st.writtenCap) >= g_st.cfg.writeThreshold);
        bool rateOk = (g_st.writtenCap < 0) || (now - g_st.lastWriteMs >= 1000);
        if (need && rateOk) {
            uint8_t val = (uint8_t)(target == 0xFF ? 0xFF : target);
            std::string e1, e2;
            bool ok1 = g_st.ec.writeVerify(ecr::CAP_CPU, val, &e1);
            bool ok2 = g_st.ec.writeVerify(ecr::CAP_GPU, val, &e2);
            if (ok1 && ok2) {
                g_st.writtenCap = target;
                g_st.lastWriteMs = (int)now;
                g_st.writeCount++;
                g_st.controlFailStreak = 0;
                if (g_headless)
                    printf("    写 EC 0x2C/0x2D = %s%d  回读 OK\n",
                           val == 0xFF ? "0xFF(不限制) " : "", val);
            } else {
                g_st.controlFailStreak++;
                LogLine("控制: 写入失败（连续 %d 次）%s %s", g_st.controlFailStreak, e1.c_str(), e2.c_str());
                if (g_st.controlFailStreak >= 5 && g_st.cfg.mode != Mode::Paused) {
                    // 只降级一次：反复写 0xFF 会跟抢总线的程序互相打断，状态更混乱。
                    // 降级后靠看门狗 + 用户手动 -Revert 兜底。
                    LogLine("控制: 连续失败 5 次，暂停控制（EC 总线可能被其他程序占用）");
                    g_st.cfg.mode = Mode::Paused;
                    g_st.toastMsg("EC 总线被占用（ThrottleStop/RWEverything？）已暂停控制", 6000);
                }
            }
        }
    }

    // ---- 历史 ----
    Sample s;
    s.ms = now;
    s.cpuT = g_st.cpuTemp;
    s.gpuT = g_st.gpuTemp;
    s.dutyC = g_st.dutyC;
    s.dutyG = g_st.dutyG;
    s.cap = g_st.writtenCap;
    g_st.history.push_back(s);
    while (g_st.history.size() > 60) g_st.history.pop_front();

    // ---- 心跳 / 日志 ----
    if (!g_st.dryRun) {
        WriteHeartbeat();
        CsvAppend();
    }

    if (g_headless) {
        char t[64];
        if (cap == 0xFF) snprintf(t, sizeof(t), "0xFF");
        else snprintf(t, sizeof(t), "%d%%", cap);
        printf("[%02d:%02d:%02d] CPU %3dC  GPU %3dC  上限 %-6s 实际 %3d/%3d  %s\n",
               (int)((now / 1000) / 3600 % 24), (int)((now / 1000) / 60 % 60), (int)((now / 1000) % 60),
               g_st.cpuTemp, g_st.gpuTemp, t, g_st.dutyC, g_st.dutyG,
               g_st.hardActive ? "硬保护" : (g_st.cfg.mode == Mode::Curve ? "曲线" : "其它"));
        fflush(stdout);
    }
}

// ------------------------------------------------------------------ 托盘命令
static void HandleTrayCmd(UINT cmd) {
    switch (cmd) {
        case tray::CMD_SHOW:
            g_hidden = false;
            if (::IsIconic(g_st.hwnd)) ::ShowWindow(g_st.hwnd, SW_RESTORE);
            ::ShowWindow(g_st.hwnd, SW_SHOW);
            ::SetForegroundWindow(g_st.hwnd);
            break;
        case tray::CMD_MODE_CURVE:
            g_st.cfg.mode = Mode::Curve; g_st.ctl.reset(); g_st.writtenCap = -1;
            g_st.toastMsg("已切换到曲线模式");
            break;
        case tray::CMD_MODE_MANUAL33:
            g_st.cfg.mode = Mode::Manual; g_st.cfg.manualCap = 33; g_st.ctl.reset(); g_st.writtenCap = -1;
            g_st.toastMsg("手动 33%");
            break;
        case tray::CMD_MODE_MANUAL50:
            g_st.cfg.mode = Mode::Manual; g_st.cfg.manualCap = 50; g_st.ctl.reset(); g_st.writtenCap = -1;
            g_st.toastMsg("手动 50%");
            break;
        case tray::CMD_MODE_MANUAL75:
            g_st.cfg.mode = Mode::Manual; g_st.cfg.manualCap = 75; g_st.ctl.reset(); g_st.writtenCap = -1;
            g_st.toastMsg("手动 75%");
            break;
        case tray::CMD_MODE_FULL:
            g_st.cfg.mode = Mode::FullSpeed; g_st.ctl.reset(); g_st.writtenCap = -1;
            g_st.toastMsg("全速（0xFF）");
            break;
        case tray::CMD_MODE_PAUSE:
            g_st.cfg.mode = Mode::Paused; g_st.ctl.reset(); g_st.writtenCap = -1;
            g_st.toastMsg("已暂停控制");
            break;
        case tray::CMD_EXIT:
            g_st.wantExit = true;
            break;
        case tray::CMD_REVERT_EXIT:
            g_st.wantExit = true;
            break;
        default:
            return;
    }
    std::string err;
    g_st.cfg.save(&err);
}

// ------------------------------------------------------------------ WndProc
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (ImGui::GetCurrentContext() && ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp))
        return true;

    switch (msg) {
        case WM_NCCALCSIZE:
            if (wp == TRUE) return 0;   // 去掉系统边框，客户区铺满
            break;

        case WM_NCHITTEST: {
            POINT pt;
            pt.x = (LONG)(short)LOWORD(lp);
            pt.y = (LONG)(short)HIWORD(lp);
            RECT rc;
            ::GetWindowRect(hwnd, &rc);
            const int b = 6;
            bool left = pt.x < rc.left + b, right = pt.x >= rc.right - b;
            bool top = pt.y < rc.top + b, bottom = pt.y >= rc.bottom - b;
            if (top && left) return HTTOPLEFT;
            if (top && right) return HTTOPRIGHT;
            if (bottom && left) return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (left) return HTLEFT;
            if (right) return HTRIGHT;
            if (top) return HTTOP;
            if (bottom) return HTBOTTOM;
            return HTCLIENT;
        }

        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) {
                g_resizeW = LOWORD(lp);
                g_resizeH = HIWORD(lp);
            }
            return 0;

        case tray::WM_TRAY: {
            UINT cmd = tray::handleMessage(wp, lp);
            if (cmd) HandleTrayCmd(cmd);
            return 0;
        }

        case WM_FANPILOT_SHOW:
            // 第二个实例请求显示：由本实例复位隐藏状态并前置窗口，
            // 这样渲染循环会立刻恢复出帧，不会留下未绘制的透明壳。
            g_hidden = false;
            if (!g_running) break;
            if (::IsIconic(hwnd)) ::ShowWindow(hwnd, SW_RESTORE);
            ::ShowWindow(hwnd, SW_SHOW);
            ::SetForegroundWindow(hwnd);
            ::SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0,
                           SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
            LogLine("窗口: 收到第二个实例的显示请求，已复位隐藏状态并前置");
            return 0;

        case WM_POWERBROADCAST:
            if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND) {
                LogLine("系统: 从睡眠恢复，3 秒后重新套用曲线");
                ::Sleep(3000);
                g_st.ctl.reset();
                g_st.writtenCap = -1;
                ControlTick(true);
            }
            return true;

        case WM_QUERYENDSESSION:
            // 关机/注销：立刻把上限写回 0xFF（不拆设备，避免影响关机流程）
            if (g_st.ecOk) {
                g_st.ec.write(ecr::CAP_CPU, ecr::CAP_OFF, nullptr);
                g_st.ec.write(ecr::CAP_GPU, ecr::CAP_OFF, nullptr);
                LogLine("系统关机/注销：已恢复风扇上限 0xFF");
            }
            return TRUE;

        case WM_CLOSE:
            if (g_st.cfg.minimizeToTray) {
                g_st.wantHide = true;
                return 0;
            }
            ::DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            ::PostQuitMessage(0);
            g_running = false;
            return 0;
    }
    return ::DefWindowProcW(hwnd, msg, wp, lp);
}

// ------------------------------------------------------------------ 服务安装
static int runHiddenCmd(const std::wstring& cmdline) {
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    memset(&pi, 0, sizeof(pi));
    std::wstring c = cmdline;
    if (!::CreateProcessW(nullptr, &c[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                          nullptr, nullptr, &si, &pi)) return -1;
    ::WaitForSingleObject(pi.hProcess, 20000);
    DWORD code = 1;
    ::GetExitCodeProcess(pi.hProcess, &code);
    ::CloseHandle(pi.hProcess);
    ::CloseHandle(pi.hThread);
    return (int)code;
}

static std::wstring SvcExePath() {
    std::wstring dir = U2W(ExeDirU());
    return dir + L"\\FanPilotSvc.exe";
}

static int DoInstallService(bool start) {
    LogInit(false);
    if (!IsAdmin()) {
        ::MessageBoxW(nullptr, L"安装后台服务需要管理员权限。\n请右键『以管理员身份运行』后再试。",
                       L"FanPilot", MB_OK | MB_ICONWARNING);
        return 2;
    }
    std::wstring svc = SvcExePath();
    if (::GetFileAttributesW(svc.c_str()) == INVALID_FILE_ATTRIBUTES) {
        ::MessageBoxW(nullptr, L"找不到 FanPilotSvc.exe（应与 FanPilot.exe 在同一目录）。",
                       L"FanPilot", MB_OK | MB_ICONERROR);
        return 3;
    }

    // 直接用 SCM API，不再拼接 sc.exe 命令行：
    //   - sc.exe 的输出在中文系统是「成功」，匹配英文 SUCCESS 会误判失败
    //   - 命令行里的 `binPath=` 引号转义容易出错
    // 用 API 还能拿到精确的 Win32 错误码。
    std::wstring binPath = L"\"" + svc + L"\"";
    SC_HANDLE scm = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE);
    if (!scm) {
        DWORD e = ::GetLastError();
        wchar_t msg[256];
        swprintf_s(msg, L"无法打开服务管理器（Win32 %lu）。请以管理员身份运行。", (unsigned long)e);
        ::MessageBoxW(nullptr, msg, L"FanPilot", MB_OK | MB_ICONERROR);
        return 4;
    }

    // 停掉并删除旧服务定义，确保服务指向当前安装目录
    SC_HANDLE old = ::OpenServiceW(scm, L"FanPilotSvc",
        SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE | SERVICE_CHANGE_CONFIG);
    if (old) {
        SERVICE_STATUS st;
        if (::QueryServiceStatus(old, &st) && st.dwCurrentState != SERVICE_STOPPED) {
            ::ControlService(old, SERVICE_CONTROL_STOP, &st);
            for (int i = 0; i < 100; i++) {
                ::Sleep(100);
                if (!::QueryServiceStatus(old, &st) || st.dwCurrentState == SERVICE_STOPPED) break;
            }
        }
        ::DeleteService(old);
        ::CloseServiceHandle(old);
        ::Sleep(500);
    }

    SC_HANDLE sh = ::CreateServiceW(
        scm, L"FanPilotSvc", L"FanPilot Fan Control Service",
        SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
        SERVICE_ERROR_NORMAL, binPath.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr);
    DWORD createErr = ::GetLastError();
    if (!sh) {
        // 服务可能因旧实例未删干净而仍存在：尝试打开并改配置
        sh = ::OpenServiceW(scm, L"FanPilotSvc", SERVICE_ALL_ACCESS);
        if (sh) {
            if (!::ChangeServiceConfigW(sh, SERVICE_NO_CHANGE, SERVICE_AUTO_START,
                    SERVICE_ERROR_NORMAL, binPath.c_str(), nullptr, nullptr, nullptr, nullptr,
                    nullptr, L"FanPilot Fan Control Service")) {
                DWORD e2 = ::GetLastError();
                ::CloseServiceHandle(sh);
                ::CloseServiceHandle(scm);
                wchar_t msg[256];
                swprintf_s(msg, L"服务配置失败（Win32 %lu）。", (unsigned long)e2);
                ::MessageBoxW(nullptr, msg, L"FanPilot", MB_OK | MB_ICONERROR);
                return 4;
            }
        } else {
            ::CloseServiceHandle(scm);
            wchar_t msg[256];
            swprintf_s(msg, L"创建服务失败（Win32 %lu）。请检查 FanPilotSvc.exe 是否被杀毒软件拦截。",
                       (unsigned long)createErr);
            ::MessageBoxW(nullptr, msg, L"FanPilot", MB_OK | MB_ICONERROR);
            return 4;
        }
    }

    SERVICE_DESCRIPTIONW desc;
    desc.lpDescription = (LPWSTR)L"FanPilot fan curve control (EC 0x2C/0x2D)";
    ::ChangeServiceConfig2W(sh, SERVICE_CONFIG_DESCRIPTION, &desc);

    bool running = false;
    UINT boxIcon = MB_ICONWARNING;
    const wchar_t* boxText = L"服务已创建，但启动失败。请查看 C:\\Windows\\System32\\config\\systemprofile\\AppData\\Roaming\\FanPilot\\fanpilot.log";
    if (start) {
        if (::StartServiceW(sh, 0, nullptr)) {
            for (int i = 0; i < 100; i++) {
                ::Sleep(100);
                SERVICE_STATUS st;
                if (::QueryServiceStatus(sh, &st) && st.dwCurrentState == SERVICE_RUNNING) {
                    running = true;
                    break;
                }
            }
        } else if (::GetLastError() == ERROR_SERVICE_ALREADY_RUNNING) {
            running = true;
        }
        LogLine("安装服务: start=%d running=%d err=%lu", start ? 1 : 0, running ? 1 : 0,
                (unsigned long)::GetLastError());
        if (running) {
            boxIcon = MB_ICONINFORMATION;
            boxText = L"后台服务已安装并启动。\n\n以后开机自动运行，不再需要管理员权限或 UAC。";
        }
    } else {
        boxIcon = MB_ICONINFORMATION;
        boxText = L"后台服务已安装（未启动）。";
    }

    ::CloseServiceHandle(sh);
    ::CloseServiceHandle(scm);
    ::MessageBoxW(nullptr, boxText, L"FanPilot", MB_OK | boxIcon);
    return 0;
}

static int DoUninstallService() {
    LogInit(false);
    if (!IsAdmin()) {
        ::MessageBoxW(nullptr, L"卸载服务需要管理员权限。", L"FanPilot", MB_OK | MB_ICONWARNING);
        return 2;
    }
    runHiddenCmd(L"sc.exe stop FanPilotSvc");
    ::Sleep(1000);
    int rc = runHiddenCmd(L"sc.exe delete FanPilotSvc");
    ::MessageBoxW(nullptr, rc == 0 ? L"后台服务已卸载。" : L"卸载失败（可能本来就没安装）。",
                   L"FanPilot", MB_OK | MB_ICONINFORMATION);
    return 0;
}

// ------------------------------------------------------------------ 崩溃兜底
// 移除计划任务看门狗后，用进程内异常过滤器兜底：崩溃瞬间尽量把 0x2C/0x2D 写回 0xFF。
static Ec* g_ecForCrash = nullptr;

static LONG WINAPI CrashFilter(EXCEPTION_POINTERS* /*ep*/) {
    if (g_ecForCrash && g_ecForCrash->isOpen()) {
        g_ecForCrash->write(ecr::CAP_CPU, ecr::CAP_OFF, nullptr);
        g_ecForCrash->write(ecr::CAP_GPU, ecr::CAP_OFF, nullptr);
    }
    LogLine("崩溃: 已尝试把风扇上限恢复为 0xFF");
    LogFlush();
    return EXCEPTION_EXECUTE_HANDLER;
}

// ------------------------------------------------------------------ 自提权重启
static void ElevateSelf() {
    wchar_t path[MAX_PATH * 2] = {0};
    ::GetModuleFileNameW(nullptr, path, (DWORD)(sizeof(path) / sizeof(path[0])));
    SHELLEXECUTEINFOW sei;
    memset(&sei, 0, sizeof(sei));
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = path;
    sei.nShow = SW_SHOWNORMAL;
    LogLine("提权: 请求以管理员身份重启");
    if (::ShellExecuteExW(&sei)) {
        LogLine("提权: 已提交（新实例启动后本实例退出）");
        g_running = false;
        if (g_st.hwnd) ::DestroyWindow(g_st.hwnd);
    } else {
        LogLine("提权: 失败或被取消 (%lu)", (unsigned long)::GetLastError());
        g_st.toastMsg("提权被取消或失败", 4000);
    }
}

// ------------------------------------------------------------------ 退出清理
static void Shutdown(bool revert) {
    LogLine("退出: 开始清理（revert=%d）", revert ? 1 : 0);
    if (g_st.ecOk && !g_st.dryRun) {
        std::string e;
        bool ok1 = g_st.ec.writeVerify(ecr::CAP_CPU, ecr::CAP_OFF, &e);
        bool ok2 = g_st.ec.writeVerify(ecr::CAP_GPU, ecr::CAP_OFF, &e);
        LogLine("退出: 写回 0xFF CPU=%d GPU=%d", ok1 ? 1 : 0, ok2 ? 1 : 0);
    }
    DeleteHeartbeat();
    tray::shutdown();
    g_st.gpu.shutdown();
    g_st.ec.close();
    LogFlush();
    (void)revert;
}

// ------------------------------------------------------------------ 模式：revert / watchdog / headless
static int DoRevert() {
    // 不创建控制台窗口（否则从脚本/任务调用时会闪一个黑框）
    LogInit(false);
    Ec ec;
    std::string err;
    if (!ec.open(err)) {
        printf("失败：%s\n", err.c_str());
        return 2;
    }
    bool a = ec.writeVerify(ecr::CAP_CPU, ecr::CAP_OFF, &err);
    bool b = ec.writeVerify(ecr::CAP_GPU, ecr::CAP_OFF, &err);
    LogLine("revert: 0x2C=%s 0x2D=%s", a ? "OK" : "FAIL", b ? "OK" : "FAIL");
    ec.close();
    wchar_t msg[512];
    swprintf_s(msg, L"风扇上限已恢复为 0xFF（不限制）\n\n0x2C(CPU): %s\n0x2D(GPU): %s",
               a ? L"OK" : L"失败", b ? L"失败" : L"OK");
    ::MessageBoxW(nullptr, msg, L"FanPilot — 恢复原厂", MB_OK | MB_ICONINFORMATION);
    return (a && b) ? 0 : 1;
}

static int DoWatchdog() {
    LogInit(false);
    std::string hb = HeartbeatPath();
    int64_t age = FileAgeMs(hb);
    if (age < 0) return 0;                       // 没有心跳 = 正常退出
    if (age <= 90000) return 0;                  // 心跳新鲜 = 主控活着

    LogLine("看门狗: 心跳已停 %.0f 秒，放开风扇上限", (double)age / 1000.0);
    Ec ec;
    std::string err;
    if (!ec.open(err)) {
        LogLine("看门狗: %s", err.c_str());
        return 1;
    }
    ec.writeVerify(ecr::CAP_CPU, ecr::CAP_OFF, nullptr);
    ec.writeVerify(ecr::CAP_GPU, ecr::CAP_OFF, nullptr);
    ec.close();
    DeleteHeartbeat();
    return 0;
}

static int RunHeadless() {
    printf("=== FanPilot headless 控制循环（Ctrl+C 退出）===\n");
    std::string err;
    if (g_st.ec.open(err)) {
        g_st.ecOk = true;
        printf("EC 已连接\n");
    } else {
        printf("EC 不可用：%s\n", err.c_str());
        printf("（继续用演示数据运行，不会写 EC）\n");
    }
    g_st.gpu.init();
    g_st.ctl.setConfig(&g_st.cfg);
    CsvInit();

    while (g_running) {
        if (::GetAsyncKeyState(VK_CONTROL) & 0x8000) {
            if (::GetAsyncKeyState('C') & 0x8000) break;
        }
        int64_t now = NowMs();
        if (g_lastTick == 0 || now - g_lastTick >= g_st.cfg.intervalMs) {
            ControlTick(g_lastTick == 0);
            g_lastTick = now;
        }
        ::Sleep(50);
    }
    Shutdown(true);
    printf("已退出，风扇上限已恢复 0xFF\n");
    return 0;
}

// ------------------------------------------------------------------ WinMain
int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int) {
    // ---- 命令行 ----
    bool wantRevert = false, wantWatchdog = false, wantDry = false;
    bool wantInstallSvc = false, wantUninstallSvc = false;
    {
        int argc = 0;
        LPWSTR* argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
        for (int i = 1; i < argc && argv; i++) {
            std::wstring a = argv[i];
            if (a == L"--revert")    wantRevert = true;
            if (a == L"--watchdog")  wantWatchdog = true;
            if (a == L"--minimized") g_minimized = true;
            if (a == L"--dry")       wantDry = true;
            if (a == L"--headless")  g_headless = true;
            if (a == L"--install-service")   wantInstallSvc = true;
            if (a == L"--uninstall-service") wantUninstallSvc = true;
        }
        if (argv) ::LocalFree(argv);
    }

    if (wantInstallSvc)   return DoInstallService(true);
    if (wantUninstallSvc) return DoUninstallService();
    if (wantRevert)   return DoRevert();
    if (wantWatchdog) return DoWatchdog();

    LogInit(g_headless);
    g_st.dryRun = wantDry;

    // 说明：exe 的 manifest 声明了 requireAdministrator，正常双击/自启时
    // Windows 会弹出标准 UAC 让用户确认。这里只做日志记录，不做任何"绕过"。
    LogLine("启动: 管理员=%d", IsAdmin() ? 1 : 0);
    if (IsAdmin()) autostart::cleanupLegacy();   // 清掉旧版计划任务
    LogLine("启动: %s  参数 dry=%d min=%d headless=%d", ExePathU().c_str(),
            wantDry ? 1 : 0, g_minimized ? 1 : 0, g_headless ? 1 : 0);

    // ---- 配置迁移：把旧的 %APPDATA%\FanPilot\config.json 搬到共用目录 ----
    {
        std::string shared = Config::path();
        std::string legacy = AppDataDir() + "\\config.json";
        if (shared != legacy) {
            if (::GetFileAttributesW(U2W(shared).c_str()) == INVALID_FILE_ATTRIBUTES &&
                ::GetFileAttributesW(U2W(legacy).c_str()) != INVALID_FILE_ATTRIBUTES) {
                if (::CopyFileW(U2W(legacy).c_str(), U2W(shared).c_str(), FALSE)) {
                    LogLine("配置: 已从 %s 迁移到共用目录 %s", legacy.c_str(), shared.c_str());
                }
            }
        }
    }

    // ---- 配置 / 传感器 ----
    g_st.cfg.load(nullptr);
    LogLine("配置: 曲线路径 %s（%d 点）", Config::path().c_str(), (int)g_st.cfg.curve.pts.size());
    g_st.ctl.setConfig(&g_st.cfg);
    g_st.manualSlider = g_st.cfg.manualCap;

    std::string err;
    ::SetUnhandledExceptionFilter(CrashFilter);
    g_ecForCrash = &g_st.ec;

    // ---- 优先连后台服务（普通权限即可，服务负责实际的 EC 读写）----
    if (g_st.shm.openClient()) {
        SharedState ss;
        g_st.shm.snapshot(ss);
        if (ss.svcRunning) {
            g_st.useService = true;
            g_st.pushToService();   // 立刻把本地曲线推给服务，避免服务用默认曲线
            LogLine("启动: 已连接后台服务 FanPilotSvc，且已推送当前曲线");
        } else {
            LogLine("启动: 找到共享内存但服务未运行");
        }
    } else {
        LogLine("启动: 未检测到后台服务，回退到本地控制（需要管理员）");
    }

    if (g_st.useService) {
        // 服务模式下 GUI 不碰硬件，避免无谓的失败日志
        g_st.ecOk = true;
        g_st.msrOk = true;
    } else {
        if (g_st.ec.open(err)) {
            g_st.ecOk = true;
            LogLine("EC 已连接");
        } else {
            g_st.ecErr = err;
            LogLine("EC 不可用：%s", err.c_str());
        }
        std::string merr;
        if (g_st.msr.open(merr)) {
            g_st.msrOk = true;
            LogLine("MSR: CPU 内核温度可用，TjMax=%d", g_st.msr.tjMax());
        } else {
            LogLine("MSR: %s（回退到 EC 0x58）", merr.c_str());
        }
        g_st.gpu.init();
    }

    if (g_headless) return RunHeadless();

    // ---- DPI ----
    {
        typedef BOOL(WINAPI * PFN_SetCtx)(HANDLE);
        HMODULE u32 = ::GetModuleHandleW(L"user32.dll");
        bool done = false;
        if (u32) {
            PFN_SetCtx p = (PFN_SetCtx)::GetProcAddress(u32, "SetProcessDpiAwarenessContext");
            if (p) done = p((HANDLE)-4) != 0;   // PER_MONITOR_AWARE_V2
            else LogLine("DPI: 找不到 SetProcessDpiAwarenessContext");
        }
        // manifest 里已声明 permonitorv2，这里再调用通常返回失败（已设置过），属正常
        if (!done) ::SetProcessDPIAware();
    }

    UINT dpi = 96;
    {
        HMODULE u32 = ::GetModuleHandleW(L"user32.dll");
        if (u32) {
            typedef UINT(WINAPI * PFN)(void);
            PFN p = (PFN)::GetProcAddress(u32, "GetDpiForSystem");
            if (p) dpi = p();
        }
    }
    float scale = (float)dpi / 96.0f;

    // ---- 单实例 ----
    HANDLE mtx = ::CreateMutexW(nullptr, FALSE, L"Local\\FanPilot_SingleInstance");
    if (::GetLastError() == ERROR_ALREADY_EXISTS) {
        // 已有实例：请求它自己把窗口带到前台，然后本进程退出。
        // 第一个实例可能仍在初始化（窗口还没创建），所以最多重试 3 秒。
        // 注意这里绝不能自己 ShowWindow —— 那会造成未绘制的透明窗口。
        HWND old = nullptr;
        for (int i = 0; i < 30; i++) {
            old = ::FindWindowW(kClass, nullptr);
            if (old) break;
            ::Sleep(100);
        }
        if (old) {
            ::PostMessageW(old, WM_FANPILOT_SHOW, 0, 0);
            LogLine("已有实例在运行，已请求它显示窗口，本次退出");
        } else {
            LogLine("已有实例在运行，但暂未找到窗口（可能仍在启动），本次退出");
        }
        return 0;
    }

    // ---- 窗口 ----
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.hIcon = (HICON)::LoadImageW(hInst, MAKEINTRESOURCEW(101), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE);
    wc.hIconSm = (HICON)::LoadImageW(hInst, MAKEINTRESOURCEW(101), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE);
    wc.lpszClassName = kClass;
    ::RegisterClassExW(&wc);

    RECT wa = {0, 0, 1280, 800};
    ::SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int scrW = wa.right - wa.left, scrH = wa.bottom - wa.top;
    int physW = ::GetSystemMetrics(SM_CXSCREEN);
    int physH = ::GetSystemMetrics(SM_CYSCREEN);
    if (physW < scrW) physW = scrW;
    if (physH < scrH) physH = scrH;
    // 目标 980x700 逻辑像素；物理空间不够时按比例缩，保证整窗可见
    int winW = (int)(720.0f * scale);
    int winH = (int)(500.0f * scale);
    if (winW > (int)(physW * 0.95f)) winW = (int)(physW * 0.95f);
    if (winH > (int)(physH * 0.94f)) winH = (int)(physH * 0.94f);
    LogLine("窗口: phys=%dx%d work=%dx%d scale=%.2f -> %dx%d", physW, physH, scrW, scrH, scale, winW, winH);
    int winX = wa.left + (scrW - winW) / 2;
    int winY = wa.top + (scrH - winH) / 2;

    HWND hwnd = ::CreateWindowExW(
        WS_EX_APPWINDOW, kClass, L"FanPilot",
        WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_SYSMENU,
        winX, winY, winW, winH, nullptr, nullptr, hInst, nullptr);
    if (!hwnd) {
        LogLine("创建窗口失败 (%lu)", (unsigned long)::GetLastError());
        return 1;
    }
    g_st.hwnd = hwnd;
    {
        HICON big = (HICON)::LoadImageW(hInst, MAKEINTRESOURCEW(101), IMAGE_ICON,
                                        ::GetSystemMetrics(SM_CXICON), ::GetSystemMetrics(SM_CYICON), 0);
        HICON small = (HICON)::LoadImageW(hInst, MAKEINTRESOURCEW(101), IMAGE_ICON,
                                          ::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON), 0);
        if (big)   ::SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)big);
        if (small) ::SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)small);
    }

    // Win11 圆角（33 = DWMWA_WINDOW_CORNER_PREFERENCE）
    {
        typedef HRESULT(WINAPI * PFN_DwmSetWindowAttribute)(HWND, DWORD, LPCVOID, DWORD);
        HMODULE dwm = ::LoadLibraryW(L"dwmapi.dll");
        if (dwm) {
            PFN_DwmSetWindowAttribute p =
                (PFN_DwmSetWindowAttribute)::GetProcAddress(dwm, "DwmSetWindowAttribute");
            if (p) {
                int pref = 2;   // DWMWA_WINDOW_CORNER_PREFERENCE = DWMWCP_ROUND
                p(hwnd, 33, &pref, sizeof(pref));
                int ncr = 1;    // DWMWA_NCRENDERING_POLICY = DWMNCRP_ENABLED
                p(hwnd, 2, &ncr, sizeof(ncr));
                int dark = 1;   // DWMWA_USE_IMMERSIVE_DARK_MODE
                p(hwnd, 20, &dark, sizeof(dark));
            }
        }
    }

    if (!CreateDeviceD3D(hwnd)) {
        ::DestroyWindow(hwnd);
        return 1;
    }
    CreateRtv();

    ::ShowWindow(hwnd, g_minimized ? SW_HIDE : SW_SHOW);
    ::UpdateWindow(hwnd);
    g_hidden = g_minimized;

    // ---- ImGui ----
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    uiInit(hwnd);
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_dev, g_ctx);

    // ---- 托盘 ----
    tray::init(hwnd, hInst, L"FanPilot", -1);

    CsvInit();
    g_st.startMs = NowMs();



    // ---- 主循环 ----
    while (g_running) {
        MSG msg;
        while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) g_running = false;
        }
        if (!g_running) break;

        if (g_occluded) {
            // 旧实现一旦 Present 返回 DXGI_STATUS_OCCLUDED 就把 g_occluded=true 并
            // 永久 continue；但 Present 只在未 occluded 的分支里被调用，所以这个标志
            // 永远清不掉，窗口被遮挡/最小化一次之后界面就"卡死"（不再刷新）。
            // 正确做法：用 Present(0, DXGI_PRESENT_TEST) 周期性探测，恢复可见后放行。
            HRESULT hrTest = g_swap ? g_swap->Present(0, DXGI_PRESENT_TEST) : S_OK;
            if (hrTest == DXGI_STATUS_OCCLUDED) { ::Sleep(10); continue; }
            g_occluded = false;
        }

        if (g_resizeW || g_resizeH) {
            if (g_dev) {
                CleanupRtv();
                g_swap->ResizeBuffers(0, g_resizeW, g_resizeH, DXGI_FORMAT_UNKNOWN, 0);
                CreateRtv();
            }
            g_resizeW = g_resizeH = 0;
        }

        // 控制节拍
        int64_t now = NowMs();
        if (g_lastTick == 0 || now - g_lastTick >= g_st.cfg.intervalMs) {
            ControlTick(g_lastTick == 0);
            g_lastTick = now;
        }

        // 托盘提示
        if (now - g_lastTray > 2000) {
            wchar_t tip[128];
            swprintf_s(tip, L"FanPilot  CPU %d°C / GPU %d°C · %s",
                       g_st.cpuTemp, g_st.gpuTemp,
                       g_st.writtenCap == 0xFF ? L"不限制"
                                               : (g_st.writtenCap >= 0 ? L"限速中" : L"--"));
            tray::update(tip, std::max(g_st.cpuTemp, g_st.gpuTemp));
            g_lastTray = now;
        }

        if (g_st.wantElevate) {
            g_st.wantElevate = false;
            ElevateSelf();
        }
        if (!g_running) break;

        // 隐藏 / 退出
        if (g_st.wantHide) {
            g_st.wantHide = false;
            if (g_st.cfg.minimizeToTray) {
                ::ShowWindow(hwnd, SW_HIDE);
                g_hidden = true;
            } else {
                ::DestroyWindow(hwnd);
                g_running = false;
            }
        }
        if (g_st.wantExit) {
            g_running = false;
            ::DestroyWindow(hwnd);
        }
        if (!g_running) break;

        // ---- 隐藏到托盘：只采样不渲染，避免后台烧 GPU/CPU ----
        if (g_hidden) {
            ::Sleep(80);
            continue;
        }

        // ---- 帧率上限 ~30fps ----
        {
            static int64_t lastFrame = 0;
            int64_t t2 = NowMs();
            int64_t el = t2 - lastFrame;
            if (lastFrame != 0 && el < 33) ::Sleep((DWORD)(33 - el));
            lastFrame = NowMs();
        }

        // ---- 渲染 ----
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        uiRender(g_st);
        ImGui::Render();

        const float clear[4] = {0.055f, 0.067f, 0.086f, 1.0f};
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        HRESULT hr = g_swap->Present(1, 0);
        if (hr == DXGI_STATUS_OCCLUDED) {
            g_occluded = true;
            ::Sleep(10);
        } else {
            g_occluded = false;
        }
    }

    // ---- 清理 ----
    Shutdown(true);
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CleanupD3D();
    ::DestroyWindow(hwnd);
    ::UnregisterClassW(kClass, hInst);
    if (mtx) ::CloseHandle(mtx);
    return 0;
}
