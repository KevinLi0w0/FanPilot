#include "autostart.h"

#include <cstdio>
#include <string>
#include <vector>

namespace fanpilot {
namespace autostart {

static const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* kValueName = L"FanPilot";
static const wchar_t* kLegacyTasks[] = {L"FanPilot", L"FanPilotWatchdog", L"FanPilotRun"};

// 静默执行一个命令（创建计划任务、清理旧任务时用），不弹任何窗口
static int runHidden(const std::wstring& cmdline) {
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    memset(&pi, 0, sizeof(pi));

    std::wstring mutableCmd = cmdline;
    if (!::CreateProcessW(nullptr, &mutableCmd[0], nullptr, nullptr, FALSE,
                          CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return -1;
    }
    ::WaitForSingleObject(pi.hProcess, 15000);
    DWORD code = 1;
    ::GetExitCodeProcess(pi.hProcess, &code);
    ::CloseHandle(pi.hProcess);
    ::CloseHandle(pi.hThread);
    return (int)code;
}

// 清掉旧版本留下的计划任务（它们带 HighestAvailable，会被安全软件误判为提权持久化）
static void removeLegacyTasks() {
    for (const wchar_t* t : kLegacyTasks) {
        std::wstring cmd = L"schtasks.exe /Delete /TN ";
        cmd += t;
        cmd += L" /F";
        int rc = runHidden(cmd);
        if (rc == 0) LogLine("autostart: 已删除旧计划任务 %ls", t);
    }
}

void cleanupLegacy() { removeLegacyTasks(); }

bool install(std::string* err) {
    removeLegacyTasks();

    // 开机自启 = HKCU\...\Run（和绝大多数软件一样，普通注册表项，不涉及提权）
    // 因为 exe 的 manifest 声明了 requireAdministrator，Windows 在启动时会自己弹 UAC。
    std::wstring exe = ExePathW();
    if (exe.empty()) { if (err) *err = "取不到 exe 路径"; return false; }

    std::wstring value = L"\"" + exe + L"\" --minimized";

    HKEY key = nullptr;
    LONG rc = ::RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0,
                                KEY_SET_VALUE, nullptr, &key, nullptr);
    if (rc != ERROR_SUCCESS) {
        if (err) *err = "打开注册表 Run 项失败";
        LogLine("autostart: RegCreateKeyEx 失败 %ld", rc);
        return false;
    }
    rc = ::RegSetValueExW(key, kValueName, 0, REG_SZ,
                          (const BYTE*)value.c_str(),
                          (DWORD)((value.size() + 1) * sizeof(wchar_t)));
    ::RegCloseKey(key);
    if (rc != ERROR_SUCCESS) {
        if (err) *err = "写注册表 Run 项失败";
        LogLine("autostart: RegSetValueEx 失败 %ld", rc);
        return false;
    }
    LogLine("autostart: 已写入 HKCU Run 自启");
    return true;
}

bool remove(std::string* err) {
    removeLegacyTasks();

    HKEY key = nullptr;
    LONG rc = ::RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key);
    if (rc != ERROR_SUCCESS) {
        if (err) *err = "注册表 Run 项不存在（本来就没自启）";
        return false;
    }
    rc = ::RegDeleteValueW(key, kValueName);
    ::RegCloseKey(key);
    if (rc != ERROR_SUCCESS) {
        if (err) *err = "自启项不存在";
        return false;
    }
    LogLine("autostart: 已移除 HKCU Run 自启");
    return true;
}

bool isInstalled() {
    HKEY key = nullptr;
    LONG rc = ::RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &key);
    if (rc != ERROR_SUCCESS) return false;
    wchar_t buf[2048] = {0};
    DWORD sz = sizeof(buf) - sizeof(wchar_t);
    DWORD type = 0;
    rc = ::RegQueryValueExW(key, kValueName, nullptr, &type, (BYTE*)buf, &sz);
    ::RegCloseKey(key);
    return rc == ERROR_SUCCESS;
}

} // namespace autostart
} // namespace fanpilot