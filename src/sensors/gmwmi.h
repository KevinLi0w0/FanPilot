#pragma once
#include "../common.h"

#include <cstdint>
#include <string>
#include <vector>

namespace fanpilot {

// ------------------------------------------------------------------ ACPI-WMI 传感器通道
//
// 背景（2026-12-10，参考 QDeck 逆向 ControlCenterDaemon.exe 的成果）：
//
//   本机 EC 的 0x62/0x66 端口是 BIOS(AML) 与用户态共享的，没有硬件独占机制。
//   直接打端口必然与 BIOS 争用，实测表现是：
//     · ACPI 事件 13「EC 未响应」/ 15「无请求时返回数据」反复出现
//     · 读回的数据会错位（读 0x2C 拿到 0x29 的值）
//     · 约 33% 的读取直接失败
//
//   而 BIOS 自己暴露了一条 ACPI-WMI 通道，让操作系统通过 SMI 请求它去执行
//   硬件事务——由 BIOS 序列化，不会与它自己争用：
//
//     root\WMI : RW_GMWMI        实例 ACPI\PNP0C14\0x1_0
//     属性     : BufferBytes（32 字节）
//     发送     : 设置 BufferBytes 后调用 Put()  —— 触发一次 SMI
//     读取     : 再查同一个实例的 BufferBytes
//
//   所以：**读取温度/RPM 一律走 WMI，只有写风扇上限才碰端口。**
//   这样端口访问频率能降 80~90%，从根本上消除争用。
//
// 32 字节结构（小端，不需要字节序翻转）：
//   +0  uint16 a0   set_get: 0xFA00(64000)=读  0xFB00(64256)=写
//   +2  uint16 a1   code
//   +4  uint32 a2
//   +8  uint32 a3
//   +12 uint32 a4
//   +16 uint32 a5
//   +20 uint32 a6
//   +24 uint32 rev0
//   +28 uint32 rev1
//
// 命令码（本机实测有效）：
//   512 (0x200)  a2=CPU温度  a3=GPU温度  a4/a5=风扇RPM
//   513 (0x201)  a0>=262 支持新协议；a2=SKU
//   519 (0x207)  系统温度（本机返回 0，不支持）
//   768 (0x300)  性能模式 a2: 0=高性能 1=游戏 2=办公
class GmWmi {
public:
    bool open(std::string& err);
    void close();
    bool isOpen() const { return ok_; }

    // 一次调用拿全部硬件信息。成功返回 true。
    struct HwInfo {
        int cpuTemp  = -1;   // °C
        int gpuTemp  = -1;   // °C
        int fan1Rpm  = -1;   // 风扇1（通常是 CPU 侧）
        int fan2Rpm  = -1;   // 风扇2（通常是 GPU 侧）
        int sysTemp  = -1;   // 系统温度（本机可能为 0）
        int powerMode = -1;  // 0=高性能 1=游戏 2=办公
        int sku      = -1;
        int protocol = -1;   // a0，>=262 表示支持新协议
    };
    bool readHwInfo(HwInfo& out);

    // 单独读性能模式（0/1/2），失败返回 -1
    int readPowerMode();

    // ---- 原始访问，供诊断工具使用 ----
    // 返回 32 字节回读缓冲区
    bool transact(uint16_t code,
                  uint32_t a2 = 0, uint32_t a3 = 0, uint32_t a4 = 0,
                  uint32_t a5 = 0, uint32_t a6 = 0,
                  bool write = false,
                  std::vector<uint8_t>* out = nullptr);

    int  failCount() const { return fails_; }
    int  okCount() const { return oks_; }

private:
    bool ok_ = false;
    int  fails_ = 0;
    int  oks_ = 0;
    bool comInited_ = false;
};

} // namespace fanpilot
