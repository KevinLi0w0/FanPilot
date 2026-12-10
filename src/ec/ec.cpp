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

// ------------------------------------------------------------------ EC 端口与状态位
static const uint8_t  EC_CMD_PORT  = 0x66;
static const uint8_t  EC_DATA_PORT = 0x62;
static const uint8_t  EC_CMD_READ  = 0x80;
static const uint8_t  EC_CMD_WRITE = 0x81;
static const uint8_t  EC_OBF       = 0x01;   // Output Buffer Full：EC 有数据给我
static const uint8_t  EC_IBF       = 0x02;   // Input Buffer Full：命令/数据尚未被 EC 取走

// ------------------------------------------------------------------ 时序预算
// 单位是"迭代次数"，每次迭代包含一次 IOCTL（约 5~20µs）。
static const int     kBusFreeProbe = 16;      // 事务前探测总次数
// 2026-12-10 实测：本机 EC 在高频访问下会出现「地址错位」——读 0x2C 却拿到
// 0x29 的值（0x90）。两次连续空闲不够，提高到 4 次能显著降低撞车概率。
static const int     kBusStable    = 4;       // 需连续几次「IBF=0 且 OBF=0」才认定空闲
static const int     kIbfTimeout   = 3000;    // 等 IBF 清零：约 30~60ms
static const int     kObfTimeout   = 8000;    // 等 OBF 置位：约 80~160ms
static const int     kDrainMax     = 4;       // 最多清 4 字节残留 OBF
static const int     kFailCooldown = 5;       // 连续失败 5 次进入冷却
static const int64_t kCoolDownMs   = 10000;   // 冷却 10 秒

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

// ------------------------------------------------------------------ open / close
bool Ec::open(std::string& err) {
    if (isOpen()) return true;

    // 重置健康状态
    failStreak_ = 0;
    cooldownUntil_ = 0;
    busySkips_ = 0;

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

// ------------------------------------------------------------------ 通道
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

// ------------------------------------------------------------------ 时序原语
bool Ec::statusRead(uint8_t& s) {
    return pioRead(EC_CMD_PORT, s);
}

bool Ec::waitIbfClear(int budget) {
    for (int i = 0; i < budget; i++) {
        uint8_t s = 0;
        if (!statusRead(s)) return false;
        if (!(s & EC_IBF)) return true;
        if ((i & 511) == 511) ::SwitchToThread();
    }
    return false;
}

bool Ec::waitObfSet(int budget) {
    for (int i = 0; i < budget; i++) {
        uint8_t s = 0;
        if (!statusRead(s)) return false;
        if (s & EC_OBF) return true;
        if ((i & 511) == 511) ::SwitchToThread();
    }
    return false;
}

// 只在 IBF=0（总线空闲，没有 in-flight 事务）时清理残留 OBF。
// 空闲时缓冲区里的数据属于上一次遗留的垃圾，读走是安全的。
// 若 IBF=1 说明别人正在发命令，立即退出，绝不清数据——这是旧版最致命的错误。
bool Ec::drainStaleObf() {
    for (int i = 0; i < kDrainMax; i++) {
        uint8_t s = 0;
        if (!statusRead(s)) return false;
        if (s & EC_IBF) return false;        // 有人在发命令，别碰
        if (!(s & EC_OBF)) return true;      // 缓冲区干净
        uint8_t dummy = 0;
        if (!pioRead(EC_DATA_PORT, dummy)) return false;
        ::SwitchToThread();
    }
    return true;
}

// ------------------------------------------------------------------ 总线空闲判定
//
// 关键认知：IBF=0 并不等于「总线空闲」。
// EC 取走命令后 IBF 就清零，但此时它可能正在执行该命令（几十 µs ~ 几 ms），
// 即将把结果放进输出缓冲区（OBF=1）。如果在这个窗口插进我们的事务：
//   - 我们的命令会与 EC 的响应交错，导致数据错乱；
//   - ACPI 驱动稍后检查到 OBF=1 却发现自己没有 pending 请求，
//     就上报事件 15「当无请求时，嵌入式控制器(EC)返回数据」。
//
// 实测（2026-12-05 对照实验）：只判 IBF 的版本运行 300 秒产生 3 次事件 15；
// 停掉 FanPilot 后 240 秒为 0 次。改成「连续稳定」判定后应进一步下降。
//
// 因此要求连续 kBusStable 次采样都满足「IBF=0 且 OBF=0」，才认定总线真正空闲。
// 遇到 OBF=1 且 IBF=0 时，那是无主残留，顺手清掉（安全）。
//
// 返回值： 1 = 空闲可用   0 = 总线忙（让路）   -1 = 底层读失败（计故障）
int Ec::probeBusIdle() {
    int stable = 0;
    for (int i = 0; i < kBusFreeProbe; i++) {
        uint8_t s = 0;
        if (!statusRead(s)) return -1;

        if (s & EC_IBF) {                    // 有人正在发命令
            stable = 0;
            ::SwitchToThread();
            continue;
        }
        if (s & EC_OBF) {                    // 有数据待处理：清掉残留后重新判定
            uint8_t dummy = 0;
            pioRead(EC_DATA_PORT, dummy);
            stable = 0;
            ::SwitchToThread();
            continue;
        }
        if (++stable >= kBusStable) return 1;
    }
    return 0;                                // 探测期内始终不稳定 → 让路
}

// ------------------------------------------------------------------ 健康状态
bool Ec::inCooldown() const {
    return cooldownUntil_ > 0 && NowMs() < cooldownUntil_;
}

void Ec::noteOk() {
    failStreak_ = 0;
    cooldownUntil_ = 0;
}

void Ec::noteFail() {
    fails_++;
    failStreak_++;
    if (failStreak_ >= kFailCooldown) {
        cooldownUntil_ = NowMs() + kCoolDownMs;
        LogLine("EC: 连续失败 %d 次，进入 %lld 秒冷却（期间不再访问总线，避免拖垮 BIOS）",
                failStreak_, (long long)(kCoolDownMs / 1000));
        failStreak_ = 0;
    }
}

// ------------------------------------------------------------------ read / write
//
// 让路逻辑：
//   EC 端口是 BIOS(AML) 与用户态共享的，硬件没有独占机制。两方交错就会互相
//   破坏事务。因此本程序采用「客随主便」——探测到 IBF=1 立刻放弃本轮，
//   不等待、不重试。
//
//   旧实现会在事务中途读走 OBF 数据丢弃，等于把 BIOS 正在等的响应吃掉，
//   这会造成寄存器错位写入（写 0x2C 落到 0x2A/0x2B 之类），也是 ACPI 事件
//   13「EC 未响应」/ 事件 15「无请求时返回数据」的直接来源。
//
// 对外读取：读两次并要求结果一致，过滤掉 EC 偶发返回的垃圾值。
//
// 2026-12-10 实测依据：
//   连续 12 次采样 0x27~0x2F，出现 4 次读取失败（33%），并且 0x2C 会随机
//   读到 144 或 0 —— 而 FanPilot 只会往 0x2C 写 0~100 或 255。也就是说
//   这些异常值不是被写进去的，而是**读出来的就是错的**。
//   单次读取不可信，因此这里改成「读两次、一致才采信」。
//   代价是总线事务翻倍，但换来的是不会拿垃圾温度去做风扇决策。
bool Ec::read(uint8_t reg, uint8_t& out, std::string* err) {
    uint8_t v1 = 0, v2 = 0;
    std::string e;

    if (!readOnce(reg, v1, &e)) { if (err) *err = e; return false; }
    ::Sleep(4);
    if (!readOnce(reg, v2, &e)) { if (err) *err = e; return false; }

    if (v1 != v2) {
        // 两次不一致：不采信，也不计入硬故障（下一轮自然会重读）
        busySkips_++;
        if (err) {
            char b[96];
            snprintf(b, sizeof(b), "两次读取不一致（%d / %d），丢弃本次结果", v1, v2);
            *err = b;
        }
        return false;
    }

    out = v1;
    return true;
}

bool Ec::readOnce(uint8_t reg, uint8_t& out, std::string* err) {
    if (!isOpen()) { if (err) *err = "EC 未连接"; return false; }
    if (inCooldown()) { busySkips_++; if (err) *err = "EC 冷却中，跳过本轮"; return false; }

    // ---- 1+2. 总线空闲判定（内部顺带清理无主残留）----
    int idle = probeBusIdle();
    if (idle < 0) { noteFail(); if (err) *err = "读状态端口 0x66 失败"; return false; }
    if (idle == 0) {
        // 不计入 failStreak：这是正常的总线竞争，让路即可
        busySkips_++;
        if (err) *err = "EC 忙或总线不稳定，本轮让路";
        return false;
    }

    // ---- 3. 标准读事务 ----
    if (!pioWrite(EC_CMD_PORT, EC_CMD_READ)) { noteFail(); if (err) *err = "写读命令失败"; return false; }
    if (!waitIbfClear(kIbfTimeout))          { noteFail(); if (err) *err = "读命令未被 EC 接收"; return false; }
    if (!pioWrite(EC_DATA_PORT, reg))        { noteFail(); if (err) *err = "写寄存器地址失败"; return false; }
    if (!waitIbfClear(kIbfTimeout))          { noteFail(); if (err) *err = "地址未被 EC 接收"; return false; }
    if (!waitObfSet(kObfTimeout))            { noteFail(); if (err) *err = "EC 读响应超时"; return false; }
    if (!pioRead(EC_DATA_PORT, out))         { noteFail(); if (err) *err = "读数据端口失败"; return false; }

    // ---- 4. 事务收尾确认：读完之后 OBF 必须已经清零 ----
    // 如果 OBF 还置位，说明 EC 侧还有残留数据没被取走，本次读到的值可能是
    // 上一个事务的（也就是「地址错位」）。这种情况宁可不采信，也不能把垃圾值
    // 当成温度/占空比继续用下去。
    {
        uint8_t s2 = 0;
        if (statusRead(s2) && (s2 & EC_OBF)) {
            uint8_t dummy = 0;
            pioRead(EC_DATA_PORT, dummy);        // 取走残留，避免污染下一次事务
            noteFail();
            if (err) *err = "读事务有残留数据，结果不可信";
            return false;
        }
    }

    noteOk();
    return true;
}

bool Ec::write(uint8_t reg, uint8_t val, std::string* err) {
    if (!isOpen()) { if (err) *err = "EC 未连接"; return false; }
    if (inCooldown()) { busySkips_++; if (err) *err = "EC 冷却中，跳过本轮"; return false; }

    // ---- 1+2. 总线空闲判定（内部顺带清理无主残留）----
    int idle = probeBusIdle();
    if (idle < 0) { noteFail(); if (err) *err = "读状态端口 0x66 失败"; return false; }
    if (idle == 0) {
        busySkips_++;
        if (err) *err = "EC 忙或总线不稳定，本轮让路";
        return false;
    }

    // ---- 3. 标准写事务 ----
    if (!pioWrite(EC_CMD_PORT, EC_CMD_WRITE)) { noteFail(); if (err) *err = "写命令失败"; return false; }
    if (!waitIbfClear(kIbfTimeout))           { noteFail(); if (err) *err = "写命令未被 EC 接收"; return false; }
    if (!pioWrite(EC_DATA_PORT, reg))         { noteFail(); if (err) *err = "写寄存器地址失败"; return false; }
    if (!waitIbfClear(kIbfTimeout))           { noteFail(); if (err) *err = "地址未被 EC 接收"; return false; }
    if (!pioWrite(EC_DATA_PORT, val))         { noteFail(); if (err) *err = "写数据失败"; return false; }
    if (!waitIbfClear(kIbfTimeout))           { noteFail(); if (err) *err = "数据未被 EC 接收"; return false; }

    writes_++;
    noteOk();
    return true;
}

// 写 -> 等稳定 -> 回读校验。
// 优化：先读一次当前值，已经等于目标值就不写，减少一半总线事务。
//
// 2026-12-10 加固（针对"FanPilot 写坏 EC"的怀疑）：
//   本机 EC 在总线争用时会出现「地址错位」——日志里读 0x2C 得到 0x90，
//   而扫描发现 0x29 的值正好是 0x90。也就是说读事务实际落到了 0x29。
//   同样的错位如果发生在写入阶段，就会把风扇上限（0~100）写进 0x29 这类
//   无关寄存器，把 EC 状态越改越乱——这正是"越用越坏"的机制。
//
//   两道保险：
//     1) 回读不符时先判断"这个值是不是邻近寄存器的值"。是 → 判定错位，
//        立刻长时间冷却，并且**绝不重试**（重试等于继续往错的地方写）。
//     2) 两次都失败时把目标寄存器恢复成 0xFF 安全值，不让它停在非法值上。
bool Ec::writeVerify(uint8_t reg, uint8_t val, std::string* err) {
    std::string e;
    uint8_t cur = 0, rb = 0;

    // 预读：仅当读成功且值一致时短路（读失败不阻断后续写入）
    if (read(reg, cur, &e) && cur == val) return true;

    if (!write(reg, val, &e)) { if (err) *err = e; return false; }
    ::Sleep(120);

    if (!read(reg, rb, &e)) { if (err) *err = e; return false; }
    if (rb == val) return true;

    // ---- 错位检测：回读值是否恰好等于邻近某个寄存器的值 ----
    // 实测案例：写 0x2C=0x2A，回读得 0x90，而 0x29 的值正是 0x90。
    int misalignedAt = -1;
    for (int delta = -6; delta <= 6; delta++) {
        if (delta == 0) continue;
        int r2 = (int)reg + delta;
        if (r2 < 0 || r2 > 0xFF) continue;
        uint8_t nv = 0;
        if (read((uint8_t)r2, nv, nullptr) && nv == rb) {
            misalignedAt = r2;
            break;
        }
    }
    if (misalignedAt >= 0) {
        cooldownUntil_ = NowMs() + kCoolDownMs * 3;   // 错位 → 冷却 30 秒
        LogLine("EC: 地址错位！写 0x%02X=%d 后回读得 %d，与 0x%02X 的值相同，"
                "判定总线错位，进入 %lld 秒冷却（期间不做任何写入）",
                reg, val, rb, misalignedAt, (long long)(kCoolDownMs * 3 / 1000));
        if (err) *err = "EC 地址错位，进入 30 秒冷却";
        return false;
    }

    LogLine("EC: 回读不符 reg=0x%02X 写=0x%02X 读=0x%02X，重试一次", reg, val, rb);
    ::Sleep(80);
    if (!write(reg, val, &e)) { if (err) *err = e; return false; }
    ::Sleep(120);
    if (!read(reg, rb, &e)) { if (err) *err = e; return false; }
    if (rb == val) return true;

    // ---- 两次都失败：恢复安全值，别让寄存器停在非法状态 ----
    if (reg == ecr::CAP_CPU || reg == ecr::CAP_GPU) {
        LogLine("EC: 0x%02X 两次写入均失败（读回 %d），尝试恢复 0xFF 安全值", reg, rb);
        uint8_t safe = 0;
        if (write(reg, ecr::CAP_OFF, nullptr) && read(reg, safe, nullptr) && safe == ecr::CAP_OFF) {
            LogLine("EC: 0x%02X 已恢复为 0xFF（不限制）", reg);
        } else {
            LogLine("EC: 0x%02X 恢复 0xFF 也失败，建议临时停用 FanPilot", reg);
        }
    }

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

// 写入 MSR。PawnIO 的 IntelMSR 模块导出 ioctl_write_msr(msr, value)。
// 若模块只允许读，这里会返回 false —— 调用方必须能优雅降级。
bool Msr::writeAny(uint32_t msr, uint64_t v) {
    if (h_ == INVALID_HANDLE_VALUE) return false;
    uint64_t in[2] = { (uint64_t)msr, v };
    size_t ret = 0;
    HRESULT_T hr = g_pio.execute(h_, "ioctl_write_msr", in, 2, nullptr, 0, &ret);
    return SUCCEEDED(hr);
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
