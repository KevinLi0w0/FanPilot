#pragma once
#include "../common.h"

#include <cstdint>
#include <string>

namespace fanpilot {

// ------------------------------------------------------------------ EC 寄存器表
// 本表仅对 神舟 S8D6 / Hasee QNLXS（广达 EC）实测有效。
namespace ecr {
constexpr uint8_t CAP_CPU  = 0x2C;   // CPU 风扇占空比上限（0~100，0xFF=不限制）
constexpr uint8_t CAP_GPU  = 0x2D;   // GPU 风扇占空比上限
constexpr uint8_t DUTY_CPU = 0x2E;   // CPU 实际占空比（只读）
constexpr uint8_t DUTY_GPU = 0x2F;   // GPU 实际占空比（只读）
constexpr uint8_t TEMP_CPU = 0x58;   // CPU 温度（摄氏度）
constexpr uint8_t TEMP_2   = 0x59;   // 未知温度（45~58 缓慢变化）
constexpr uint8_t CAP_OFF  = 0xFF;   // “不限制”哨兵值
}

// ------------------------------------------------------------------ PawnIO + ACPI EC
//
// 设计原则（2026-12 重写，针对 ACPI 事件 13/15 的根治）：
//
//   1. 【让路优先】EC 的 0x66/0x62 是 BIOS(AML) 与用户态程序共享的端口，没有硬件
//      独占机制。事务开始前若发现 IBF=1（BIOS 正在发命令），立即放弃本轮，
//      绝不等候、绝不重试。抢总线正是 ACPI 事件 13「EC 未响应」与
//      事件 15「无请求时返回数据」的直接来源。
//
//   2. 【不消费他人数据】事务开始前只在 IBF=0（总线空闲）时清理残留 OBF；
//      事务中途绝不丢弃 OBF 响应，否则会把 BIOS 正在等的那笔数据吃掉，
//      导致后续寄存器错位写入。
//
//   3. 【严格时序】命令 0x80/0x81 → 等 IBF 清 → 地址 → 等 IBF 清
//      → 写数据 / 等 OBF 置位 → 读数据。
//
//   4. 【失败退避】连续失败 N 次进入冷却期，避免 EC 异常时持续轰炸加剧故障。
//
class Ec {
public:
    bool open(std::string& err);
    void close();
    bool isOpen() const { return h_ != INVALID_HANDLE_VALUE; }

    bool read(uint8_t reg, uint8_t& out, std::string* err = nullptr);
    // 单次读取，不做一致性校验（供 read() 内部使用，也供诊断工具单独调用）
    bool readOnce(uint8_t reg, uint8_t& out, std::string* err = nullptr);
    bool write(uint8_t reg, uint8_t val, std::string* err = nullptr);
    // 写 -> 等待稳定 -> 回读校验。若当前值已等于目标值则直接返回 true（不写）。
    bool writeVerify(uint8_t reg, uint8_t val, std::string* err = nullptr);

    int writeCount() const { return writes_; }
    int failCount() const { return fails_; }

    // 诊断用：因 BIOS 占用总线而主动让路的次数（正常行为，不计为故障）
    int  busySkipCount() const { return busySkips_; }
    int  consecutiveFails() const { return failStreak_; }
    bool inCooldown() const;

    // 连续读多个寄存器（用于快照/诊断）
    bool readMany(const uint8_t* regs, uint8_t* out, int n);

private:
    HANDLE  h_ = INVALID_HANDLE_VALUE;
    bool    useDll_ = false;
    int     writes_ = 0;
    int     fails_ = 0;
    int     busySkips_ = 0;
    int     failStreak_ = 0;
    int64_t cooldownUntil_ = 0;

    bool invoke(const char* fn, const uint64_t* in, int inCount, uint64_t* out, int outCount);
    bool pioRead(uint8_t port, uint8_t& v);
    bool pioWrite(uint8_t port, uint8_t v);

    // 时序原语
    bool statusRead(uint8_t& s);
    bool waitIbfClear(int budget);
    bool waitObfSet(int budget);
    bool drainStaleObf();
    // 1 = 空闲可用；0 = 总线忙需让路；-1 = 底层读失败
    int  probeBusIdle();

    void noteOk();
    void noteFail();
};

// ------------------------------------------------------------------ Intel MSR（CPU 核心温度）
// EC 0x58 是主板 EC 侧的温度，比 CPU 内核 DTS 低 5~15°C。用 IntelMSR 模块直接读
// IA32_PACKAGE_THERM_STATUS(0x1B1) 与 IA32_THERM_STATUS(0x19C) 拿到内核温度。
// 注意：MSR 与 EC 是两条完全独立的通路，MSR 访问不会干扰 BIOS 的 EC 事务。
class Msr {
public:
    bool open(std::string& err);
    void close();
    bool isOpen() const { return h_ != INVALID_HANDLE_VALUE; }

    int readPackageTemp();   // CPU 封装温度（°C），失败返回 -1
    int readCoreMaxTemp();   // 各逻辑核心最高温度（°C），失败返回 -1
    int tjMax() const { return tjMax_; }

    // 诊断用：读任意 MSR（只读，不写入）。给 msrdump 工具分析功耗限制状态。
    bool readAny(uint32_t msr, uint64_t& v) { return readMsr(msr, v); }
    // 写入 MSR。仅供 setpl 工具调整功耗限制使用，调用前务必确认 lock 位为 0。
    bool writeAny(uint32_t msr, uint64_t v);

private:
    bool readMsr(uint32_t msr, uint64_t& v);
    HANDLE h_ = INVALID_HANDLE_VALUE;
    int    tjMax_ = 100;
};

} // namespace fanpilot
