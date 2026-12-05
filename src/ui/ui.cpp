#include "ui.h"

#include "imgui.h"

#ifndef IM_PI
#define IM_PI 3.14159265358979323846f
#endif
#include "../platform/autostart.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace fanpilot {
namespace {

// ------------------------------------------------------------------ 缩放
float g_s = 1.0f;                       // DPI 缩放系数（96dpi = 1.0）
inline float S(float v) { return v * g_s; }

// ------------------------------------------------------------------ 颜色 token
ImU32 C(UINT32 rgb, float a = 1.0f) {
    return IM_COL32((int)((rgb >> 16) & 0xFF), (int)((rgb >> 8) & 0xFF), (int)(rgb & 0xFF),
                    (int)(a * 255.0f + 0.5f));
}

const ImU32 kBgBase   = C(0x0E1116);
const ImU32 kBgCard   = C(0x161B22);
const ImU32 kLine     = C(0x2A313A);
const ImU32 kLineSoft = C(0x2A313A, 0.55f);
const ImU32 kText     = C(0xE6EDF3);
const ImU32 kText2    = C(0x8B949E);
const ImU32 kText3    = C(0x5A6675);
const ImU32 kCpu      = C(0xF59E0B);
const ImU32 kGpu      = C(0xA78BFA);
const ImU32 kAccent   = C(0x22D3EE);
const ImU32 kOk       = C(0x34D399);
const ImU32 kWarn     = C(0xFBBF24);
const ImU32 kDanger   = C(0xF87171);

ImFont* f13 = nullptr;
ImFont* f15 = nullptr;
ImFont* f17 = nullptr;
ImFont* f34 = nullptr;

HWND g_hwnd = nullptr;

inline float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
inline float mymin(float a, float b) { return a < b ? a : b; }
inline float mymax(float a, float b) { return a > b ? a : b; }
inline ImVec2 V2(float x, float y) { return ImVec2(x, y); }

ImFont* fontOr(ImFont* f, ImFont* fallback) { return f ? f : fallback; }

// ------------------------------------------------------------------ 字体
// 只烘焙 UI 真正用到的字形：中文字体 atlas 从几千万像素降到几十万，
// 常驻内存从 200MB 级降到 40MB 级（本文件由脚本按源码实际用字生成）。
static const char* kUiGlyphs = "°·×—“”…℃←↑→↓≈≤≥█░▓✕、。『』【】一万上下不与且两严个中临为主久义之也乱了于互交享人仅今仍从他代令以们件价任份优会传但低体何余使例供侧便保值偏做停偿像允充先免兜入全共关兵其具内册再写冲决准几出击函分切划则刚创初删判别到制刻前功加务动助势包化区匿十千升单占卡即卸厂历压原去参又及双反发取变口只可台史右叶号各合同名后向否启吵吸员周命和响哨唤器囊回因围固图圆圈在地场块基填增声处备复外多够大失套如始子字存宁它安完官定实客容宽寄对导封射小少尝就尽局展属崩工左己已带帧常平并广序应底度建开异弃式引弹强当录形影径待很律循心必志快态性总恢息悬感慢戏成我或截户所扇手才打托执找把抖折抢护报拆拍拒拖拦拷拼拽拿持按换据捷掉排探接控推提插摄支收改放效数整文斥断新方无日旧时明易映是显普景暂曲更替最有服期未本机权条来松板析果某染查标栏校样核格框档检模横次止正此步每比毫氏求没沿法注活流测消涉混添清温渲游溃源滞满滤演灰点烁烘烧焙然照父片版物状狗率环理生用由画界留略登百的盖盘目直相省看真眠着睡瞬知矩码础硬确碰示神种秒称移程稍稳空窗立端笔符等策签算管系素索紧累红约级纵线组细绕绘给绝统继续绿缓编缩缺网置翻者而联胶能脚自至致舟般色节范菜落蓝藏虽行衡补表被装裸裹要覆见角解计认让记许设访证诊试该语误说请读调谓贝负责败走起超越趋足跑距跟路跳身转轮软轴轻载辅辑输边达过运近返还这进连迟退选递通速逻遍道避部都配采里重量钟钮钳铺销锁错键长门闪闭问间闷阈阻附际降限除隐集零需青静非靠面音项顺须预题颜风驱驻验高鲜黄黑默鼠齐（），：；？";

const ImWchar* cnRanges() {
    static ImVector<ImWchar> ranges;
    if (ranges.empty()) {
        ImFontGlyphRangesBuilder b;
        b.AddRanges(ImGui::GetIO().Fonts->GetGlyphRangesDefault());
        b.AddText(kUiGlyphs);
        b.BuildRanges(&ranges);
    }
    return ranges.Data;
}

ImFont* addFont(const char* path, float px) {
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    cfg.OversampleV = 1;
    cfg.PixelSnapH = true;
    return ImGui::GetIO().Fonts->AddFontFromFileTTF(path, px, &cfg, cnRanges());
}

// ------------------------------------------------------------------ 基础绘制
void drawCard(ImDrawList* dl, ImVec2 p0, ImVec2 p1, ImU32 bg = kBgCard, float round = 10.0f) {
    dl->AddRectFilled(p0, p1, bg, S(round));
    dl->AddRect(p0, p1, kLine, S(round), 0, 1.0f);
}

void drawRing(ImDrawList* dl, ImVec2 c, float r, float thick, float pct, ImU32 colA, ImU32 colB) {
    const float a0 = IM_PI * 0.75f;
    const float sweep = IM_PI * 1.5f;
    dl->PathClear();
    dl->PathArcTo(c, r, a0, a0 + sweep, 64);
    dl->PathStroke(C(0xFFFFFF, 0.07f), 0, thick);

    if (pct <= 0.001f) return;
    if (pct > 1.0f) pct = 1.0f;
    const int seg = 48;
    ImVec2 prev(c.x + cosf(a0) * r, c.y + sinf(a0) * r);
    for (int i = 1; i <= seg; i++) {
        float t = (float)i / seg;
        bool done = (t >= pct);
        if (done) t = pct;
        float ang = a0 + sweep * t;
        ImVec2 cur(c.x + cosf(ang) * r, c.y + sinf(ang) * r);
        float m = t;
        float cr = ((colA >> 0) & 0xFF) * (1 - m) + ((colB >> 0) & 0xFF) * m;
        float cg = ((colA >> 8) & 0xFF) * (1 - m) + ((colB >> 8) & 0xFF) * m;
        float cb = ((colA >> 16) & 0xFF) * (1 - m) + ((colB >> 16) & 0xFF) * m;
        dl->AddLine(prev, cur, IM_COL32((int)cr, (int)cg, (int)cb, 255), thick);
        prev = cur;
        if (done) break;
    }
    float angEnd = a0 + sweep * pct;
    dl->AddCircleFilled(V2(c.x + cosf(angEnd) * r, c.y + sinf(angEnd) * r), thick * 0.5f, colB);
}

void drawBar(ImDrawList* dl, ImVec2 p0, ImVec2 p1, float pct, ImU32 col) {
    float r = (p1.y - p0.y) * 0.5f;
    dl->AddRectFilled(p0, p1, C(0xFFFFFF, 0.06f), r);
    if (pct <= 0.0f) return;
    if (pct > 1.0f) pct = 1.0f;
    float w = (p1.x - p0.x) * pct;
    if (w < (p1.y - p0.y)) w = (p1.y - p0.y);
    dl->AddRectFilled(p0, V2(p0.x + w, p1.y), col, r);
}



// ------------------------------------------------------------------ 曲线编辑器
struct CurveGeom {
    ImVec2 p0, sz;
    float xOf(double t) const { return p0.x + (float)(t / 100.0) * sz.x; }
    float yOf(int p)    const { return p0.y + (1.0f - (float)p / 100.0f) * sz.y; }
    double tAt(float px) const { return clampf((px - p0.x) / sz.x, 0.0f, 1.0f) * 100.0; }
    int pAt(float py) const {
        float v = (1.0f - (py - p0.y) / sz.y) * 100.0f;
        int iv = (int)std::lround(v);
        return iv < 0 ? 0 : (iv > 100 ? 100 : iv);
    }
};

int insertPoint(Curve& c, double t, int p) {
    if ((int)c.pts.size() >= 21) return -1;
    // 吸附到 5°C 网格
    t = std::round(t / 5.0) * 5.0;
    if (t < 0) t = 0;
    if (t > 100) t = 100;
    for (size_t i = 0; i < c.pts.size(); i++) {
        if (std::fabs(c.pts[i].t - t) < 5.0) return -1;
    }
    CurvePoint np;
    np.t = t;
    np.p = p;
    c.pts.push_back(np);
    c.normalize();
    for (size_t i = 0; i < c.pts.size(); i++) {
        if (std::fabs(c.pts[i].t - t) < 0.001) return (int)i;
    }
    return -1;
}

// 曲线编辑器：横轴固定 0/5/.../100（21 点），只调纵轴转速。
// 交互：拖点（整组同步）/ 框选 / Shift 点选 / 键盘 + - 调 5%
void drawCurveEditor(AppState& st, ImVec2 p0, ImVec2 sz) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    CurveGeom g;
    g.p0 = p0;
    g.sz = sz;
    Curve& cv = st.cfg.curve;

    // 强制成 21 点（每 5°C 一个），旧配置自动重采样
    if ((int)cv.pts.size() != 21) {
        Curve nc;
        for (int i = 0; i < 21; i++) {
            CurvePoint p;
            p.t = (double)(i * 5);
            p.p = cv.eval((double)(i * 5));
            nc.pts.push_back(p);
        }
        cv = nc;
    }

    ImVec2 p1(p0.x + sz.x, p0.y + sz.y);
    dl->AddRectFilled(p0, p1, C(0x0B0E13), S(8.0f));
    dl->AddRect(p0, p1, kLine, S(8.0f), 0, 1.0f);

    ImFont* af = fontOr(f13, ImGui::GetFont());

    // 网格
    for (int i = 0; i <= 20; i++) {
        int deg = i * 5;
        float x = g.xOf((double)deg);
        bool major = (deg % 20 == 0);
        dl->AddLine(V2(x, p0.y), V2(x, p1.y), major ? kLineSoft : C(0xFFFFFF, 0.045f), 1.0f);
        if (major) {
            char b[8];
            snprintf(b, sizeof(b), "%d", deg);
            ImVec2 ts = af->CalcTextSizeA(af->FontSize, FLT_MAX, 0, b);
            dl->AddText(af, af->FontSize, V2(x - ts.x * 0.5f, p1.y + S(3)), kText3, b);
        }
    }
    for (int p = 0; p <= 100; p += 25) {
        float y = g.yOf(p);
        dl->AddLine(V2(p0.x, y), V2(p1.x, y), kLineSoft, 1.0f);
        char b[8];
        snprintf(b, sizeof(b), "%d", p);
        ImVec2 ts = af->CalcTextSizeA(af->FontSize, FLT_MAX, 0, b);
        dl->AddText(af, af->FontSize, V2(p0.x - S(24) - ts.x, y - ts.y * 0.5f), kText3, b);
    }

    // 轴名称
    {
        const char* ylab = "转速 %";
        const char* xlab = "温度 °C";
        ImVec2 yts = af->CalcTextSizeA(af->FontSize, FLT_MAX, 0, ylab);
        ImVec2 xts = af->CalcTextSizeA(af->FontSize, FLT_MAX, 0, xlab);
        ImVec2 yp(p0.x + S(5), p0.y + S(3));
        dl->AddRectFilled(V2(yp.x - S(3), yp.y - S(1)), V2(yp.x + yts.x + S(3), yp.y + yts.y + S(1)), C(0x0B0E13, 0.82f), S(3));
        dl->AddText(af, af->FontSize, yp, kText3, ylab);
        ImVec2 xp(p1.x - xts.x - S(5), p1.y - xts.y - S(3));
        dl->AddRectFilled(V2(xp.x - S(3), xp.y - S(1)), V2(xp.x + xts.x + S(3), xp.y + xts.y + S(1)), C(0x0B0E13, 0.82f), S(3));
        dl->AddText(af, af->FontSize, xp, kText3, xlab);
    }

    // 硬保护线
    if (st.cfg.maxTemp > 0 && st.cfg.maxTemp < 100) {
        float hx = g.xOf((double)st.cfg.maxTemp);
        for (float y = p0.y; y < p1.y; y += S(6.0f)) {
            float y2 = y + S(3.0f);
            if (y2 > p1.y) y2 = p1.y;
            dl->AddLine(V2(hx, y), V2(hx, y2), C(0xF87171, 0.45f), 1.0f);
        }
        dl->AddText(af, af->FontSize * 0.92f, V2(hx + S(3), p0.y + S(1)), C(0xF87171, 0.75f), "硬保护");
    }

    // 曲线填充 + 折线
    float base = p1.y;
    for (int i = 0; i + 1 < 21; i++) {
        float x1 = g.xOf(cv.pts[i].t), y1 = g.yOf(cv.pts[i].p);
        float x2 = g.xOf(cv.pts[i + 1].t), y2 = g.yOf(cv.pts[i + 1].p);
        dl->AddQuadFilled(V2(x1, y1), V2(x2, y2), V2(x2, base), V2(x1, base), C(0x22D3EE, 0.09f));
    }
    for (int i = 0; i + 1 < 21; i++) {
        float x1 = g.xOf(cv.pts[i].t), y1 = g.yOf(cv.pts[i].p);
        float x2 = g.xOf(cv.pts[i + 1].t), y2 = g.yOf(cv.pts[i + 1].p);
        bool beyond = (cv.pts[i].t >= st.cfg.maxTemp);
        float m = (float)(cv.pts[i].t / 100.0);
        ImU32 col = beyond ? C(0x22D3EE, 0.28f)
                           : IM_COL32((int)(0x22 + (0x34 - 0x22) * m),
                                      (int)(0xD3 + (0xD3 - 0xD3) * m),
                                      (int)(0xEE + (0x99 - 0xEE) * m), 255);
        dl->AddLine(V2(x1, y1), V2(x2, y2), col, S(2.5f));
    }

    // ---------------- 交互 ----------------
    ImGui::SetCursorScreenPos(p0);
    ImGui::InvisibleButton("##curve", sz);
    bool hovered = ImGui::IsItemHovered();
    ImVec2 m = ImGui::GetIO().MousePos;
    bool shift = ImGui::GetIO().KeyShift || ImGui::GetIO().KeyCtrl;

    // 命中的点
    int hot = -1;
    for (int i = 0; i < 21; i++) {
        ImVec2 pt(g.xOf(cv.pts[i].t), g.yOf(cv.pts[i].p));
        float d = sqrtf((pt.x - m.x) * (pt.x - m.x) + (pt.y - m.y) * (pt.y - m.y));
        if (d < S(9.0f)) { hot = i; break; }
    }

    auto saveCurve = [&]() {
        std::string err;
        st.cfg.save(&err);
        st.curveDirty = false;
        st.pushToService();   // 关键：立刻把新曲线推给后台服务，否则服务要等下次启动才生效
    };

    // 点击开始
    if (hovered && ImGui::IsMouseClicked(0)) {
        if (hot >= 0) {
            if (shift) {
                st.curveSel[hot] = !st.curveSel[hot];
            } else {
                if (!st.curveSel[hot]) {
                    for (int i = 0; i < 21; i++) st.curveSel[i] = false;
                    st.curveSel[hot] = true;
                }
                st.curveDragIdx = hot;
                st.curveDragY0 = g.pAt(m.y);
                for (int i = 0; i < 21; i++) st.curveDragBase[i] = cv.pts[i].p;
            }
        } else {
            st.boxSel = true;
            st.boxX0 = st.boxX1 = m.x;
            st.boxY0 = st.boxY1 = m.y;
            if (!shift) { for (int i = 0; i < 21; i++) st.curveSel[i] = false; }
        }
    }

    // 框选
    if (st.boxSel) {
        st.boxX1 = m.x;
        st.boxY1 = m.y;
        if (ImGui::IsMouseReleased(0)) {
            float x0 = mymin(st.boxX0, st.boxX1), x1 = mymax(st.boxX0, st.boxX1);
            float y0 = mymin(st.boxY0, st.boxY1), y1 = mymax(st.boxY0, st.boxY1);
            int n = 0;
            for (int i = 0; i < 21; i++) {
                ImVec2 pt(g.xOf(cv.pts[i].t), g.yOf(cv.pts[i].p));
                if (pt.x >= x0 && pt.x <= x1 && pt.y >= y0 && pt.y <= y1) {
                    st.curveSel[i] = true;
                    n++;
                }
            }
            st.boxSel = false;
            if (n > 0) {
                char b[64];
                snprintf(b, sizeof(b), "已选中 %d 个端点", n);
                st.toastMsg(b);
            }
        }
    }

    // 拖动：选中的点整组同步
    if (st.curveDragIdx >= 0) {
        if (ImGui::IsMouseDown(0)) {
            int cur = g.pAt(m.y);
            int delta = cur - st.curveDragY0;
            for (int i = 0; i < 21; i++) {
                if (!st.curveSel[i]) continue;
                int v = st.curveDragBase[i] + delta;
                if (v < 0) v = 0;
                if (v > 100) v = 100;
                cv.pts[i].p = v;
            }
            st.curveDirty = true;
        } else {
            st.curveDragIdx = -1;
            if (st.curveDirty) saveCurve();
        }
    }

    // 键盘 +/- 调整选中点 5%（也在悬停时对单选生效）
    auto adjustSel = [&](int d) {
        int n = 0;
        for (int i = 0; i < 21; i++) {
            if (!st.curveSel[i]) continue;
            int v = cv.pts[i].p + d;
            if (v < 0) v = 0;
            if (v > 100) v = 100;
            cv.pts[i].p = v;
            n++;
        }
        if (n > 0) {
            st.curveDirty = true;
            char b[64];
            snprintf(b, sizeof(b), "选中 %d 点 %+d%%", n, d);
            st.toastMsg(b);
            saveCurve();
        }
    };
    if (hovered) {
        if (ImGui::IsKeyPressed(ImGuiKey_Equal, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadAdd, false)) adjustSel(+5);
        if (ImGui::IsKeyPressed(ImGuiKey_Minus, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadSubtract, false)) adjustSel(-5);
    }

    // 框选矩形
    if (st.boxSel) {
        dl->AddRectFilled(V2(mymin(st.boxX0, st.boxX1), mymin(st.boxY0, st.boxY1)),
                          V2(mymax(st.boxX0, st.boxX1), mymax(st.boxY0, st.boxY1)),
                          C(0x22D3EE, 0.12f));
        dl->AddRect(V2(mymin(st.boxX0, st.boxX1), mymin(st.boxY0, st.boxY1)),
                    V2(mymax(st.boxX0, st.boxX1), mymax(st.boxY0, st.boxY1)),
                    C(0x22D3EE, 0.55f), 0, 0, 1.0f);
    }

    // 绘制 21 个点
    for (int i = 0; i < 21; i++) {
        ImVec2 pt(g.xOf(cv.pts[i].t), g.yOf(cv.pts[i].p));
        bool sel = st.curveSel[i];
        bool isHot = ((i == hot) && hovered) || (i == st.curveDragIdx);
        float r = sel ? S(4.6f) : S(3.4f);
        if (isHot) r += S(1.2f);
        dl->AddCircleFilled(pt, r + S(1.4f), C(0x0B0E13));
        dl->AddCircleFilled(pt, r, sel ? kAccent : C(0xE6EDF3));
        if (sel) dl->AddCircle(pt, r + S(3.0f), C(0x22D3EE, 0.55f), 0, S(1.2f));
    }

    // 当前温度游标
    if (st.tempUsed > 0) {
        double tt = st.tempUsed > 100 ? 100 : st.tempUsed;
        float cx = g.xOf(tt);
        dl->AddLine(V2(cx, p0.y), V2(cx, p1.y), C(0x22D3EE, 0.5f), 1.5f);
        int cp = cv.eval(tt);
        float cy = g.yOf(cp);
        dl->AddCircleFilled(V2(cx, cy), S(6.0f), C(0x22D3EE, 0.22f));
        dl->AddCircleFilled(V2(cx, cy), S(3.6f), kAccent);

        char b[64];
        snprintf(b, sizeof(b), "%.0f°C → %d%%", tt, cp);
        ImVec2 ts = af->CalcTextSizeA(af->FontSize, FLT_MAX, 0, b);
        float bx = cx + S(8);
        if (bx + ts.x + S(12) > p1.x) bx = cx - ts.x - S(20);
        float byy = cy - S(24);
        if (byy < p0.y) byy = p0.y + S(2);
        dl->AddRectFilled(V2(bx, byy), V2(bx + ts.x + S(10), byy + ts.y + S(4)), C(0x0B0E13, 0.92f), S(4));
        dl->AddText(af, af->FontSize, V2(bx + S(5), byy + S(2)), kAccent, b);
    }

    // 悬停在某个点上：显示该点数值
    if (hovered && hot >= 0) {
        ImVec2 pt(g.xOf(cv.pts[hot].t), g.yOf(cv.pts[hot].p));
        char b[64];
        snprintf(b, sizeof(b), "%d°C → %d%%", (int)std::lround(cv.pts[hot].t), cv.pts[hot].p);
        ImVec2 ts = af->CalcTextSizeA(af->FontSize, FLT_MAX, 0, b);
        float bx = pt.x - ts.x * 0.5f;
        float byy = pt.y - ts.y - S(14);
        if (byy < p0.y) byy = pt.y + S(12);
        if (bx < p0.x) bx = p0.x;
        if (bx + ts.x > p1.x) bx = p1.x - ts.x;
        dl->AddRectFilled(V2(bx - S(5), byy - S(2)), V2(bx + ts.x + S(5), byy + ts.y + S(2)),
                          C(0x22D3EE, 0.90f), S(4));
        dl->AddText(af, af->FontSize, V2(bx, byy), C(0x0B0E13), b);
    }
}
// ------------------------------------------------------------------ 趋势图
void drawTrend(AppState& st, ImVec2 p0, ImVec2 sz) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p1(p0.x + sz.x, p0.y + sz.y);
    drawCard(dl, p0, p1, C(0x0D1117), 8.0f);

    const int N = 60;
    if ((int)st.history.size() < 2) {
        ImFont* f = fontOr(f13, ImGui::GetFont());
        dl->AddText(f, f->FontSize, V2(p0.x + S(10), p0.y + sz.y * 0.5f - S(7)), kText3, "等待采样…");
        return;
    }
    auto xAt = [&](int idx) { return p0.x + S(8) + (sz.x - S(16)) * (float)idx / (float)(N - 1); };
    auto yTemp = [&](int temp) {
        float t = clampf((float)temp, 20.0f, 100.0f);
        return p1.y - S(5) - (t - 20.0f) / 80.0f * (sz.y - S(10));
    };
    auto yDuty = [&](int v) {
        return p1.y - S(5) - clampf((float)v, 0.0f, 100.0f) / 100.0f * (sz.y - S(10));
    };

    int base = (int)st.history.size() - N;
    if (base < 0) base = 0;
    int cnt = (int)st.history.size() - base;

    for (int pass = 0; pass < 2; pass++) {
        std::vector<ImVec2> line;
        for (int i = 0; i < cnt; i++) {
            const Sample& s = st.history[(size_t)(base + i)];
            int v = pass == 0 ? s.cpuT : s.gpuT;
            if (v <= 0) continue;
            line.push_back(V2(xAt(i), yTemp(v)));
        }
        if (line.size() >= 2)
            dl->AddPolyline(line.data(), (int)line.size(), pass == 0 ? kCpu : kGpu, 0, S(1.8f));
    }
    for (int pass = 0; pass < 2; pass++) {
        std::vector<ImVec2> line;
        for (int i = 0; i < cnt; i++) {
            const Sample& s = st.history[(size_t)(base + i)];
            int v = pass == 0 ? s.dutyC : s.dutyG;
            if (v < 0) continue;
            line.push_back(V2(xAt(i), yDuty(v)));
        }
        if (line.size() >= 2)
            dl->AddPolyline(line.data(), (int)line.size(),
                            pass == 0 ? C(0x22D3EE, 0.55f) : C(0xA78BFA, 0.55f), 0, S(1.2f));
    }

    ImFont* f = fontOr(f13, ImGui::GetFont());
    dl->AddText(f, f->FontSize * 0.92f, V2(p0.x + S(8), p0.y + S(3)), kText3, "60 秒趋势");
}

// ------------------------------------------------------------------ 状态胶囊
void drawStatusPill(AppState& st, ImVec2 p) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const char* t = "曲线运行中";
    ImU32 col = kOk;
    if (!st.ecOk)                     { t = "EC 未连接"; col = kDanger; }
    else if (st.hardActive)           { t = "硬保护";   col = kWarn; }
    else if (st.cfg.mode == Mode::Manual)    { t = "手动";   col = kAccent; }
    else if (st.cfg.mode == Mode::FullSpeed) { t = "全速";   col = kGpu; }
    else if (st.cfg.mode == Mode::Paused)    { t = "已暂停"; col = kText2; }

    ImFont* f = fontOr(f13, ImGui::GetFont());
    ImVec2 ts = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, t);
    float w = ts.x + S(30), h = S(22);
    dl->AddRectFilled(p, V2(p.x + w, p.y + h), C(0xFFFFFF, 0.05f), h * 0.5f);
    dl->AddCircleFilled(V2(p.x + S(11), p.y + h * 0.5f), S(3.2f), col);
    dl->AddText(f, f->FontSize, V2(p.x + S(20), p.y + (h - ts.y) * 0.5f), col, t);
}

// ------------------------------------------------------------------ 卡片
void renderTempCard(const char* label, int temp, int cap, ImU32 accent, ImVec2 p0, ImVec2 p1,
                    int boardTemp = -1, bool boardUsed = false) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    drawCard(dl, p0, p1);

    ImVec2 c((p0.x + p1.x) * 0.5f, p0.y + (p1.y - p0.y) * 0.46f);
    float r = S(39.0f);
    float pct = (temp > 0) ? clampf((temp - 20.0f) / 80.0f, 0.0f, 1.0f) : 0.0f;
    drawRing(dl, c, r, S(7.5f), pct, accent, accent);

    char b[32];
    if (temp > 0) snprintf(b, sizeof(b), "%d", temp);
    else          snprintf(b, sizeof(b), "--");

    ImFont* bf = fontOr(f34, ImGui::GetFont());
    ImVec2 ts = bf->CalcTextSizeA(bf->FontSize, FLT_MAX, 0, b);
    dl->AddText(bf, bf->FontSize, V2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f), kText, b);

    ImFont* sf = fontOr(f13, ImGui::GetFont());
    dl->AddText(sf, sf->FontSize * 0.9f, V2(c.x + ts.x * 0.5f + S(1), c.y - S(2)), kText2, "C");

    ImFont* lf = fontOr(f15, ImGui::GetFont());
    dl->AddText(lf, lf->FontSize, V2(p0.x + S(13), p0.y + S(9)), accent, label);

    // 主板/供电区温度（EC 0x59）：大热容慢速传感器，正常时仅作参考，
    // 超过介入阈值真正参与控制后换成警示色并加 ▲。
    if (boardTemp > 0) {
        char bb[48];
        snprintf(bb, sizeof(bb), "主板 %d°C%s", boardTemp, boardUsed ? " ▲" : "");
        ImVec2 bs = sf->CalcTextSizeA(sf->FontSize, FLT_MAX, 0, bb);
        dl->AddText(sf, sf->FontSize, V2(p1.x - bs.x - S(13), p0.y + S(11)),
                    boardUsed ? kWarn : kText3, bb);
    }

    char sub[64];
    if (cap == 0xFF)      snprintf(sub, sizeof(sub), "上限 不限制");
    else if (cap >= 0)    snprintf(sub, sizeof(sub), "上限 %d%%", cap);
    else                  snprintf(sub, sizeof(sub), "上限 --");
    dl->AddText(sf, sf->FontSize, V2(p0.x + S(13), p1.y - sf->FontSize - S(6)), kText2, sub);
}

void renderFanCard(AppState& st, ImVec2 p0, ImVec2 p1) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    drawCard(dl, p0, p1);

    ImFont* lf = fontOr(f15, ImGui::GetFont());
    ImFont* sf = fontOr(f13, ImGui::GetFont());
    dl->AddText(lf, lf->FontSize, V2(p0.x + S(14), p0.y + S(8)), kText2, "风扇实际占空比");

    char b[96];
    const char* tgt = (st.targetCap == 0xFF) ? "不限制"
                      : (st.targetCap >= 0 ? nullptr : nullptr);
    if (st.writtenCap == 0xFF) {
        snprintf(b, sizeof(b), "写入上限 不限制");
    } else if (st.targetCap == 0xFF) {
        snprintf(b, sizeof(b), "目标 不限制 / 已写 %d%%", st.writtenCap);
    } else if (st.targetCap >= 0 && st.writtenCap >= 0) {
        if (st.writeFails > 0)
            snprintf(b, sizeof(b), "目标 %d%% / 已写 %d%%（失败 %d）", st.targetCap, st.writtenCap, st.writeFails);
        else if (st.targetCap != st.writtenCap)
            snprintf(b, sizeof(b), "目标 %d%% → 写入中 %d%%", st.targetCap, st.writtenCap);
        else
            snprintf(b, sizeof(b), "写入上限 %d%%", st.writtenCap);
    } else if (st.writtenCap >= 0) {
        snprintf(b, sizeof(b), "写入上限 %d%%", st.writtenCap);
    } else {
        snprintf(b, sizeof(b), "写入上限 --");
    }
    (void)tgt;
    ImVec2 ts = sf->CalcTextSizeA(sf->FontSize, FLT_MAX, 0, b);
    dl->AddText(sf, sf->FontSize, V2(p1.x - ts.x - S(14), p0.y + S(9)), kAccent, b);

    struct Row { const char* name; int v; ImU32 col; };
    Row rows[2] = {{"CPU", st.dutyC, kCpu}, {"GPU", st.dutyG, kGpu}};
    float rowH = (p1.y - p0.y) * 0.30f;
    for (int i = 0; i < 2; i++) {
        float y = p0.y + (p1.y - p0.y) * (0.36f + 0.28f * i);
        dl->AddText(sf, sf->FontSize, V2(p0.x + S(14), y), rows[i].col, rows[i].name);
        ImVec2 b0(p0.x + S(46), y + S(1));
        ImVec2 b1(p1.x - S(66), y + S(14));
        float pct = rows[i].v >= 0 ? clampf((float)rows[i].v / 100.0f, 0.0f, 1.0f) : 0.0f;
        drawBar(dl, b0, b1, pct, rows[i].col);

        char vb[32];
        if (rows[i].v >= 0) snprintf(vb, sizeof(vb), "%3d%%", rows[i].v);
        else                snprintf(vb, sizeof(vb), "  --");
        ImFont* nf = fontOr(f17, ImGui::GetFont());
        dl->AddText(nf, nf->FontSize, V2(p1.x - S(58), y - S(2)), kText, vb);
        (void)rowH;
    }

    const char* hint = "";
    ImU32 hcol = kWarn;
    if (!st.ecOk) hint = "EC 未连接";
    else if (st.cfg.mode == Mode::Paused) hint = "已暂停：保持当前上限";
    else if (st.cfg.mode == Mode::FullSpeed) hint = "全速：0xFF，交给 EC 自管";
    else if (st.hardActive) hint = "硬保护：温度过高，已放开";
    else if (st.gpuTakenOver) hint = "GPU 风扇被其他程序接管（MSI Afterburner？）";
    if (hint[0]) {
        if (!st.ecOk) hcol = kDanger;
        else if (!st.hardActive) hcol = kText3;
        dl->AddText(sf, sf->FontSize * 0.92f, V2(p0.x + S(14), p1.y - sf->FontSize - S(5)), hcol, hint);
    }

    // 非管理员：右下角一个直接提权的按钮（完整原因在日志和 tooltip 里）
    if (!st.ecOk) {
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, S(6.0f));
        ImGui::PushStyleColor(ImGuiCol_Button, C(0x22D3EE, 0.20f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, C(0x22D3EE, 0.34f));
        ImGui::PushStyleColor(ImGuiCol_Text, kAccent);
        ImGui::SetCursorScreenPos(V2(p1.x - S(124), p1.y - S(30)));
        if (ImGui::Button("以管理员重启", V2(S(110), S(24)))) st.wantElevate = true;
        if (ImGui::IsItemHovered() && !st.ecErr.empty()) ImGui::SetTooltip("%s", st.ecErr.c_str());
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar();
    }
}

// ------------------------------------------------------------------ 标题栏
void renderTitleBar(AppState& st, float w, float h) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* tf = fontOr(f17, ImGui::GetFont());
    ImFont* sf = fontOr(f13, ImGui::GetFont());

    dl->AddCircleFilled(V2(S(22), h * 0.5f), S(5.5f), kAccent);
    dl->AddCircle(V2(S(22), h * 0.5f), S(9.0f), C(0x22D3EE, 0.22f), 0, S(1.6f));
    dl->AddText(tf, tf->FontSize, V2(S(36), h * 0.5f - tf->FontSize * 0.5f), kText, "FanPilot");
    dl->AddText(sf, sf->FontSize, V2(S(112), h * 0.5f - sf->FontSize * 0.5f), kText3, "S8D6 · QNLXS");

    drawStatusPill(st, V2(S(198), h * 0.5f - S(11)));

    // 拖动：手动 SetWindowPos。
    // 不能用 ReleaseCapture + SendMessage(WM_NCLBUTTONDOWN)：系统进入移动循环后
    // ImGui 收不到鼠标松开事件，标题栏 InvisibleButton 会永远处于 active 状态，
    // 把最小化/关闭按钮的点击全吃掉（这就是"按钮有时点不动"的原因）。
    ImGui::SetCursorScreenPos(V2(0, 0));
    ImGui::InvisibleButton("##title", V2(w - S(92), h));
    {
        static POINT s_cursor = {0, 0};
        static RECT  s_rect = {0, 0, 0, 0};
        static bool  s_dragging = false;

        if (ImGui::IsItemActivated()) {
            ::GetCursorPos(&s_cursor);
            ::GetWindowRect(g_hwnd, &s_rect);
            s_dragging = true;
        }
        if (s_dragging) {
            if (ImGui::IsMouseDown(0)) {
                POINT cur;
                ::GetCursorPos(&cur);
                int nx = s_rect.left + (cur.x - s_cursor.x);
                int ny = s_rect.top + (cur.y - s_cursor.y);
                ::SetWindowPos(g_hwnd, nullptr, nx, ny, 0, 0,
                               SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
            } else {
                s_dragging = false;
            }
        }
    }

    // 右侧按钮
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, S(6.0f));
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, C(0xFFFFFF, 0.08f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, C(0xFFFFFF, 0.16f));
    ImGui::PushStyleColor(ImGuiCol_Text, kText2);
    ImGui::SetCursorScreenPos(V2(w - S(84), (h - S(26)) * 0.5f));
    if (ImGui::Button("—", V2(S(36), S(26)))) ::ShowWindow(g_hwnd, SW_MINIMIZE);
    ImGui::SameLine(0, S(2));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, C(0xF87171, 0.85f));
    if (ImGui::Button("×", V2(S(36), S(26)))) st.wantHide = true;
    ImGui::PopStyleColor();
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar();

    dl->AddLine(V2(0, h), V2(w, h), kLine, 1.0f);
}

} // namespace

// ------------------------------------------------------------------ 对外
void uiInit(HWND hwnd) {
    g_hwnd = hwnd;

    UINT dpi = 96;
    typedef UINT(WINAPI * PFN_GetDpiForWindow)(HWND);
    HMODULE user32 = ::GetModuleHandleW(L"user32.dll");
    if (user32) {
        PFN_GetDpiForWindow p = (PFN_GetDpiForWindow)::GetProcAddress(user32, "GetDpiForWindow");
        if (p) dpi = p(hwnd);
    }
    float dpiScale = (float)dpi / 96.0f;
    RECT rc = {0, 0, 0, 0};
    ::GetClientRect(hwnd, &rc);
    float fitW = (float)rc.right / 720.0f;
    float fitH = (float)rc.bottom / 500.0f;
    g_s = dpiScale;
    if (fitW < g_s) g_s = fitW;
    if (fitH < g_s) g_s = fitH;
    if (g_s < 0.72f) g_s = 0.72f;
    if (g_s > 2.5f) g_s = 2.5f;
    LogLine("UI: DPI %u (x%.2f) client %ldx%ld fit(x%.2f,x%.2f) -> scale %.2f",
            dpi, dpiScale, rc.right, rc.bottom, fitW, fitH, g_s);

    ImGuiIO& io = ImGui::GetIO();
    // 只用 TTF（ImGui 的 stb_truetype 对 .ttc 集合支持不稳，实测 msyh.ttc 加载失败）
    const char* fonts[] = {
        "C:\\Windows\\Fonts\\Deng.ttf",
        "C:\\Windows\\Fonts\\simhei.ttf",
        "C:\\Windows\\Fonts\\msyh.ttc",
        "C:\\Windows\\Fonts\\simsun.ttc",
    };
    for (const char* p : fonts) {
        if (::GetFileAttributesW(U2W(p).c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        ImFont* test = addFont(p, 15.0f * g_s);
        if (!test) continue;
        f15 = test;
        f13 = addFont(p, 12.5f * g_s);
        f17 = addFont(p, 17.0f * g_s);
        // 大号数字只用 ASCII，省 atlas 空间
        {
            ImFontConfig cfg;
            cfg.OversampleH = 2;
            cfg.OversampleV = 1;
            cfg.PixelSnapH = true;
            f34 = ImGui::GetIO().Fonts->AddFontFromFileTTF(p, 33.0f * g_s, &cfg,
                                                          ImGui::GetIO().Fonts->GetGlyphRangesDefault());
        }
        LogLine("UI: 字体已加载 %s (15px*%.2f)  atlas=%dx%d fonts=%d", p, g_s,
                io.Fonts->TexWidth, io.Fonts->TexHeight, io.Fonts->Fonts.Size);
        break;
    }
    if (!f15) {
        f15 = io.Fonts->AddFontDefault();
        f13 = f17 = f34 = f15;
        LogLine("UI: 中文字体加载失败，回退默认字体");
    }

    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowPadding = ImVec2(S(14), S(10));
    s.FramePadding = ImVec2(S(9), S(6));
    s.ItemSpacing = ImVec2(S(7), S(7));
    s.FrameRounding = S(8.0f);
    s.GrabRounding = S(8.0f);
    s.WindowRounding = S(12.0f);
    s.ChildRounding = S(10.0f);
    s.PopupRounding = S(8.0f);
    s.ScrollbarRounding = S(8.0f);
    s.WindowBorderSize = 0.0f;
    s.FrameBorderSize = 0.0f;

    ImVec4* c = s.Colors;
    c[ImGuiCol_Text]                 = ImVec4(0.90f, 0.93f, 0.95f, 1.0f);
    c[ImGuiCol_TextDisabled]         = ImVec4(0.55f, 0.58f, 0.62f, 1.0f);
    c[ImGuiCol_WindowBg]             = ImVec4(0.055f, 0.067f, 0.086f, 1.00f);
    c[ImGuiCol_ChildBg]              = ImVec4(0.086f, 0.106f, 0.133f, 1.00f);
    c[ImGuiCol_PopupBg]              = ImVec4(0.086f, 0.106f, 0.133f, 0.98f);
    c[ImGuiCol_Border]               = ImVec4(0.165f, 0.192f, 0.227f, 1.00f);
    c[ImGuiCol_FrameBg]              = ImVec4(0.122f, 0.149f, 0.180f, 1.00f);
    c[ImGuiCol_FrameBgHovered]       = ImVec4(0.165f, 0.200f, 0.239f, 1.00f);
    c[ImGuiCol_FrameBgActive]        = ImVec4(0.200f, 0.239f, 0.286f, 1.00f);
    c[ImGuiCol_Button]               = ImVec4(0.122f, 0.149f, 0.180f, 1.00f);
    c[ImGuiCol_ButtonHovered]        = ImVec4(0.180f, 0.216f, 0.259f, 1.00f);
    c[ImGuiCol_ButtonActive]         = ImVec4(0.220f, 0.263f, 0.314f, 1.00f);
    c[ImGuiCol_Header]               = ImVec4(0.122f, 0.149f, 0.180f, 1.00f);
    c[ImGuiCol_HeaderHovered]        = ImVec4(0.180f, 0.216f, 0.259f, 1.00f);
    c[ImGuiCol_HeaderActive]         = ImVec4(0.220f, 0.263f, 0.314f, 1.00f);
    c[ImGuiCol_SliderGrab]           = ImVec4(0.133f, 0.827f, 0.933f, 1.00f);
    c[ImGuiCol_SliderGrabActive]     = ImVec4(0.204f, 0.878f, 0.961f, 1.00f);
    c[ImGuiCol_CheckMark]            = ImVec4(0.133f, 0.827f, 0.933f, 1.00f);
    c[ImGuiCol_Separator]            = ImVec4(0.165f, 0.192f, 0.227f, 1.00f);
    c[ImGuiCol_ScrollbarBg]          = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_ScrollbarGrab]        = ImVec4(0.24f, 0.28f, 0.33f, 1.00f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.30f, 0.35f, 0.41f, 1.00f);
    c[ImGuiCol_ScrollbarGrabActive]  = ImVec4(0.36f, 0.42f, 0.48f, 1.00f);
}

void uiShutdown() {}

bool uiHitTitleBar(int, int y) { return y >= 0 && y < (int)S(44.0f); }

void uiRender(AppState& st) {
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 full = io.DisplaySize;

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(full);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("##root", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    dl->AddRectFilled(wp, V2(wp.x + full.x, wp.y + full.y), kBgBase, S(12.0f));

    const float W = full.x;
    const float H = full.y;
    const float PAD = S(14.0f);
    const float titleH = S(44.0f);

    renderTitleBar(st, W, titleH);

    // ---------------- 卡片区 ----------------
    float y = titleH + S(2);
    float cardH = S(132.0f);
    float tempW = S(168.0f);
    float gap = S(10.0f);
    if (tempW * 2 + gap * 3 + PAD * 2 > W) tempW = (W - PAD * 2 - gap * 3) * 0.24f;

    ImVec2 c0(PAD, y), c1(PAD + tempW, y + cardH);
    ImVec2 c2(PAD + tempW + gap, y), c3(PAD + tempW * 2 + gap * 2, y + cardH);
    ImVec2 c4(PAD + tempW * 2 + gap * 3, y), c5(W - PAD, y + cardH);

    renderTempCard("CPU 温度", st.cpuTemp, st.writtenCap, kCpu, c0, c1, st.boardTemp, st.boardUsed);
    renderTempCard("GPU 温度", st.gpuTemp, st.writtenCap, kGpu, c2, c3);
    renderFanCard(st, c4, c5);

    // ---------------- 曲线区 ----------------
    y += cardH + S(8);
    float bottomH = S(54.0f);
    float trendH = S(76.0f);
    float availH = H - y - bottomH - S(26) - S(22);
    float curveH = availH - trendH - S(16);
    if (curveH < S(96.0f)) curveH = S(96.0f);

    ImFont* tf = fontOr(f17, ImGui::GetFont());
    ImFont* sf = fontOr(f13, ImGui::GetFont());
    dl->AddText(tf, tf->FontSize, V2(PAD + S(2), y), kText, "温度 - 转速曲线");
    {
        char b[80];
        snprintf(b, sizeof(b), "拖点调整 · 框选多个点一起调 · 选中后按 + / - 每次 5%%", st.cfg.minCap, st.cfg.maxTemp);
        dl->AddText(sf, sf->FontSize, V2(PAD + S(170), y + S(3)), kText3, b);
    }

    float curveTop = y + S(24);
    ImVec2 e0(PAD + S(30), curveTop + S(2));
    ImVec2 e1(W - PAD, curveTop + curveH);
    drawCurveEditor(st, e0, V2(e1.x - e0.x, e1.y - e0.y));

    // ---------------- 趋势 ----------------
    float trendTop = curveTop + curveH + S(16);
    drawTrend(st, V2(PAD, trendTop), V2(W - PAD * 2, trendH));

    // ---------------- 底栏 ----------------
    float by = H - bottomH + S(4);
    dl->AddLine(V2(0, by - S(6)), V2(W, by - S(6)), kLine, 1.0f);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, S(8.0f));
    float bx = PAD;
    // 只保留两种：按曲线自动 / 原厂（0xFF 不限制）
    struct MB { const char* t; Mode m; bool isFactory; };
    MB mbs[] = {{"曲线", Mode::Curve, false}, {"原厂", Mode::FullSpeed, true}};
    float mw = S(62.0f), mh = S(27.0f);
    for (int i = 0; i < 2; i++) {
        bool on = (st.cfg.mode == mbs[i].m);
        ImGui::PushStyleColor(ImGuiCol_Button, on ? C(0x22D3EE, 0.18f) : C(0xFFFFFF, 0.05f));
        ImGui::PushStyleColor(ImGuiCol_Text, on ? kAccent : kText2);
        ImGui::SetCursorScreenPos(V2(bx, by + S(2)));
        if (ImGui::Button(mbs[i].t, V2(mw, mh))) {
            st.cfg.mode = mbs[i].m;
            st.ctl.reset();
            st.writtenCap = -1;
            std::string err;
            st.cfg.save(&err);
            st.pushToService();
        }
        ImGui::PopStyleColor(2);
        bx += mw + S(5);
    }

    // 右侧开关
    {
        float cw = S(290);
        ImGui::SetCursorScreenPos(V2(W - PAD - cw, by + S(6)));
        bool autoOn = st.cfg.autostart;
        if (ImGui::Checkbox("开机自启", &autoOn)) {
            st.cfg.autostart = autoOn;
            std::string err;
            if (autoOn) {
                if (autostart::install(&err)) st.toastMsg("已注册开机自启（计划任务静默提权）");
                else st.toastMsg(err.empty() ? "注册开机自启失败" : err, 4000);
            } else {
                if (autostart::remove(&err)) st.toastMsg("已取消开机自启");
                else st.toastMsg("取消开机自启失败（可能未安装）", 3000);
            }
            st.cfg.save(&err);
        }
        ImGui::SameLine(0, S(14));
        ImGui::Checkbox("最小化到托盘", &st.cfg.minimizeToTray);
    }

    // toast
    if (st.toastActive()) {
        ImFont* f = fontOr(f15, ImGui::GetFont());
        ImVec2 ts = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, st.toast.c_str());
        float tw = ts.x + S(26), th = S(34);
        ImVec2 tp(W * 0.5f - tw * 0.5f, H - S(104));
        dl->AddRectFilled(tp, V2(tp.x + tw, tp.y + th), C(0x1F262E, 0.97f), S(8.0f));
        dl->AddRect(tp, V2(tp.x + tw, tp.y + th), C(0x22D3EE, 0.35f), S(8.0f), 0, 1.0f);
        dl->AddText(f, f->FontSize, V2(tp.x + S(13), tp.y + (th - ts.y) * 0.5f), kText, st.toast.c_str());
    }

    ImGui::PopStyleVar();
    ImGui::End();
}

} // namespace fanpilot
