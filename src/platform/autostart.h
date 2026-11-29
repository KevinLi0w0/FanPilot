#pragma once
#include "../common.h"

#include <string>

namespace fanpilot {
namespace autostart {

// 开机自启走 HKCU\...\Run（普通注册表项，不涉及提权，安全软件不误报）。
// exe 的 manifest 声明了 requireAdministrator，所以登录启动时 Windows 会弹标准 UAC。
bool install(std::string* err);
bool remove(std::string* err);
bool isInstalled();
void cleanupLegacy();   // 删掉旧版本留下的 HighestAvailable 计划任务（会被安全软件误报）

} // namespace autostart
} // namespace fanpilot