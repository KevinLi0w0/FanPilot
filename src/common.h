#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <cstdint>
#include <cstdarg>
#include <string>
#include <vector>
#include <chrono>

namespace fanpilot {

// ---------------- 字符集 ----------------
std::string W2U(const std::wstring& w);
std::wstring U2W(const std::string& s);

// ---------------- 路径 ----------------
std::string ExePathU();          // 当前 exe 全路径（UTF-8）
std::wstring ExePathW();
std::string ExeDirU();
std::string AppDataDir();        // %APPDATA%\FanPilot （自动创建）
std::string SharedConfigDir();   // %ProgramData%\FanPilot（服务与 GUI 共用，自动创建）
std::string LogsDir();

// ---------------- 时间 ----------------
int64_t NowMs();
int64_t FileAgeMs(const std::string& path);   // 文件最后写入距今毫秒；不存在返回 -1
int64_t FileMtimeMs(const std::string& path); // 文件最后修改时间（FILETIME ticks）；不存在返回 0

bool IsAdmin();

// ---------------- 日志 ----------------
void LogInit(bool console);
void LogLine(const char* fmt, ...);
void LogFlush();

} // namespace fanpilot
