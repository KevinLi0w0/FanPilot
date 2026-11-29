# 第三方组件与许可

本项目自有代码以 MIT 发布。以下组件不属于本项目成果，各自遵循原始许可。

---

## 1. PawnIO 内核驱动（运行前置依赖，**未包含在本仓库**）

- 上游：<https://pawnio.eu/> （源码：<https://github.com/namazso/PawnIO>）
- 许可：**LGPL-2.1-or-later**
- 签名：Microsoft Windows Hardware Compatibility Publisher（WHCP 联签，HVCI 兼容）
- 用途：本项目的服务通过 `PawnIOLib.dll` 提供的 `pawnio_open / pawnio_load /
  pawnio_execute / pawnio_close` 在沙箱内执行字节码模块，从而安全地做端口 I/O 与 MSR 读取。
- 用户需要自行安装 PawnIO（安装包里已包含 `PawnIOLib.dll`）。

## 2. PawnIO 模块（内嵌为 C 数组）

| 文件 | 来源 | 许可 |
|---|---|---|
| `src/ec/ec_module_blob.h` | `LpcACPIEC.bin`（PawnIO.Modules 0.2.12） | LGPL-2.1-or-later |
| `src/ec/msr_module_blob.h` | `IntelMSR.bin`（PawnIO.Modules 0.2.12） | LGPL-2.1-or-later |

- 上游：<https://github.com/namazso/PawnIO.Modules/releases/tag/0.2.12>
- 这两个模块是**运行时加载的数据**，不是链接进本项目的代码。
  你可以从上游发行版下载同名文件替换（重新生成 blob 头文件即可），功能等价。
- `LpcACPIEC` 提供 `ioctl_pio_read` / `ioctl_pio_write`（ACPI EC 的 0x62/0x66 端口）。
- `IntelMSR` 提供 `ioctl_read_msr`（读 CPU 温度相关的 MSR：`0x1A2`/`0x1B1`/`0x19C`）。

## 3. Dear ImGui

- 上游：<https://github.com/ocornut/imgui>，版本 1.91.5
- 许可：**MIT**
- 用途：整套图形界面（`third_party/imgui/`）。

## 4. nlohmann/json

- 上游：<https://github.com/nlohmann/json>
- 许可：**MIT**
- 用途：配置文件读写（`third_party/nlohmann/json.hpp`）。

## 5. 字体

界面中文使用系统自带字体（`C:\Windows\Fonts\Deng.ttf` 等），程序不附带任何字体文件。
若系统字体不可用会回退到 ImGui 内置位图字体。

---

## 关于 EC 寄存器数据的说明

`0x2C` / `0x2D` / `0x2E` / `0x2F` / `0x58` 等寄存器的含义，是通过在本机做 A/B 实测、
逐寄存器采样与相关性分析得出的结论（见 README「技术说明」一节），不属于任何第三方代码。
