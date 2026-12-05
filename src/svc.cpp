// svc.cpp — FanPilotSvc：以后台服务（SYSTEM）身份执行 EC 控制
// 服务开机自动启动，全程无 UAC；GUI 以普通权限运行，只通过共享内存显示/改配置。
#include "common.h"
#include "shared.h"
#include "ec/ec.h"
#include "sensors/sensors.h"
#include "control/control.h"

#include <cstdio>
#include <string>

using namespace fanpilot;

static SERVICE_STATUS_HANDLE g_ssh = nullptr;
static SERVICE_STATUS        g_status;
static HANDLE                g_stopEvent = nullptr;

static Ec       g_ec;
static Msr      g_msr;
static GpuTemp  g_gpu;
static Shared   g_shm;
static Controller g_ctl;
static Config   g_cfg;

static volatile bool g_running = false;

// ------------------------------------------------------------------ 主板/供电区温度（EC 0x59）
// 实测（2026-12-05，i7-12650H + RTX 4060）：
//   静置 44°C → CPU 满载 90 秒后 46~47°C（同期 CPU 内核 45→56°C）
//   负载停止后不回落（热容大）
//   与 GPU 温度无相关性
// 结论：这是一个大热容的慢速传感器（主板 / 供电模块附近），
//       不能参与实时调速（响应要分钟级），只在它明显偏高时说明机箱内整体
//       散热吃紧，此时抬升目标温度做兜底。
static const int kBoardTempFloor = 55;   // 介入阈值（°C）

// ------------------------------------------------------------------ 状态上报
static void SetStatus(DWORD state, DWORD exitCode = 0, DWORD waitHint = 0) {
    g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_status.dwCurrentState = state;
    g_status.dwWin32ExitCode = exitCode;
    g_status.dwWaitHint = waitHint;
    g_status.dwControlsAccepted = (state == SERVICE_START_PENDING) ? 0 : SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    ::SetServiceStatus(g_ssh, &g_status);
}

// 从共享内存取配置（GUI 写的曲线/模式）
static void PullConfig(SharedState& s) {
    for (int i = 0; i < 21; i++) g_cfg.curve.pts[i].p = s.curve[i];
    g_cfg.mode = (s.mode == 3) ? Mode::FullSpeed : Mode::Curve;
    g_cfg.minCap = s.minCap;
    g_cfg.maxTemp = s.maxTemp;
    g_cfg.panicTemp = s.panicTemp;
}

// ------------------------------------------------------------------ 主控制循环
static void ControlLoop() {
    int64_t lastMsr = 0;
    int64_t lastGpu = 0;
    int64_t lastDuty = 0;
    int64_t lastEc = 0;      // EC 温度采样节流
    int64_t lastHb = 0;
    int64_t start = NowMs();
    int64_t lastCfgSeq = -1;

    int cpuEcTemp = -1, cpuCoreTemp = -1;
    int cpuStale = 0, gpuStale = 0, msrStale = 0;
    int written = -1;
    int writeFails = 0;
    int64_t lastWrite = 0;
    g_ctl.setConfig(&g_cfg);

    while (g_running) {
        int64_t now = NowMs();

        // ---- 配置变更检测：共享内存 cfgSeq（GUI 推送）+ config.json 修改时间（兜底）----
        SharedState snap;
        bool cfgChanged = false;
        if (g_shm.snapshot(snap)) {
            if (snap.cfgSeq != lastCfgSeq) {
                lastCfgSeq = snap.cfgSeq;
                PullConfig(snap);
                cfgChanged = true;
            }
        }
        {
            static int64_t lastMtime = -1;
            int64_t mt = FileMtimeMs(Config::path());
            if (lastMtime < 0) lastMtime = mt;
            else if (mt > 0 && mt != lastMtime) {
                lastMtime = mt;
                std::string e;
                if (g_cfg.load(&e)) {
                    for (int i = 0; i < 21 && i < (int)g_cfg.curve.pts.size(); i++)
                        g_cfg.curve.pts[i].t = (double)(i * 5);
                    LogLine("服务: 检测到配置文件变更，已重新载入");
                    cfgChanged = true;
                }
            }
        }
        if (cfgChanged) {
            g_ctl.reset();
            written = -1;
            // 把新曲线同步回共享内存，保持两边一致
            if (g_shm.lock()) {
                SharedState* sp = g_shm.ptr();
                for (int i = 0; i < 21 && i < (int)g_cfg.curve.pts.size(); i++) sp->curve[i] = g_cfg.curve.pts[i].p;
                sp->mode = (g_cfg.mode == Mode::FullSpeed) ? 3 : 0;
                sp->minCap = g_cfg.minCap;
                sp->maxTemp = g_cfg.maxTemp;
                sp->panicTemp = g_cfg.panicTemp;
                g_shm.unlock();
            }
        }

        // ---- EC 采样 ----
        // 节流：EC 总线与 BIOS 共享，采样越频繁越容易撞车。
        // 温度 2 秒一次、占空比 8 秒一次，对风扇曲线完全够用，
        // 总线占用时长降低到原来的 1/2 ~ 1/3。
        uint8_t v = 0;
        if (g_ec.isOpen()) {
            if (now - lastEc >= 2000) {
                lastEc = now;
                if (g_ec.read(ecr::TEMP_CPU, v)) { cpuEcTemp = v; cpuStale = 0; }
                else if (cpuStale < 1000) cpuStale++;
            }

            if (now - lastDuty >= 8000) {
                uint8_t d1 = 0, d2 = 0, d3 = 0;
                int dc = -1, dg = -1, db = -1;
                if (g_ec.read(ecr::DUTY_CPU, d1)) dc = d1;
                if (g_ec.read(ecr::DUTY_GPU, d2)) dg = d2;
                if (g_ec.read(ecr::TEMP_2, d3))   db = d3;   // 主板/供电区温度
                if (g_shm.lock()) {
                    if (dc >= 0) g_shm.ptr()->dutyC = dc;
                    if (dg >= 0) g_shm.ptr()->dutyG = dg;
                    if (db > 0)  g_shm.ptr()->boardTemp = db;
                    g_shm.unlock();
                }
                lastDuty = now;
            }
        }

        // ---- MSR 内核温度（2 秒）----
        if (g_msr.isOpen() && now - lastMsr >= 2000) {
            int pk = g_msr.readPackageTemp();
            int cm = g_msr.readCoreMaxTemp();
            int best = (pk > cm) ? pk : cm;
            if (best > 0) { cpuCoreTemp = best; msrStale = 0; }
            else if (msrStale < 1000) msrStale++;
            lastMsr = now;
        }

        // ---- GPU 温度（2 秒）----
        if (now - lastGpu >= 2000) {
            int gt = g_gpu.read();
            if (gt > 0) {
                if (g_shm.lock()) { g_shm.ptr()->gpuTemp = gt; g_shm.unlock(); }
                gpuStale = 0;
            } else if (gpuStale < 1000) gpuStale++;
            lastGpu = now;
        }

        // ---- 决策 ----
        bool useCore = (cpuCoreTemp > 0) && (msrStale < 2);
        int cpuT = useCore ? cpuCoreTemp : cpuEcTemp;
        bool cpuOk = (cpuT > 0) && (cpuStale < 5);
        int gpuT = g_shm.valid() ? g_shm.ptr()->gpuTemp : -1;
        bool gpuOk = (gpuT > 0) && (gpuStale < 5);

        int used = 0;
        if (cpuOk && gpuOk) used = (cpuT > gpuT) ? cpuT : gpuT;
        else if (cpuOk) used = cpuT;
        else if (gpuOk) used = gpuT;

        // 主板/供电区兜底：仅在它明显偏高（机箱内整体闷热）时抬升目标温度。
        // 该传感器响应以分钟计，只做安全兜底，不参与实时跟随。
        int boardT = g_shm.valid() ? g_shm.ptr()->boardTemp : -1;
        bool boardUsed = false;
        if (boardT > 0 && boardT >= kBoardTempFloor && boardT > used) {
            used = boardT;
            boardUsed = true;
        }
        if (g_shm.lock()) { g_shm.ptr()->boardUsed = boardUsed ? 1 : 0; g_shm.unlock(); }

        bool valid = (cpuOk || gpuOk) && used >= 15 && used <= 110;

        int cap = g_ctl.compute(valid ? (double)used : 0.0, valid);

        // ---- 写入 EC ----
        if (g_ec.isOpen() && g_cfg.mode != Mode::Paused) {
            bool need = (written < 0) || (cap != written);
            bool rateOk = (written < 0) || (now - lastWrite >= 1000);
            if (need && rateOk) {
                uint8_t val = (uint8_t)(cap == 0xFF ? 0xFF : cap);
                std::string e;
                bool ok1 = g_ec.writeVerify(ecr::CAP_CPU, val, &e);
                bool ok2 = g_ec.writeVerify(ecr::CAP_GPU, val, &e);
                if (ok1 && ok2) {
                    written = cap;
                    lastWrite = now;
                    writeFails = 0;
                } else {
                    writeFails++;
                    LogLine("服务: 写入失败(连续 %d) %s", writeFails, e.c_str());
                }
            }
        }

        // ---- 上报状态 ----
        if (g_shm.lock()) {
            SharedState* s = g_shm.ptr();
            s->svcRunning = 1;
            s->ecOk = g_ec.isOpen() ? 1 : 0;
            s->msrOk = g_msr.isOpen() ? 1 : 0;
            s->cpuTemp = cpuT;
            s->tempUsed = valid ? used : -1;
            s->targetCap = cap;
            s->capCpu = written;
            s->capGpu = written;
            s->writeFails = writeFails;
            s->hardActive = g_ctl.hardActive() ? 1 : 0;
            s->uptimeMs = now - start;
            s->mode = (g_cfg.mode == Mode::FullSpeed) ? 3 : 0;
            s->heartbeatMs = (int64_t)::GetTickCount64();
            // GPU 风扇被接管检测
            if (s->dutyG >= 0 && written >= 0 && written != 0xFF && s->dutyG > written + 20) s->fanTaken = 1;
            else s->fanTaken = 0;
            g_shm.unlock();
        }

        if (now - lastHb > 5000) {
            lastHb = now;
            LogLine("服务: CPU %d°C GPU %d°C 主板 %d°C%s 上限 %d 实际 %d/%d",
                    cpuT, gpuT, boardT, boardUsed ? "(参与)" : "",
                    written, g_shm.ptr() ? g_shm.ptr()->dutyC : -1,
                    g_shm.ptr() ? g_shm.ptr()->dutyG : -1);
        }

        ::Sleep((DWORD)(g_cfg.intervalMs > 0 ? g_cfg.intervalMs : 1000));
    }
}

// ------------------------------------------------------------------ 服务控制
static DWORD WINAPI HandlerEx(DWORD ctrl, DWORD, void*, void*) {
    if (ctrl == SERVICE_CONTROL_STOP || ctrl == SERVICE_CONTROL_SHUTDOWN) {
        SetStatus(SERVICE_STOP_PENDING, 0, 3000);
        g_running = false;
        if (g_stopEvent) ::SetEvent(g_stopEvent);
    }
    return NO_ERROR;
}

static void WINAPI ServiceMain(DWORD, LPWSTR*) {
    g_ssh = ::RegisterServiceCtrlHandlerExW(L"FanPilotSvc", HandlerEx, nullptr);
    if (!g_ssh) return;

    SetStatus(SERVICE_START_PENDING, 0, 5000);

    g_stopEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_running = true;

    LogInit(false);
    LogLine("=== FanPilotSvc 启动 ===");

    if (!g_shm.createServer()) {
        LogLine("服务: 共享内存创建失败，退出");
        SetStatus(SERVICE_STOPPED, 1);
        return;
    }

    // 读共用配置（%ProgramData%\FanPilot\config.json）；读不到才用默认
    {
        std::string cerr;
        if (!g_cfg.load(&cerr)) {
            LogLine("服务: 配置载入失败(%s)，使用默认曲线", cerr.c_str());
        } else {
            LogLine("服务: 已载入共用配置 %s（%d 个控制点）",
                    Config::path().c_str(), (int)g_cfg.curve.pts.size());
        }
    }
    for (int i = 0; i < 21 && i < (int)g_cfg.curve.pts.size(); i++) {
        g_cfg.curve.pts[i].t = (double)(i * 5);
    }
    if (g_shm.lock()) {
        SharedState* s = g_shm.ptr();
        for (int i = 0; i < 21; i++) s->curve[i] = g_cfg.curve.pts[i].p;
        s->mode = 0;
        s->minCap = g_cfg.minCap;
        s->maxTemp = g_cfg.maxTemp;
        s->panicTemp = g_cfg.panicTemp;
        s->cfgSeq = 1;
        g_shm.unlock();
    }

    // 硬件
    std::string err;
    if (g_ec.open(err)) LogLine("服务: EC 已连接");
    else LogLine("服务: EC 不可用 %s", err.c_str());

    std::string merr;
    if (g_msr.open(merr)) LogLine("服务: MSR 已连接 TjMax=%d", g_msr.tjMax());
    else LogLine("服务: MSR 不可用 %s", merr.c_str());

    g_gpu.init();

    SetStatus(SERVICE_RUNNING);

    ControlLoop();

    // 停止：恢复原厂
    LogLine("服务: 正在停止，恢复 0x2C/0x2D = 0xFF");
    if (g_ec.isOpen()) {
        g_ec.writeVerify(ecr::CAP_CPU, ecr::CAP_OFF, nullptr);
        g_ec.writeVerify(ecr::CAP_GPU, ecr::CAP_OFF, nullptr);
        g_ec.close();
    }
    g_msr.close();
    g_gpu.shutdown();

    if (g_shm.valid()) {
        if (g_shm.lock()) {
            g_shm.ptr()->svcRunning = 0;
            g_shm.unlock();
        }
        g_shm.close();
    }
    LogLine("=== FanPilotSvc 已停止 ===");
    SetStatus(SERVICE_STOPPED);
}

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
    SERVICE_TABLE_ENTRYW table[] = {
        {(LPWSTR)L"FanPilotSvc", (LPSERVICE_MAIN_FUNCTIONW)ServiceMain},
        {nullptr, nullptr}
    };
    if (!::StartServiceCtrlDispatcherW(table)) {
        // 不是由 SCM 启动（比如手动双击）→ 直接跑前台，便于调试
        LogInit(true);
        printf("FanPilotSvc 只能由服务控制管理器启动。\n");
        printf("安装：FanPilot.exe --install-service\n");
        printf("启动：sc start FanPilotSvc\n");
        return 1;
    }
    return 0;
}
