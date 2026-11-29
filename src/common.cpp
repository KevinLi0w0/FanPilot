#include "common.h"

#include <cstdio>
#include <cstring>
#include <mutex>
#include <share.h>

namespace fanpilot {

static std::wstring g_exePathW;
static std::string  g_appDataDir;
static std::FILE*   g_logFile = nullptr;
static std::mutex   g_logMutex;
static bool         g_console = false;

std::string W2U(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

std::wstring U2W(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

std::wstring ExePathW() {
    if (!g_exePathW.empty()) return g_exePathW;
    wchar_t buf[MAX_PATH * 2] = {0};
    DWORD n = ::GetModuleFileNameW(nullptr, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
    if (n > 0) g_exePathW.assign(buf, n);
    return g_exePathW;
}

std::string ExePathU() { return W2U(ExePathW()); }

std::string ExeDirU() {
    std::string p = ExePathU();
    size_t pos = p.find_last_of("\\/");
    return (pos == std::string::npos) ? std::string(".") : p.substr(0, pos);
}

std::string AppDataDir() {
    if (!g_appDataDir.empty()) return g_appDataDir;
    wchar_t buf[MAX_PATH * 2] = {0};
    DWORD n = ::GetEnvironmentVariableW(L"APPDATA", buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
    std::wstring base;
    if (n > 0) base.assign(buf, n);
    else       base = L".";
    std::wstring dir = base + L"\\FanPilot";
    ::CreateDirectoryW(dir.c_str(), nullptr);
    g_appDataDir = W2U(dir);
    return g_appDataDir;
}

// 服务（SYSTEM）与 GUI（当前用户）必须读同一份配置，
// 所以放在 %ProgramData%\FanPilot，而不是各自的 %APPDATA%。
std::string SharedConfigDir() {
    static std::string cached;
    if (!cached.empty()) return cached;
    wchar_t buf[MAX_PATH] = {0};
    DWORD n = ::GetEnvironmentVariableW(L"ProgramData", buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
    if (n == 0) return std::string();
    std::wstring dir = std::wstring(buf) + L"\\FanPilot";
    ::CreateDirectoryW(dir.c_str(), nullptr);
    cached = W2U(dir);
    return cached;
}

std::string LogsDir() {
    std::string d = AppDataDir() + "\\logs";
    ::CreateDirectoryW(U2W(d).c_str(), nullptr);
    return d;
}

int64_t NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

int64_t FileAgeMs(const std::string& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!::GetFileAttributesExW(U2W(path).c_str(), GetFileExInfoStandard, &fad)) return -1;
    ULARGE_INTEGER li;
    li.LowPart = fad.ftLastWriteTime.dwLowDateTime;
    li.HighPart = fad.ftLastWriteTime.dwHighDateTime;
    // FILETIME(100ns since 1601) -> 距今毫秒
    SYSTEMTIME st;
    ::FileTimeToSystemTime(&fad.ftLastWriteTime, &st);
    FILETIME nowFt;
    ::GetSystemTimeAsFileTime(&nowFt);
    ULARGE_INTEGER now;
    now.LowPart = nowFt.dwLowDateTime;
    now.HighPart = nowFt.dwHighDateTime;
    if (now.QuadPart <= li.QuadPart) return 0;
    return (int64_t)((now.QuadPart - li.QuadPart) / 10000ULL);
}

bool IsAdmin() {
    BOOL isAdmin = FALSE;
    PSID grp = nullptr;
    SID_IDENTIFIER_AUTHORITY auth = SECURITY_NT_AUTHORITY;
    if (::AllocateAndInitializeSid(&auth, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                   DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &grp)) {
        ::CheckTokenMembership(nullptr, grp, &isAdmin);
        ::FreeSid(grp);
    }
    return isAdmin != FALSE;
}

int64_t FileMtimeMs(const std::string& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!::GetFileAttributesExW(U2W(path).c_str(), GetFileExInfoStandard, &fad)) return 0;
    ULARGE_INTEGER li;
    li.LowPart = fad.ftLastWriteTime.dwLowDateTime;
    li.HighPart = fad.ftLastWriteTime.dwHighDateTime;
    return (int64_t)li.QuadPart;
}

void LogInit(bool console) {
    g_console = console;
    if (console) {
        ::AllocConsole();
        ::SetConsoleOutputCP(CP_UTF8);
        std::FILE* f = nullptr;
        freopen_s(&f, "CONOUT$", "w", stdout);
        freopen_s(&f, "CONOUT$", "w", stderr);
    }
    if (!g_logFile) {
        std::string p = AppDataDir() + "\\fanpilot.log";
        g_logFile = _fsopen(p.c_str(), "a+", _SH_DENYWR);
    }
}

void LogLine(const char* fmt, ...) {
    char buf[2048];
    SYSTEMTIME st;
    ::GetLocalTime(&st);
    int n = snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d.%03d  ",
                     st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    if (n < 0) n = 0;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf + n, sizeof(buf) - (size_t)n - 1, fmt, ap);
    va_end(ap);
    size_t len = strlen(buf);
    if (len + 1 < sizeof(buf)) { buf[len] = '\n'; buf[len + 1] = 0; }
    std::lock_guard<std::mutex> lk(g_logMutex);
    if (g_console) fputs(buf, stdout);
    if (g_logFile) { fputs(buf, g_logFile); fflush(g_logFile); }
}

void LogFlush() {
    std::lock_guard<std::mutex> lk(g_logMutex);
    if (g_logFile) fflush(g_logFile);
}

} // namespace fanpilot
