#pragma once
#include "common.h"
#include "app.h"

namespace fanpilot {

// 由 main 在初始化 D3D11/ImGui 之后调用
void uiInit(HWND hwnd);
void uiShutdown();

// 每帧调用，负责绘制整个界面
void uiRender(AppState& st);

// 供 WndProc 使用：无边框窗口的拖拽 / 命中测试辅助
bool uiHitTitleBar(int x, int y);

} // namespace fanpilot
