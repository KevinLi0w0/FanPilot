#include "shared.h"

#include <cstring>

namespace fanpilot {

static const wchar_t* kMapName = L"Global\\FanPilotShared_v1";
static const wchar_t* kMtxName = L"Global\\FanPilotSharedMtx_v1";

static void makeOpenSa(SECURITY_ATTRIBUTES& sa, SECURITY_DESCRIPTOR& sd) {
    // 本机单用户场景：给 Everyone 完全访问，避免服务(SYSTEM)与用户态互相打不开
    ::InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
    ::SetSecurityDescriptorDacl(&sd, TRUE, nullptr, FALSE);
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = &sd;
    sa.bInheritHandle = FALSE;
}

bool Shared::createServer() {
    SECURITY_DESCRIPTOR sd;
    SECURITY_ATTRIBUTES sa;
    makeOpenSa(sa, sd);

    map_ = ::CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0,
                                (DWORD)sizeof(SharedState), kMapName);
    if (!map_) {
        LogLine("共享内存: 创建失败 (%lu)", (unsigned long)::GetLastError());
        return false;
    }
    p_ = (SharedState*)::MapViewOfFile(map_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedState));
    if (!p_) {
        LogLine("共享内存: 映射失败 (%lu)", (unsigned long)::GetLastError());
        ::CloseHandle(map_);
        map_ = nullptr;
        return false;
    }
    memset(p_, 0, sizeof(SharedState));

    mtx_ = ::CreateMutexW(&sa, FALSE, kMtxName);
    if (!mtx_) LogLine("共享内存: 互斥量创建失败 (%lu)", (unsigned long)::GetLastError());
    LogLine("共享内存: 服务端已创建");
    return true;
}

bool Shared::openClient() {
    SECURITY_DESCRIPTOR sd;
    SECURITY_ATTRIBUTES sa;
    makeOpenSa(sa, sd);

    map_ = ::OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, kMapName);
    if (!map_) return false;   // 服务没跑
    p_ = (SharedState*)::MapViewOfFile(map_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedState));
    if (!p_) {
        ::CloseHandle(map_);
        map_ = nullptr;
        return false;
    }
    mtx_ = ::CreateMutexW(&sa, FALSE, kMtxName);   // 打不开时降级为无锁
    return true;
}

void Shared::close() {
    if (p_) { ::UnmapViewOfFile(p_); p_ = nullptr; }
    if (map_) { ::CloseHandle(map_); map_ = nullptr; }
    if (mtx_) { ::CloseHandle(mtx_); mtx_ = nullptr; }
}

bool Shared::lock(int timeoutMs) {
    if (!mtx_) return true;   // 无锁降级
    DWORD r = ::WaitForSingleObject(mtx_, (DWORD)timeoutMs);
    // WAIT_ABANDONED 也代表已经拿到互斥量（前一个持有者崩溃时内核这样返回）。
    // 若不把它当成功并 ReleaseMutex，本进程会一直持有互斥量，导致对方/下一次
    // snapshot 卡住（这也是 GUI 卡死的一个潜在来源）。
    return (r == WAIT_OBJECT_0) || (r == WAIT_ABANDONED);
}

void Shared::unlock() {
    if (mtx_) ::ReleaseMutex(mtx_);
}

bool Shared::snapshot(SharedState& out) {
    if (!p_) return false;
    bool locked = lock(150);
    memcpy(&out, p_, sizeof(SharedState));
    if (locked) unlock();
    return true;
}

} // namespace fanpilot
