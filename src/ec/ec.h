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
class Ec {
public:
    bool open(std::string& err);
    void close();
    bool isOpen() const { return h_ != INVALID_HANDLE_VALUE; }

    bool read(uint8_t reg, uint8_t& out, std::string* err = nullptr);
    bool write(uint8_t reg, uint8_t val, std::string* err = nullptr);
    // 写 -> 等 150ms -> 回读校验；不符则重试一次
    bool writeVerify(uint8_t reg, uint8_t val, std::string* err = nullptr);

    int writeCount() const { return writes_; }
    int failCount() const { return fails_; }

    // 连续读多个寄存器（用于快照/诊断）
    bool readMany(const uint8_t* regs, uint8_t* out, int n);

private:
    HANDLE  h_ = INVALID_HANDLE_VALUE;
    bool    useDll_ = false;  // true = 走 PawnIOLib.dll / false = 裸 IOCTL
    int     obfState_ = -1;   // -1 未探测 / 1 走 OBF / 0 走 IBF-clear
    int     writes_ = 0;
    int     fails_ = 0;

    bool invoke(const char* fn, const uint64_t* in, int inCount, uint64_t* out, int outCount);
    bool pioRead(uint8_t port, uint8_t& v);
    bool pioWrite(uint8_t port, uint8_t v);
    bool waitIbfClear(int spins);
    bool waitReadReady(int spins);
    void settle();
};

// ------------------------------------------------------------------ Intel MSR（CPU 核心温度）
// EC 0x58 是主板 EC 侧的温度，比 CPU 内核 DTS 低 5~15°C。用 IntelMSR 模块直接读
// IA32_PACKAGE_THERM_STATUS(0x1B1) 与 IA32_THERM_STATUS(0x19C) 拿到内核温度。
class Msr {
public:
    bool open(std::string& err);
    void close();
    bool isOpen() const { return h_ != INVALID_HANDLE_VALUE; }

    int readPackageTemp();   // CPU 封装温度（°C），失败返回 -1
    int readCoreMaxTemp();   // 各逻辑核心最高温度（°C），失败返回 -1
    int tjMax() const { return tjMax_; }

private:
    bool readMsr(uint32_t msr, uint64_t& v);
    HANDLE h_ = INVALID_HANDLE_VALUE;
    int    tjMax_ = 100;
};

} // namespace fanpilot
