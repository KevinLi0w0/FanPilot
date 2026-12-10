#pragma once
#include "common.h"

namespace fanpilot {

// 服务与 GUI 之间的共享状态。
// 服务（SYSTEM）负责读写 EC 并执行控制律；GUI（普通权限）只读状态、写配置。
#pragma pack(push, 4)
struct SharedState {
    // ---------------- 状态（服务写，GUI 读）----------------
    int  svcRunning = 0;
    int  ecOk = 0;
    int  msrOk = 0;
    int  cpuTemp = -1;      // 内核温度（MSR），失败回退 EC
    int  gpuTemp = -1;
    int  boardTemp = -1;    // EC 0x59：主板/供电区温度（慢速大热容传感器）
    int  boardUsed = 0;     // 1 = 本轮 boardTemp 参与了控制（超过阈值）
    int  tempUsed = -1;
    int  dutyC = -1;
    int  dutyG = -1;
    int  fan1Rpm = -1;      // 风扇1 转速（ACPI-WMI 0x200 的 a4）
    int  fan2Rpm = -1;      // 风扇2 转速（ACPI-WMI 0x200 的 a5）
    int  wmiOk = 0;         // 1 = ACPI-WMI 通道可用（温度走它，不再碰 EC 端口）
    int  targetCap = -1;    // 控制律算出的目标值
    int  capCpu = -1;       // 实际写进 0x2C（255 = FF）
    int  capGpu = -1;
    int  hardActive = 0;
    int  failStreak = 0;
    int  writeFails = 0;    // 连续写入失败次数
    int  mode = 0;          // 0 曲线 / 3 原厂
    int  fanTaken = 0;      // GPU 风扇被别的程序接管
    int64_t heartbeatMs = 0;   // 服务心跳（GetTickCount64）
    int64_t uptimeMs = 0;

    // ---------------- 配置（GUI 写，服务读）----------------
    int  curve[21] = {0};      // 每 5°C 一个，索引 = 温度/5
    int  minCap = 15;
    int  maxTemp = 78;
    int  panicTemp = 85;
    int64_t cfgSeq = 0;        // GUI 每次改配置 +1，服务据此重新套用
};
#pragma pack(pop)

class Shared {
public:
    // 服务：创建（带宽松 DACL，允许当前登录用户读写）
    bool createServer();
    // GUI：打开已存在的映射
    bool openClient();
    void close();
    bool valid() const { return p_ != nullptr; }

    SharedState* ptr() { return p_; }

    // 互斥访问
    bool lock(int timeoutMs = 200);
    void unlock();

    // 便捷读（加锁拷贝）
    bool snapshot(SharedState& out);

private:
    HANDLE map_ = nullptr;
    HANDLE mtx_ = nullptr;
    SharedState* p_ = nullptr;
};

} // namespace fanpilot
