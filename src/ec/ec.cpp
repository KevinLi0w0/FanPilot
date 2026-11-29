#include "ec.h"
#include "ec_module_blob.h"
#include "msr_module_blob.h"

#include "../common.h"

#include <cstdio>
#include <cstring>
#include <thread>

namespace fanpilot {

// ------------------------------------------------------------------ PawnIOLib 动态加载
// PawnIO 官方 SDK（C:\Program Files\PawnIO\PawnIOLib.dll）提供正确的设备打开方式。
// 直接拼 \\.\GLOBALROOT\Device\PawnIO 发裸 IOCTL 在 2.2.0 上会被拒绝，
// 所以优先走官方 DLL，失败才回退到裸 IOCTL。
typedef long HRESULT_T;
typedef HRESULT_T(__stdcall* PFN_open)(HANDLE*);
typedef HRESULT_T(__stdcall* PFN_load)(HANDLE, const unsigned char*, size_t);
typedef HRESULT_T(__stdcall* PFN_execute)(HANDLE, const char*, const uint64_t*, size_t,
                                          uint64_t*, size_t, size_t*);
typedef HRESULT_T(__stdcall* PFN_close)(HANDLE);

struct PawnIOLib {
    HMODULE     mod = nullptr;
    PFN_open    open = nullptr;
    PFN_load    load = nullptr;
    PFN_execute execute = nullptr;
    PFN_close   close = nullptr;

    bool ensureLoaded() {
        if (mod) return true;
        const wchar_t* paths[] = {
            L"PawnIOLib.dll",
            L"C:\\Program Files\\PawnIO\\PawnIOLib.dll",
            L"C:\\Program Files (x86)\\PawnIO\\PawnIOLib.dll",
        };
        for (const wchar_t* p : paths) {
            mod = ::LoadLibraryW(p);
            if (mod) { LogLine("EC: 加载 %ls", p); break; }
        }
        if (!mod) { LogLine("EC: 找不到 PawnIOLib.dll"); return false; }

        open    = (PFN_open)::GetProcAddress(mod, "pawnio_open");
        load    = (PFN_load)::GetProcAddress(mod, "pawnio_load");
        execute = (PFN_execute)::GetProcAddress(mod, "pawnio_execute");
        close   = (PFN_close)::GetProcAddress(mod, "pawnio_close");
        if (!open || !load || !execute || !close) {
            LogLine("EC: PawnIOLib.dll 缺少导出函数");
            ::FreeLibrary(mod);
            mod = nullptr;
            return false;
        }
        return true;
    }
};

static PawnIOLib g_pio;

// ------------------------------------------------------------------ 裸 IOCTL 回退
static const uint32_t kDevType   = 41394u << 16;
static const uint32_t kIoctlLoad = kDevType | (0x821u << 2);
static const uint32_t kIoctlExec = kDevType | (0x841u << 2);
static const int      kFnNameLen = 32;

static const uint8_t  EC_CMD_PORT  = 0x66;
static const uint8_t  EC_DATA_PORT = 0x62;
static const uint8_t  EC_CMD_READ  = 0x80;
static const uint8_t  EC_CMD_WRITE = 0x81;
static const uint8_t  EC_OBF       = 0x01;
static const uint8_t  EC_IBF       = 0x02;

static const char* ExplainWin32(DWORD e) {
    switch (e) {
        case 2:   return "，设备不存在（PawnIO 服务未运行？）";
        case 3:   return "，路径不存在";
        case 5:   return "，拒绝访问（需要管理员权限）";
        case 32:  return "，设备被其他进程占用";
        case 87:  return "，参数错误";
        default:  return "";
    }
}

void Ec::settle() { std::this_thread::yield(); }

bool Ec::open(std::string& err) {
    if (isOpen()) return true;

    const bool admin = IsAdmin();
    LogLine("EC: 连接 PawnIO（管理员=%d）", admin ? 1 : 0);

    {
        SC_HANDLE scm = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
        if (scm) {
            SC_HANDLE svc = ::OpenServiceW(scm, L"PawnIO", SERVICE_START | SERVICE_QUERY_STATUS);
            if (svc) {
                SERVICE_STATUS st;
                if (::QueryServiceStatus(svc, &st) && st.dwCurrentState != SERVICE_RUNNING) {
                    if (::StartServiceW(svc, 0, nullptr)) LogLine("EC: 已启动 PawnIO 服务");
                    else LogLine("EC: 启动 PawnIO 服务失败 (%lu)", (unsigned long)::GetLastError());
                }
                ::CloseServiceHandle(svc);
            }
            ::CloseServiceHandle(scm);
        }
    }

    if (g_pio.ensureLoaded()) {
        HANDLE h = nullptr;
        HRESULT_T hr = g_pio.open(&h);
        if (SUCCEEDED(hr) && h) {
            HRESULT_T hr2 = g_pio.load(h, kEcModule, (size_t)kEcModuleLen);
            if (SUCCEEDED(hr2)) {
                h_ = h;
                useDll_ = true;
                LogLine("EC: PawnIOLib 已连接，模块 %u 字节已加载", kEcModuleLen);
                return true;
            }
            LogLine("EC: pawnio_load 失败 hr=0x%08lX", (unsigned long)hr2);
            g_pio.close(h);
        } else {
            LogLine("EC: pawnio_open 失败 hr=0x%08lX", (unsigned long)hr);
        }
    }

    const wchar_t* devPaths[] = {
        L"\\\\.\\PawnIO",
        L"\\\\?\\GLOBALROOT\\Device\\PawnIO",
    };
    DWORD lastErr = 0;
    for (const wchar_t* p : devPaths) {
        HANDLE h = ::CreateFileW(p, GENERIC_READ | GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            lastErr = ::GetLastError();
            LogLine("EC: CreateFile %ls 失败 (%lu)", p, (unsigned long)lastErr);
            continue;
        }
        DWORD ret = 0;
        if (!::DeviceIoControl(h, kIoctlLoad, (LPVOID)kEcModule, (DWORD)kEcModuleLen,
                               nullptr, 0, &ret, nullptr)) {
            lastErr = ::GetLastError();
            LogLine("EC: IOCTL_LOAD_BINARY 失败 (%lu)", (unsigned long)lastErr);
            ::CloseHandle(h);
            continue;
        }
        h_ = h;
        useDll_ = false;
        LogLine("EC: 裸 IOCTL 通道已连接");
        return true;
    }

    char b[512];
    snprintf(b, sizeof(b), "打开 PawnIO 失败（Win32 %lu%s）%s",
             (unsigned long)lastErr, ExplainWin32(lastErr),
             admin ? "。已是管理员：检查 PawnIO 服务，或关闭 RWEverything 等占用工具"
                   : "。当前不是管理员，请点『以管理员重启』");
    err = b;
    LogLine("EC: %s", b);
    return false;
}

void Ec::close() {
    if (h_ == INVALID_HANDLE_VALUE) return;
    if (useDll_ && g_pio.mod && g_pio.close) g_pio.close(h_);
    else ::CloseHandle(h_);
    h_ = INVALID_HANDLE_VALUE;
    useDll_ = false;
    LogLine("EC: 已断开");
}

bool Ec::invoke(const char* fn, const uint64_t* in, int inCount, uint64_t* out, int outCount) {
    if (h_ == INVALID_HANDLE_VALUE) return false;
    if (inCount < 0) inCount = 0;
    if (inCount > 8) inCount = 8;
    int caps = (outCount > 0 ? outCount : 1);
    if (caps > 8) caps = 8;

    if (useDll_) {
        uint64_t obuf[8] = {0};
        size_t ret = 0;
        HRESULT_T hr = g_pio.execute(h_, fn, in, (size_t)inCount, obuf, (size_t)caps, &ret);
        if (FAILED(hr)) return false;
        if (out && outCount > 0) {
            int n = (int)ret;
            for (int i = 0; i < outCount && i < n && i < 8; i++) out[i] = obuf[i];
        }
        return true;
    }

    uint8_t ibuf[kFnNameLen + 8 * 8] = {0};
    size_t fnLen = strlen(fn);
    if (fnLen > (size_t)kFnNameLen - 1) fnLen = (size_t)kFnNameLen - 1;
    memcpy(ibuf, fn, fnLen);
    if (inCount > 0 && in) memcpy(ibuf + kFnNameLen, in, sizeof(uint64_t) * (size_t)inCount);

    uint8_t obuf[8 * 8] = {0};
    DWORD ret = 0;
    int reqOut = caps * 8;
    if (!::DeviceIoControl(h_, kIoctlExec, ibuf, (DWORD)(kFnNameLen + 8 * inCount),
                           obuf, (DWORD)reqOut, &ret, nullptr)) {
        return false;
    }
    if (out && outCount > 0) {
        int n = (int)(ret / 8);
        for (int i = 0; i < outCount && i < n && i < 8; i++) {
            uint64_t v = 0;
            memcpy(&v, obuf + i * 8, 8);
            out[i] = v;
        }
    }
    return true;
}

bool Ec::pioRead(uint8_t port, uint8_t& v) {
    uint64_t in[1] = { (uint64_t)port };
    uint64_t out[1] = { 0 };
    if (!invoke("ioctl_pio_read", in, 1, out, 1)) return false;
    v = (uint8_t)(out[0] & 0xFF);
    return true;
}

bool Ec::pioWrite(uint8_t port, uint8_t v) {
    uint64_t in[2] = { (uint64_t)port, (uint64_t)v };
    return invoke("ioctl_pio_write", in, 2, nullptr, 0);
}

bool Ec::waitIbfClear(int spins) {
    for (int i = 0; i < spins; i++) {
        uint8_t s = 0;
        if (!pioRead(EC_CMD_PORT, s)) return false;
        if (!(s & EC_IBF)) return true;
        settle();
    }
    return false;
}

bool Ec::waitReadReady(int spins) {
    if (obfState_ != 0) {
        for (int i = 0; i < 5; i++) {
            uint8_t s = 0;
            if (!pioRead(EC_CMD_PORT, s)) return false;
            if (s & EC_OBF) { obfState_ = 1; return true; }
            settle();
        }
        obfState_ = 0;
    }
    for (int i = 0; i < spins; i++) {
        uint8_t s = 0;
        if (!pioRead(EC_CMD_PORT, s)) return false;
        if (!(s & EC_IBF)) return true;
        settle();
    }
    return false;
}

bool Ec::read(uint8_t reg, uint8_t& out, std::string* err) {
    if (!isOpen()) { if (err) *err = "EC 未连接"; return false; }

    // EC 是共享总线：ThrottleStop / RWEverything / AIDA64 会周期性抢总线，
    // 单次失败很常见。这里做退避重试而不是立即放弃。
    for (int attempt = 0; attempt < 8; attempt++) {
        if (attempt > 0) ::Sleep(3 + attempt * 4);
        uint8_t s0 = 0;
        if (!pioRead(EC_CMD_PORT, s0)) { fails_++; if (err) *err = "读 0x66 失败"; return false; }

        if (s0 & EC_OBF) {
            uint8_t dummy = 0;
            pioRead(EC_DATA_PORT, dummy);
            settle();
            if (!pioRead(EC_CMD_PORT, s0)) { fails_++; return false; }
        }
        if (s0 & EC_IBF) { settle(); continue; }

        if (!pioWrite(EC_CMD_PORT, EC_CMD_READ)) { settle(); continue; }

        uint8_t s1 = 0;
        if (!pioRead(EC_CMD_PORT, s1)) { settle(); continue; }
        if (s1 & EC_IBF) { settle(); continue; }

        if (!pioWrite(EC_DATA_PORT, reg)) { settle(); continue; }

        if (waitReadReady(2000)) {
            if (pioRead(EC_DATA_PORT, out)) return true;
        }
        settle();
        ::Sleep(2);
    }
    fails_++;
    if (err) *err = "EC 读超时";
    return false;
}

bool Ec::write(uint8_t reg, uint8_t val, std::string* err) {
    if (!isOpen()) { if (err) *err = "EC 未连接"; return false; }

    for (int attempt = 0; attempt < 8; attempt++) {
        if (attempt > 0) ::Sleep(3 + attempt * 4);
        if (!waitIbfClear(2000)) continue;
        if (!pioWrite(EC_CMD_PORT, EC_CMD_WRITE)) continue;
        if (!waitIbfClear(2000)) continue;
        if (!pioWrite(EC_DATA_PORT, reg)) continue;
        if (!waitIbfClear(2000)) continue;
        if (!pioWrite(EC_DATA_PORT, val)) continue;
        writes_++;
        return true;
    }
    fails_++;
    if (err) *err = "EC 写超时";
    return false;
}

bool Ec::writeVerify(uint8_t reg, uint8_t val, std::string* err) {
    std::string e;
    if (!write(reg, val, &e)) { if (err) *err = e; return false; }
    ::Sleep(150);

    uint8_t rb = 0;
    if (!read(reg, rb, &e)) { if (err) *err = e; return false; }
    if (rb == val) return true;

    LogLine("EC: 回读不符 reg=0x%02X 写=0x%02X 读=0x%02X，重试一次", reg, val, rb);
    if (!write(reg, val, &e)) { if (err) *err = e; return false; }
    ::Sleep(150);
    if (!read(reg, rb, &e)) { if (err) *err = e; return false; }
    if (rb == val) return true;

    if (err) {
        char b[128];
        snprintf(b, sizeof(b), "回读仍不符（写 0x%02X 读 0x%02X）", val, rb);
        *err = b;
    }
    return false;
}

bool Ec::readMany(const uint8_t* regs, uint8_t* out, int n) {
    for (int i = 0; i < n; i++) {
        if (!read(regs[i], out[i])) return false;
    }
    return true;
}


// ------------------------------------------------------------------ Msr
static const uint32_t MSR_TEMPERATURE_TARGET  = 0x1A2;   // bits 16..23 = TjMax
static const uint32_t MSR_PACKAGE_THERM_STAT  = 0x1B1;   // bits 16..22 = TjMax 以下偏移
static const uint32_t MSR_THERM_STATUS        = 0x19C;   // 每逻辑处理器

bool Msr::open(std::string& err) {
    if (h_ != INVALID_HANDLE_VALUE) return true;
    if (!g_pio.ensureLoaded()) { err = "PawnIOLib.dll 不可用"; return false; }

    HANDLE h = nullptr;
    HRESULT_T hr = g_pio.open(&h);
    if (FAILED(hr) || !h) { err = "pawnio_open 失败"; return false; }

    hr = g_pio.load(h, kMsrModule, (size_t)kMsrModuleLen);
    if (FAILED(hr)) {
        g_pio.close(h);
        err = "IntelMSR 模块加载失败（非 Intel CPU 或被策略拦截）";
        LogLine("MSR: pawnio_load 失败 hr=0x%08lX", (unsigned long)hr);
        return false;
    }
    h_ = h;

    uint64_t v = 0;
    if (readMsr(MSR_TEMPERATURE_TARGET, v)) {
        int tj = (int)((v >> 16) & 0xFF);
        if (tj >= 60 && tj <= 120) tjMax_ = tj;
    }
    LogLine("MSR: IntelMSR 已加载，TjMax=%d", tjMax_);
    return true;
}

void Msr::close() {
    if (h_ == INVALID_HANDLE_VALUE) return;
    if (g_pio.mod && g_pio.close) g_pio.close(h_);
    h_ = INVALID_HANDLE_VALUE;
}

bool Msr::readMsr(uint32_t msr, uint64_t& v) {
    if (h_ == INVALID_HANDLE_VALUE) return false;
    uint64_t in[1] = { (uint64_t)msr };
    uint64_t out[1] = { 0 };
    size_t ret = 0;
    HRESULT_T hr = g_pio.execute(h_, "ioctl_read_msr", in, 1, out, 1, &ret);
    if (FAILED(hr) || ret < 1) return false;
    v = out[0];
    return true;
}

int Msr::readPackageTemp() {
    uint64_t v = 0;
    if (!readMsr(MSR_PACKAGE_THERM_STAT, v)) return -1;
    int delta = (int)((v >> 16) & 0x7F);
    if (delta == 0) return -1;
    int t = tjMax_ - delta;
    if (t < 0 || t > 150) return -1;
    return t;
}

int Msr::readCoreMaxTemp() {
    if (h_ == INVALID_HANDLE_VALUE) return -1;

    DWORD_PTR procMask = 0, sysMask = 0;
    if (!::GetProcessAffinityMask(::GetCurrentProcess(), &procMask, &sysMask)) return -1;

    HANDLE th = ::GetCurrentThread();
    DWORD_PTR oldMask = ::SetThreadAffinityMask(th, 1);
    int maxT = -1;

    for (int i = 0; i < 64; i++) {
        DWORD_PTR bit = ((DWORD_PTR)1) << i;
        if (!(sysMask & bit)) continue;
        if (!(procMask & bit)) continue;
        if (!::SetThreadAffinityMask(th, bit)) continue;
        uint64_t v = 0;
        if (!readMsr(MSR_THERM_STATUS, v)) continue;
        int delta = (int)((v >> 16) & 0x7F);
        if (delta == 0) continue;
        int t = tjMax_ - delta;
        if (t >= 0 && t <= 150 && t > maxT) maxT = t;
    }
    if (oldMask) ::SetThreadAffinityMask(th, oldMask);
    return maxT;
}
} // namespace fanpilot