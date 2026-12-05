#pragma once
#include "common.h"
#include "ec/ec.h"
#include "sensors/sensors.h"
#include "shared.h"
#include "control/control.h"

#include <deque>
#include <string>

namespace fanpilot {

// 一次采样的快照，用于趋势图
struct Sample {
    int64_t ms = 0;
    int cpuT = -1;
    int gpuT = -1;
    int dutyC = -1;
    int dutyG = -1;
    int cap = -1;
};

struct AppState {
    Config     cfg;
    Controller ctl;
    Ec         ec;
    GpuTemp    gpu;
    Msr        msr;
    Shared     shm;
    bool       useService = false;   // 后台服务在跑时，GUI 只显示/改配置

    bool        ecOk = false;
    bool        dryRun = false;
    std::string ecErr;

    // 最新采样
    int  cpuEcTemp = -1;        // EC 0x58（主板 EC 侧温度）
    int  cpuCoreTemp = -1;      // MSR 内核温度（package / core max，更接近 MSI）
    bool msrOk = false;
    bool useCoreTemp = false;
    int  msrStale = 0;
    int  cpuTemp = -1;
    int  gpuTemp = -1;
    int  boardTemp = -1;        // EC 0x59 主板/供电区温度（慢速大热容）
    bool boardUsed = false;     // 本轮是否参与了控制
    int  tempUsed = -1;
    int  dutyC = -1;
    int  dutyG = -1;
    int  capNow = -1;          // 控制律给出的目标上限（255 = FF）
    int  writtenCap = -1;      // 真正写进 EC 的值
    int  targetCap = -1;       // 服务算出的目标值
    int  writeFails = 0;       // 连续写入失败次数
    bool hardActive = false;
    int  controlFailStreak = 0;

    // 采样容错：单次读失败不清零，保持上次值并累计 stale。
    // 连续 5 次（约 5 秒）失败才认为该路温度真的失效。
    int cpuStale = 0;
    int gpuStale = 0;
    bool cpuStaleBad = false;   // 超过阈值，UI 标灰
    bool gpuStaleBad = false;
    bool gpuTakenOver = false;  // 0x2F 明显高于写入上限 → GPU 风扇被别的程序接管

    // 趋势（60 个 1Hz 样本）
    std::deque<Sample> history;

    // UI 状态
    bool   wantExit = false;
    bool   wantHide = false;
    bool   wantElevate = false;   // 用户点了"以管理员重启"
    bool   showSettings = false;
    int    dragPoint = -1;
    bool   dragging = false;
    bool   curveDirty = false;

    // 曲线多选（固定 21 点，索引 = 温度 / 5）
    bool  curveSel[21] = {false};
    int   curveDragIdx = -1;      // 正在拖的点
    int   curveDragY0 = 0;        // 拖动起点处的鼠标对应值
    int   curveDragBase[21] = {0};// 拖动前的各点值
    bool  boxSel = false;         // 正在框选
    float boxX0 = 0, boxY0 = 0;
    float boxX1 = 0, boxY1 = 0;
    int    manualSlider = 45;
    std::string toast;
    int64_t    toastUntil = 0;

    // 统计
    int64_t startMs = 0;
    int     writeCount = 0;
    int     lastWriteMs = 0;
    int64_t lastControlMs = 0;
    HWND    hwnd = nullptr;

    void toastMsg(const std::string& s, int ms = 2500) {
        toast = s;
        toastUntil = NowMs() + ms;
    }
    bool toastActive() const { return NowMs() < toastUntil; }

    // 把当前曲线/模式推给后台服务
    void pushToService() {
        if (!useService || !shm.valid()) return;
        if (!shm.lock()) return;
        SharedState* s = shm.ptr();
        for (int i = 0; i < 21 && i < (int)cfg.curve.pts.size(); i++) s->curve[i] = cfg.curve.pts[i].p;
        s->mode = (cfg.mode == Mode::FullSpeed) ? 3 : 0;
        s->minCap = cfg.minCap;
        s->maxTemp = cfg.maxTemp;
        s->panicTemp = cfg.panicTemp;
        s->cfgSeq++;
        shm.unlock();
    }
};

} // namespace fanpilot
