#include "control.h"

#include "json.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>

namespace fanpilot {

// ------------------------------------------------------------------ Curve
// 阶梯取值：温度落在 (5*(k-1), 5*k] 区间内，直接使用右端点（5*k 那个控制点）的值。
// 好处：温度在区间内小幅波动时转速完全不变，EC 写入次数从"每次采样"降到"每跨 5°C 一次"。
int Curve::eval(double t) const {
    const int n = (int)pts.size();
    if (n == 0) return 100;
    if (t < 0) t = 0;
    if (t > 100) t = 100;

    // 第 k 段 = (5*(k-1), 5*k]，右端点索引 k
    int k = (int)std::floor(t / 5.0) + 1;
    if (k < 0) k = 0;
    if (k > n - 1) k = n - 1;
    int v = pts[(size_t)k].p;
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    return v;
}

void Curve::normalize() {
    std::sort(pts.begin(), pts.end(), [](const CurvePoint& a, const CurvePoint& b) { return a.t < b.t; });
    std::vector<CurvePoint> out;
    for (const auto& p : pts) {
        if (!out.empty() && std::fabs(out.back().t - p.t) < 0.0001) {
            out.back().p = p.p;   // 同温度：后者覆盖
        } else {
            out.push_back(p);
        }
    }
    pts.swap(out);
}

bool Curve::validate(std::string* why) const {
    if (pts.size() < 2) { if (why) *why = "曲线至少需要 2 个控制点"; return false; }
    if (pts.size() > 21) { if (why) *why = "曲线最多 21 个控制点（每 5°C 一个）"; return false; }
    for (size_t i = 0; i < pts.size(); i++) {
        if (pts[i].t < 0.0 || pts[i].t > 100.0) { if (why) *why = "温度必须在 0~100°C 之间"; return false; }
        if (pts[i].p < 0 || pts[i].p > 100)      { if (why) *why = "上限必须在 0~100% 之间"; return false; }
        if (i > 0 && pts[i].t <= pts[i - 1].t)   { if (why) *why = "温度必须严格递增"; return false; }
    }
    return true;
}

std::string Curve::serialize() const {
    std::string s;
    char b[64];
    for (size_t i = 0; i < pts.size(); i++) {
        snprintf(b, sizeof(b), "%s%g:%d", i ? "," : "", pts[i].t, pts[i].p);
        s += b;
    }
    return s;
}

bool Curve::parse(const std::string& s, Curve& out, std::string* why) {
    Curve c;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && (s[i] == ' ' || s[i] == ',')) i++;
        if (i >= s.size()) break;
        size_t colon = s.find(':', i);
        if (colon == std::string::npos) { if (why) *why = "格式应为 温度:上限,..."; return false; }
        std::string a = s.substr(i, colon - i);
        size_t comma = s.find(',', colon);
        std::string b = (comma == std::string::npos) ? s.substr(colon + 1) : s.substr(colon + 1, comma - colon - 1);
        try {
            CurvePoint p;
            p.t = std::stod(a);
            p.p = std::stoi(b);
            c.pts.push_back(p);
        } catch (...) {
            if (why) *why = "曲线里有非法数字";
            return false;
        }
        i = (comma == std::string::npos) ? s.size() : comma + 1;
    }
    c.normalize();
    if (!c.validate(why)) return false;
    out = c;
    return true;
}

static Curve makeGridCurve();   // forward decl

Curve Curve::presetQuiet() { return makeGridCurve(); }

// 每 5°C 一个点（0,5,...,100 共 21 点）—— 与 UI 的固定网格一致
static Curve makeGridCurve() {
    static const int v[21] = {
        15, 16, 17, 18, 19, 20, 21, 22, 23, 25, 27,
        29, 32, 35, 39, 44, 50, 57, 66, 80, 100
    };
    Curve c;
    for (int i = 0; i < 21; i++) {
        CurvePoint p;
        p.t = (double)(i * 5);
        p.p = v[i];
        c.pts.push_back(p);
    }
    return c;
}

Curve Curve::presetBalanced() { return makeGridCurve(); }

Curve Curve::presetGaming() { return makeGridCurve(); }

Curve Curve::presetFactory() {
    Curve c;
    for (int i = 0; i < 21; i++) {
        CurvePoint p;
        p.t = (double)(i * 5);
        p.p = 100;
        c.pts.push_back(p);
    }
    return c;
}

Curve Curve::presetByName(const std::string& name) {
    if (name == "quiet")    return presetQuiet();
    if (name == "gaming")   return presetGaming();
    if (name == "factory")  return presetFactory();
    return presetBalanced();
}

// ------------------------------------------------------------------ Config
std::string Config::path() {
    // 服务(SYSTEM)和 GUI(用户)共用一份配置
    std::string dir = SharedConfigDir();
    if (!dir.empty()) return dir + "\\config.json";
    return AppDataDir() + "\\config.json";
}

bool Config::load(std::string* err) {
    std::string p = path();
    std::ifstream f(p);
    if (!f.is_open()) {
        // 主文件不在，尝试备份
        std::ifstream fb(p + ".bak");
        if (fb.is_open()) {
            LogLine("配置: 主文件缺失，从 .bak 恢复");
            f.open(p + ".bak");
        }
        if (!f.is_open()) {
            if (err) *err = "配置文件不存在，使用默认值";
            return false;
        }
    }
    try {
        nlohmann::json j;
        f >> j;
        auto geti = [&](const char* k, int& v) { if (j.contains(k) && j[k].is_number_integer()) v = j[k].get<int>(); };
        auto getb = [&](const char* k, bool& v) { if (j.contains(k) && j[k].is_boolean()) v = j[k].get<bool>(); };
        auto getd = [&](const char* k, double& v) { if (j.contains(k) && j[k].is_number()) v = j[k].get<double>(); };

        geti("intervalMs", intervalMs);
        getd("emaAlpha", emaAlpha);
        geti("downDelta", downDelta);
        geti("downStep", downStep);
        geti("upStep", upStep);
        geti("writeThreshold", writeThreshold);
        geti("minCap", minCap);
        geti("maxTemp", maxTemp);
        geti("panicTemp", panicTemp);
        geti("manualCap", manualCap);
        geti("tempOffset", tempOffset);
        getd("kd", kd);
        getb("linkFans", linkFans);
        getb("autostart", autostart);
        getb("minimizeToTray", minimizeToTray);
        getb("startMinimized", startMinimized);
        getb("liveApply", liveApply);
        getb("alwaysOnTop", alwaysOnTop);

        if (j.contains("mode") && j["mode"].is_number_integer()) {
            int m = j["mode"].get<int>();
            if (m >= 0 && m <= 3) mode = (Mode)m;
        }
        if (j.contains("preset") && j["preset"].is_string()) preset = j["preset"].get<std::string>();
        if (j.contains("curve") && j["curve"].is_array()) {
            Curve c;
            for (const auto& e : j["curve"]) {
                if (e.is_array() && e.size() == 2) {
                    CurvePoint p;
                    p.t = e[0].get<double>();
                    p.p = e[1].get<int>();
                    c.pts.push_back(p);
                }
            }
            c.normalize();
            std::string why;
            if (c.validate(&why)) curve = c;
            else LogLine("配置: 曲线非法（%s），沿用默认", why.c_str());
        }

        // 迁移旧默认阈值（78/85 会让 78°C 以上的曲线段失效）
        if (maxTemp == 78 && panicTemp == 85) {
            maxTemp = 95;
            panicTemp = 100;
            LogLine("配置: 迁移硬保护阈值 78/85 -> 95/100（曲线在高温段不再被 0xFF 接管）");
        }

        // 范围钳制
        if (minCap < 0) minCap = 0;
        if (minCap > 100) minCap = 100;
        if (maxTemp < 60) maxTemp = 60;
        if (maxTemp > 100) maxTemp = 100;
        if (panicTemp <= maxTemp) panicTemp = maxTemp + 5;
        // 下限从 300ms 提到 1000ms：EC 总线与 BIOS 共享，轮询过快会撞车
        if (intervalMs < 1000) intervalMs = 1000;
        if (intervalMs > 5000) intervalMs = 5000;
        LogLine("配置: 已载入 %s", p.c_str());
        return true;
    } catch (const std::exception& e) {
        if (err) *err = std::string("配置解析失败: ") + e.what();
        return false;
    }
}

bool Config::save(std::string* err) {
    using nlohmann::json;
    try {
        json j;
        j["schema"] = schema;
        j["mode"] = (int)mode;
        j["intervalMs"] = intervalMs;
        j["emaAlpha"] = emaAlpha;
        j["downDelta"] = downDelta;
        j["downStep"] = downStep;
        j["upStep"] = upStep;
        j["writeThreshold"] = writeThreshold;
        j["minCap"] = minCap;
        j["maxTemp"] = maxTemp;
        j["panicTemp"] = panicTemp;
        j["manualCap"] = manualCap;
        j["tempOffset"] = tempOffset;
        j["kd"] = kd;
        j["linkFans"] = linkFans;
        j["autostart"] = autostart;
        j["minimizeToTray"] = minimizeToTray;
        j["startMinimized"] = startMinimized;
        j["liveApply"] = liveApply;
        j["alwaysOnTop"] = alwaysOnTop;
        j["preset"] = preset;

        json arr = json::array();
        for (const auto& p : curve.pts) arr.push_back(json::array({p.t, p.p}));
        j["curve"] = arr;

        std::string p = path();
        std::string tmp = p + ".tmp";

        // 覆盖前先备份上一版（.bak），万一被默认值覆盖还能找回
        if (::GetFileAttributesW(U2W(p).c_str()) != INVALID_FILE_ATTRIBUTES) {
            ::CopyFileW(U2W(p).c_str(), U2W(p + ".bak").c_str(), FALSE);
        }
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f.is_open()) { if (err) *err = "无法写入临时配置文件"; return false; }
            f << j.dump(2);
            f.flush();
            if (!f.good()) { if (err) *err = "写入临时配置文件失败"; return false; }
        }
        if (!::MoveFileExW(U2W(tmp).c_str(), U2W(p).c_str(), MOVEFILE_REPLACE_EXISTING)) {
            if (err) *err = "替换配置文件失败";
            return false;
        }
        LogLine("配置: 已保存 %s", p.c_str());
        return true;
    } catch (const std::exception& e) {
        if (err) *err = std::string("保存失败: ") + e.what();
        return false;
    }
}

// ------------------------------------------------------------------ Controller
void Controller::reset() {
    ema_ = -1.0;
    cap_ = -1;
    hard_ = false;
    tempValid_ = true;
}

int Controller::compute(double rawTemp, bool valid) {
    tempValid_ = valid;

    // 温度源失效：宁可吵，不可闷
    if (!valid) {
        hard_ = true;
        cap_ = 0xFF;
        return 0xFF;
    }
    if (!cfg_) return 0xFF;

    // 非对称平滑：升温跟得快（保护），降温跟得慢（避免噪音忽大忽小）
    if (ema_ < 0.0) {
        ema_ = rawTemp;
    } else {
        double aUp = cfg_->emaAlpha;
        double aDown = cfg_->emaAlpha * 0.45;   // 下降更慢
        if (aUp < 0.05) aUp = 0.05;
        if (aDown < 0.03) aDown = 0.03;
        double a = (rawTemp > ema_) ? aUp : aDown;
        ema_ = a * rawTemp + (1.0 - a) * ema_;
    }

    // 温度变化率（°C/s，低通）：只用来做微分前馈，不直接参与稳态
    {
        int64_t nowMs = NowMs();
        if (lastRawT_ >= 0 && lastMs_ > 0) {
            double dt = (double)(nowMs - lastMs_) / 1000.0;
            if (dt > 0.15 && dt < 10.0) {
                double rate = (rawTemp - lastRawT_) / dt;
                if (rate > 8.0) rate = 8.0;
                if (rate < -8.0) rate = -8.0;
                dTdt_ = 0.7 * dTdt_ + 0.3 * rate;
            }
        }
        lastRawT_ = rawTemp;
        lastMs_ = nowMs;
    }

    const double t = ema_;

    // 硬保护必须用【原始温度】判断：EMA 有 2~4 秒滞后，用它判断会让
    // 真实温度越过 maxTemp 之后还压着低转速——这是安全方向的错误。
    if (rawTemp >= (double)cfg_->panicTemp || rawTemp >= (double)cfg_->maxTemp) {
        hard_ = true;
        cap_ = 0xFF;
        return 0xFF;
    }
    // 回落同样用原始温度，且需要低于 maxTemp - downDelta，避免在阈值上抖
    if (hard_ && rawTemp > (double)(cfg_->maxTemp - cfg_->downDelta)) {
        cap_ = 0xFF;
        return 0xFF;
    }
    hard_ = false;

    int desired;
    switch (cfg_->mode) {
        case Mode::Manual:    desired = cfg_->manualCap; break;
        case Mode::FullSpeed: desired = 0xFF; break;
        case Mode::Paused:    return cap_ < 0 ? 0xFF : cap_;   // 不动
        case Mode::Curve:
        default:              desired = cfg_->curve.eval(t); break;
    }

    if (desired != 0xFF) {
        if (desired < cfg_->minCap) desired = cfg_->minCap;
        if (desired > 100) desired = 100;
    }

    if (cap_ < 0) { cap_ = desired; return cap_; }

    // 0xFF 是"不限制"哨兵，不是百分比，绝不能参与速率限制
    // （否则 255-8=247 这种值会被当成上限写进 EC，虽然会被钳到 100，但语义全错）
    if (cap_ == 0xFF || desired == 0xFF) {
        cap_ = desired;
        return cap_;
    }

    // 迟滞 + 速率限制（放开快、收紧慢）
    if (desired > cap_) {
        cap_ = std::min(desired, cap_ + (cfg_->upStep > 0 ? cfg_->upStep : 100));
    } else if (desired < cap_) {
        if ((cap_ - desired) < cfg_->downDelta) {
            // 不足迟滞，保持
        } else {
            cap_ = std::max(desired, cap_ - (cfg_->downStep > 0 ? cfg_->downStep : 100));
        }
    }
    if (cap_ > 0xFF) cap_ = 0xFF;
    if (cap_ < 0) cap_ = 0;
    return cap_;
}

} // namespace fanpilot
