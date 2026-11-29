#pragma once
#include "../common.h"

#include <cstdint>
#include <string>
#include <vector>

namespace fanpilot {

// ------------------------------------------------------------------ 曲线
struct CurvePoint {
    double t = 0.0;   // 温度 °C，0~100
    int    p = 0;     // 上限 %
};

struct Curve {
    std::vector<CurvePoint> pts;

    int  eval(double t) const;              // 线性插值 + 端点钳制，返回 0~100
    bool validate(std::string* why) const;  // x 严格递增、点数 2~8
    void normalize();                       // 排序、合并同温度点、按 t 升序
    std::string serialize() const;          // "0:0,45:20,..."
    static bool parse(const std::string& s, Curve& out, std::string* why);

    static Curve presetQuiet();
    static Curve presetBalanced();
    static Curve presetGaming();
    static Curve presetFactory();
    static Curve presetByName(const std::string& name);
    static const char* const* presetNames(int& count);
};

// ------------------------------------------------------------------ 配置
enum class Mode { Curve = 0, Manual = 1, FullSpeed = 2, Paused = 3 };

struct Config {
    int    schema = 2;
    Mode   mode = Mode::Curve;
    int    intervalMs = 1000;
    double emaAlpha = 0.30;   // 温度平滑（越小越稳）
    int    downDelta = 3;
    int    downStep = 6;
    int    upStep = 15;       // 每轮最多放开（调小 → 噪音变化更平缓）
    int    writeThreshold = 2;
    int    minCap = 15;
    int    maxTemp = 95;      // 硬保护放开线（之前 78，会让 78°C 以上的曲线段失效）
    int    panicTemp = 100;   // 报警线（= TjMax）
    int    manualCap = 45;
    int    tempOffset = 0;    // 温度校准补偿（°C）。EC 0x58 通常比 CPU 核心 DTS 低几度
    double kd = 6.0;          // 微分前馈系数 %/(°C/s)：升温越快，提前加多少转速
    bool   linkFans = true;

    bool   autostart = true;
    bool   minimizeToTray = true;
    bool   startMinimized = true;
    bool   liveApply = true;
    bool   alwaysOnTop = false;

    std::string preset = "balanced";
    Curve curve = Curve::presetBalanced();

    bool load(std::string* err);
    bool save(std::string* err);
    static std::string path();
};

// ------------------------------------------------------------------ 控制决策
class Controller {
public:
    void setConfig(const Config* c) { cfg_ = c; }
    void reset();

    // 输入原始温度（已取 max(CPU,GPU)），返回应写入的上限；
    // 返回 255 表示应写 0xFF（不限制）。valid=false 表示温度源失效。
    int compute(double rawTemp, bool valid);

    bool   hardActive()  const { return hard_; }
    double emaTemp()     const { return ema_; }
    int    currentCap()  const { return cap_; }
    bool   tempValid()   const { return tempValid_; }

private:
    const Config* cfg_ = nullptr;
    double ema_ = -1.0;
    int    cap_ = -1;
    bool   hard_ = false;
    bool   tempValid_ = true;
    int    lastBucket_ = -1;   // 当前生效的 5°C 档位（带迟滞）
    double lastRawT_ = -1;     // 上一次原始温度（算变化率）
    int64_t lastMs_ = 0;       // 上一次采样时刻
    double dTdt_ = 0;          // 温度变化率 °C/s（低通后）
    double ff_ = 0;            // 当前微分前馈量 %
};

} // namespace fanpilot
