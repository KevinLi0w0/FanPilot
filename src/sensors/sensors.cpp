#include "sensors.h"

#include <cstdio>
#include <cstring>

namespace fanpilot {

// NVML 常量
static const int NVML_SUCCESS = 0;
static const int NVML_TEMPERATURE_GPU = 0;

static const wchar_t* kNvidiaSmi = L"C:\\Windows\\System32\\nvidia-smi.exe";

bool GpuTemp::tryLoadNvml() {
    src_ = "none";

    const wchar_t* candidates[] = {
        L"nvml.dll",
        L"nvml64.dll",
        L"C:\\Program Files\\NVIDIA Corporation\\NVSMI\\nvml.dll",
    };
    for (const wchar_t* c : candidates) {
        mod_ = ::LoadLibraryW(c);
        if (mod_) break;
    }
    if (!mod_) { LogLine("GPU: 未能加载 nvml.dll"); return false; }

    pInit_      = (nvmlReturn_t(*)())::GetProcAddress(mod_, "nvmlInit_v2");
    pShutdown_  = (nvmlReturn_t(*)())::GetProcAddress(mod_, "nvmlShutdown");
    pGetHandle_ = (nvmlReturn_t(*)(unsigned int, nvmlDevice_t*))::GetProcAddress(mod_, "nvmlDeviceGetHandleByIndex_v2");
    pGetTemp_   = (nvmlReturn_t(*)(nvmlDevice_t, int, unsigned int*))::GetProcAddress(mod_, "nvmlDeviceGetTemperature");
    if (!pInit_ || !pGetHandle_ || !pGetTemp_) {
        LogLine("GPU: nvml.dll 缺少所需导出函数");
        ::FreeLibrary(mod_);
        mod_ = nullptr;
        return false;
    }
    if (pInit_() != NVML_SUCCESS) {
        LogLine("GPU: nvmlInit 失败");
        ::FreeLibrary(mod_);
        mod_ = nullptr;
        return false;
    }
    if (pGetHandle_(0, &dev_) != NVML_SUCCESS || !dev_) {
        LogLine("GPU: nvmlDeviceGetHandleByIndex 失败");
        if (pShutdown_) pShutdown_();
        ::FreeLibrary(mod_);
        mod_ = nullptr;
        return false;
    }
    src_ = "NVML";
    LogLine("GPU: NVML 初始化成功");
    return true;
}

// 用 CreateProcess + 匿名管道读 nvidia-smi 输出。
// 绝对不能再用 _popen：它内部走 cmd.exe /c，即使父进程是 GUI 子系统，
// 也会闪出一个控制台窗口（用户看到的就是"蓝色的 PowerShell/命令行窗口"）。
int GpuTemp::readFromSmi() {
    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE rd = nullptr, wr = nullptr;
    if (!::CreatePipe(&rd, &wr, &sa, 0)) return -1;
    ::SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = nullptr;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));

    wchar_t cmd[512];
    wcsncpy_s(cmd, kNvidiaSmi, _TRUNCATE);
    wcscat_s(cmd, L" --query-gpu=temperature.gpu --format=csv,noheader,nounits");

    BOOL ok = ::CreateProcessW(nullptr, cmd, nullptr, nullptr, TRUE,
                               CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    ::CloseHandle(wr);
    if (!ok) {
        ::CloseHandle(rd);
        return -1;
    }

    char buf[64];
    memset(buf, 0, sizeof(buf));
    DWORD got = 0;
    ::ReadFile(rd, buf, sizeof(buf) - 1, &got, nullptr);
    ::WaitForSingleObject(pi.hProcess, 3000);
    ::CloseHandle(pi.hProcess);
    ::CloseHandle(pi.hThread);
    ::CloseHandle(rd);

    int t = -1;
    if (sscanf(buf, "%d", &t) == 1 && t > 0 && t < 130) {
        src_ = "nvidia-smi";
        return t;
    }
    return -1;
}

bool GpuTemp::init() {
    if (tryLoadNvml()) return true;
    int t = readFromSmi();
    if (t > 0) {
        LogLine("GPU: 回退到 nvidia-smi（读到 %d C）", t);
        return true;
    }
    LogLine("GPU: 无可用温度源");
    return false;
}

void GpuTemp::shutdown() {
    if (mod_) {
        if (pShutdown_) pShutdown_();
        ::FreeLibrary(mod_);
        mod_ = nullptr;
    }
    dev_ = nullptr;
}

int GpuTemp::read() {
    if (mod_ && dev_) {
        unsigned int v = 0;
        if (pGetTemp_(dev_, NVML_TEMPERATURE_GPU, &v) == NVML_SUCCESS) {
            failStreak_ = 0;
            return (int)v;
        }
        // 单次失败只累计，不轻易放弃 NVML（放弃后要走子进程，代价高）
        if (++failStreak_ > 20) {
            LogLine("GPU: NVML 连续失败 %d 次，暂时切到 nvidia-smi", failStreak_);
            shutdown();
        }
        return -1;
    }

    // NVML 不可用：最多 30 秒尝试一次 nvidia-smi，其余时间沿用上次值。
    // 这样即使驱动暂时异常，也不会每 2 秒 fork 一个进程。
    const int64_t now = NowMs();
    if (now - lastSmiMs_ < 30000) return smiTemp_;
    lastSmiMs_ = now;

    int t = readFromSmi();
    if (t > 0) {
        smiTemp_ = t;
        // 每 30 秒也顺便再试一次 NVML
        static int reloads = 0;
        if (++reloads % 2 == 1) tryLoadNvml();
    }
    return smiTemp_;
}

} // namespace fanpilot