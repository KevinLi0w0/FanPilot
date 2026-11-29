#pragma once
#include "../common.h"

#include <cstdint>
#include <string>

namespace fanpilot {

// GPU 温度来源：优先 NVML（nvml.dll），失败退 nvidia-smi 子进程
class GpuTemp {
public:
    bool init();
    void shutdown();
    // 返回 -1 表示本轮读取失败
    int read();
    const char* source() const { return src_; }

private:
    typedef int nvmlReturn_t;
    typedef void* nvmlDevice_t;

    HMODULE mod_ = nullptr;
    void*   dev_ = nullptr;
    const char* src_ = "none";
    int     failStreak_ = 0;
    int     smiTemp_ = -1;
    int64_t lastSmiMs_ = 0;

    nvmlReturn_t (*pInit_)() = nullptr;
    nvmlReturn_t (*pShutdown_)() = nullptr;
    nvmlReturn_t (*pGetHandle_)(unsigned int, nvmlDevice_t*) = nullptr;
    nvmlReturn_t (*pGetTemp_)(nvmlDevice_t, int, unsigned int*) = nullptr;

    int readFromSmi();
    bool tryLoadNvml();
};

} // namespace fanpilot
