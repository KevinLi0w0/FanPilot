// svc.cpp — FanPilotSvc：以后台服务（SYSTEM）身份执行 EC 控制
// 服务开机自动启动，全程无 UAC；GUI 以普通权限运行，只通过共享内存显示/改配置。
#include "common.h"
#include "shared.h"
#include "ec/ec.h"
#include "sensors/sensors.h"
#include "sensors/gmwmi.h"
#include "control/control.h"

#include <cstdio>
#include <string>

// common.h 里定义了 WIN32_LEAN_AND_MEAN，windows.h 不会带出 winuser.h，
// 而 PBT_APMSUSPEND / PBT_APMRESUMEAUTOMATIC 这些电源事件常量在 winuser.h 里。
#include <winuser.h>

using namespace fanpilot;

static SERVICE_STATUS_HANDLE g_ssh = nullptr;
static SERVICE_STATUS        g_status;
static HANDLE                g_stopEvent = nullptr;

static Ec       g_ec;
static Msr      g_msr;
static GpuTemp  g_gpu;
static GmWmi    g_gmwmi;   // ACPI-WMI 通道：温度/转速走这里，不碰 EC 端口
static Shared   g_shm;
static Controller g_ctl;
static Config   g_cfg;

static volatile bool g_running = false;

// ------------------------------------------------------------------ 睡眠唤醒处理
// 2026-12-10 故障复盘：
//   S3 睡眠时 EC 会断电，唤醒后旧的 PawnIO 设备句柄已失效；而且唤醒瞬间
//   EC 与 GPU 都还在做各自的初始化，此时去访问会直接撞车。表现为系统日志
//   里 ACPI 事件 13/15 与 nvlddmkm 事件 13 交替爆发，进而 GPU 拿不到正确
//   的供电信息 → 花屏 / 黑屏 / TDR 连环。
//   旧版本的服务完全没有处理电源事件，唤醒后继续用失效句柄访问 EC，
//   是这条故障链上的关键一环。
//
// 现在的策略：
//   睡眠前 —— 把风扇上限写回 0xFF，交还给 EC，自身不再持有控制权；
//   唤醒后 —— 断开全部硬件连接，等 EC/GPU 初始化完成，再重新连接。
static volatile bool g_needReinit = false;   // 唤醒后需要重连硬件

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
    // 必须声明接受 POWEREVENT，否则 SCM 不会把 PBT_APMSUSPEND / PBT_APMRESUME*
    // 转发给 HandlerEx —— 这正是旧版本 sleep 后仍用失效句柄访问 EC 的原因。
    g_status.dwControlsAccepted = (state == SERVICE_START_PENDING)
        ? 0
        : (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_POWEREVENT);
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

// 睡眠唤醒后重新初始化硬件连接。
// 关键点：唤醒后不能立刻访问 EC，必须先等 EC 和 GPU 完成各自的唤醒初始化，
// 否则就是我们自己在制造 ACPI 13/15 事件。
static void ReinitAfterResume() {
    LogLine("服务: 检测到系统唤醒，开始重新初始化硬件");

    // 1) 先断开所有旧连接（旧句柄在 S3 之后指向失效设备）
    g_ec.close();
    g_msr.close();
    g_gpu.shutdown();

    // 2) 等待 EC / GPU 完成唤醒初始化。这一步不能省：
    //    唤醒后头几秒 EC 正在重载供电表，GPU 正在做链路训练，
    //    此时任何 EC 访问都会和他们撞车。
    for (int i = 0; i < 8 && g_running; i++) {
        ::Sleep(1000);
    }
    if (!g_running) return;
    LogLine("服务: 唤醒等待 8 秒结束，开始重连");

    // 3) 重连 EC（带重试）
    std::string e;
    bool ecOk = false;
    for (int retry = 1; retry <= 5 && g_running; retry++) {
        if (g_ec.open(e)) { ecOk = true; break; }
        LogLine("服务: 唤醒后 EC 重连失败（第 %d/5 次）: %s", retry, e.c_str());
        ::Sleep(2000);
    }
    if (ecOk) LogLine("服务: 唤醒后 EC 重连成功");
    else      LogLine("服务: 唤醒后 EC 重连失败，降级为仅用 MSR 温度");

    // 4) 重连 MSR（与 EC 无关的通路，但仍要重开句柄）
    std::string me;
    if (g_msr.open(me)) LogLine("服务: 唤醒后 MSR 重连成功 TjMax=%d", g_msr.tjMax());
    else                LogLine("服务: 唤醒后 MSR 重连失败: %s", me.c_str());

    // 5) 重连 NVML（GPU 唤醒后驱动可能还没就绪，失败属正常，下轮会再试）
    if (g_gpu.init()) LogLine("服务: 唤醒后 NVML 重连成功");
    else              LogLine("服务: 唤醒后 NVML 重连失败，稍后自动重试");

    // 5b) 重连 ACPI-WMI（唤醒后 BIOS 的 SMI 通道也要重新可用）
    {
        g_gmwmi.close();
        ::Sleep(1000);
        std::string we;
        if (g_gmwmi.open(we)) {
            GmWmi::HwInfo hi;
            if (g_gmwmi.readHwInfo(hi)) {
                LogLine("服务: 唤醒后 ACPI-WMI 重连成功 CPU=%d°C GPU=%d°C 风扇 %d/%d RPM",
                        hi.cpuTemp, hi.gpuTemp, hi.fan1Rpm, hi.fan2Rpm);
            } else {
                LogLine("服务: 唤醒后 ACPI-WMI 重连成功（首读暂失败）");
            }
            if (g_shm.lock()) { g_shm.ptr()->wmiOk = 1; g_shm.unlock(); }
        } else {
            LogLine("服务: 唤醒后 ACPI-WMI 重连失败: %s", we.c_str());
            if (g_shm.lock()) { g_shm.ptr()->wmiOk = 0; g_shm.unlock(); }
        }
    }

    // 6) 重置控制状态：丢掉旧的目标值，下一轮重新按曲线算
    g_ctl.reset();

    LogLine("服务: 唤醒后重新初始化完成");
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

        // ---- 睡眠唤醒后重新初始化（必须先于任何 EC 访问）----
        if (g_needReinit) {
            g_needReinit = false;
            ReinitAfterResume();

            // 清掉所有过期状态，下一轮从头开始
            written = -1;
            writeFails = 0;
            lastWrite = 0;
            cpuEcTemp = cpuCoreTemp = -1;
            cpuStale = msrStale = gpuStale = 0;
            lastEc = lastMsr = lastGpu = lastDuty = 0;
            lastCfgSeq = -1;
            if (!g_running) break;
            continue;
        }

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

        // ---- 硬件采样 ----
        //
        // 2026-12-10 方案调整（关键）：
        //   原来所有温度都走 EC 端口 I/O（0x58 / 0x2E / 0x2F），每 2 秒要和
        //   BIOS 抢两次总线。实测结果是 33% 的读取失败、值错位（读 0x2C 拿到
        //   0x29 的 0x90），并触发 ACPI 事件 13/15。
        //
        //   现在改为：温度/RPM 全部走 ACPI-WMI（GmWmi::readHwInfo，一次拿到
        //   CPU 温度 + GPU 温度 + 双风扇 RPM），由 BIOS 代为执行，不碰端口。
        //   EC 端口只保留「写风扇上限」这一件必须做的事。
        //   端口访问频率因此从「每 2 秒 2~3 次」降到「只在需要调速时写」。
        uint8_t v = 0;
        int wmiCpuT = -1, wmiGpuT = -1, wmiFan1 = -1, wmiFan2 = -1;

        if (g_gmwmi.isOpen() && now - lastEc >= 2000) {
            lastEc = now;
            GmWmi::HwInfo hi;
            if (g_gmwmi.readHwInfo(hi)) {
                if (hi.cpuTemp > 0 && hi.cpuTemp < 120) { wmiCpuT = hi.cpuTemp; cpuEcTemp = hi.cpuTemp; cpuStale = 0; }
                if (hi.gpuTemp > 0 && hi.gpuTemp < 120) { wmiGpuT = hi.gpuTemp; gpuStale = 0; }
                wmiFan1 = hi.fan1Rpm;
                wmiFan2 = hi.fan2Rpm;
                if (g_shm.lock()) {
                    if (wmiGpuT > 0) g_shm.ptr()->gpuTemp = wmiGpuT;
                    if (wmiFan1 > 0) g_shm.ptr()->fan1Rpm = wmiFan1;
                    if (wmiFan2 > 0) g_shm.ptr()->fan2Rpm = wmiFan2;
                    g_shm.unlock();
                }
                if (msrStale < 1000) { /* 保持 */ }
            } else {
                // WMI 也失败时，才退回用 EC 读一次（不再是常态路径）
                if (g_ec.isOpen() && g_ec.read(ecr::TEMP_CPU, v)) { cpuEcTemp = v; cpuStale = 0; }
                else if (cpuStale < 1000) cpuStale++;
            }
        }

        // ---- EC 占空比（8 秒一次，仅用于界面显示；读失败不影响控制）----
        if (g_ec.isOpen() && now - lastDuty >= 8000) {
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

        // ---- MSR 内核温度（2 秒，独立通路，不干扰 EC）----
        if (g_msr.isOpen() && now - lastMsr >= 2000) {
            int pk = g_msr.readPackageTemp();
            int cm = g_msr.readCoreMaxTemp();
            int best = (pk > cm) ? pk : cm;
            if (best > 0) { cpuCoreTemp = best; msrStale = 0; }
            else if (msrStale < 1000) msrStale++;
            lastMsr = now;
        }

        // ---- GPU 温度兜底（WMI 没拿到时才用 NVML，2 秒）----
        if (wmiGpuT <= 0 && now - lastGpu >= 2000) {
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
        // 2026-12-10 加固：写入次数越少，遇到「地址错位」的机会就越小。
        // 本机 EC 在总线争用下会把写 0x2C 的事务落到别的地址上（实测 0x29），
        // 所以这里加两道节流：
        //   ① 死区：新目标与当前值相差 ≤ kDeadband 时不写（风扇本来也不会有感）
        //   ② 更长的写入最小间隔，避免温度抖动导致连续写
        static const int     kDeadband     = 3;      // 百分比死区
        static const int64_t kWriteMinGap  = 3000;   // 两次写入最小间隔 3 秒
        if (g_ec.isOpen() && g_cfg.mode != Mode::Paused) {
            int diff = (written < 0) ? 999 : (cap == 0xFF ? 999 : (cap > written ? cap - written : written - cap));
            bool need = (written < 0) || (diff > kDeadband) || (cap == 0xFF && written != 0xFF);
            bool rateOk = (written < 0) || (now - lastWrite >= kWriteMinGap);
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
static DWORD WINAPI HandlerEx(DWORD ctrl, DWORD evtType, void*, void*) {
    if (ctrl == SERVICE_CONTROL_STOP || ctrl == SERVICE_CONTROL_SHUTDOWN) {
        SetStatus(SERVICE_STOP_PENDING, 0, 3000);
        g_running = false;
        if (g_stopEvent) ::SetEvent(g_stopEvent);
        return NO_ERROR;
    }

    // 电源事件：S3 睡眠 / 唤醒
    if (ctrl == SERVICE_CONTROL_POWEREVENT) {
        switch (evtType) {
            case PBT_APMSUSPEND:
                // 睡眠前把风扇交还给 EC —— 睡眠期间我们不控制，也不该控制。
                // 这一步同时保证 EC 在断电前处于"不限制"的安全状态。
                LogLine("服务: 系统即将睡眠，风扇上限交还 EC (0xFF)");
                if (g_ec.isOpen()) {
                    g_ec.write(ecr::CAP_CPU, ecr::CAP_OFF, nullptr);
                    g_ec.write(ecr::CAP_GPU, ecr::CAP_OFF, nullptr);
                    g_ec.close();       // 主动释放句柄，避免唤醒后用失效句柄
                }
                g_needReinit = true;
                break;

            case PBT_APMRESUMESUSPEND:
            case PBT_APMRESUMEAUTOMATIC:
            case PBT_APMRESUMECRITICAL:
                LogLine("服务: 检测到唤醒事件，准备重连硬件");
                g_needReinit = true;
                break;
        }
        return NO_ERROR;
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

    // ACPI-WMI：温度/转速首选通道（由 BIOS 代为执行，不与它抢端口）
    {
        std::string werr;
        if (g_gmwmi.open(werr)) {
            GmWmi::HwInfo hi;
            if (g_gmwmi.readHwInfo(hi)) {
                LogLine("服务: ACPI-WMI 已连接  协议=0x%X  SKU=0x%X  CPU=%d°C GPU=%d°C 风扇 %d/%d RPM",
                        hi.protocol, hi.sku, hi.cpuTemp, hi.gpuTemp, hi.fan1Rpm, hi.fan2Rpm);
            } else {
                LogLine("服务: ACPI-WMI 已连接（首次读硬件信息失败，稍后重试）");
            }
            if (g_shm.lock()) { g_shm.ptr()->wmiOk = 1; g_shm.unlock(); }
        } else {
            LogLine("服务: ACPI-WMI 不可用（%s），温度将回退到 EC 端口读取", werr.c_str());
        }
    }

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
    g_gmwmi.close();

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
