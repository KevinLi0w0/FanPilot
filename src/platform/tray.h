#pragma once
#include "../common.h"

#include <string>

namespace fanpilot {
namespace tray {

// 托盘消息与命令 ID
constexpr UINT WM_TRAY = WM_APP + 101;

enum Cmd {
    CMD_SHOW = 2001,
    CMD_MODE_CURVE,
    CMD_MODE_MANUAL33,
    CMD_MODE_MANUAL50,
    CMD_MODE_MANUAL75,
    CMD_MODE_FULL,
    CMD_MODE_PAUSE,
    CMD_REVERT_EXIT,
    CMD_EXIT,
};

bool init(HWND hwnd, HINSTANCE inst, const wchar_t* tip, int tempForColor);
void shutdown();
void update(const wchar_t* tip, int tempForColor);
void setAutostartChecked(bool on);

// 处理 WM_TRAY 的 lParam；返回被点击的命令（0 表示无）
UINT handleMessage(WPARAM wParam, LPARAM lParam);

} // namespace tray
} // namespace fanpilot
