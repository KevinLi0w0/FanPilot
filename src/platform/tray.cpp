#include "tray.h"

#include <shellapi.h>
#include <cmath>

#include <cstdio>
#include <cstring>

namespace fanpilot {
namespace tray {

static HWND    g_hwnd = nullptr;
static HINSTANCE g_inst = nullptr;
static HICON   g_icon = nullptr;
static bool    g_added = false;
static bool    g_autoChecked = false;

static const UINT kIconId = 1;

// 画一个风扇图标（32x32 BGRA，4 叶片 + 中心轴 + 外圈），按温度上色
static HICON makeIcon(int temp) {
    const int S = 32;
    BITMAPV5HEADER bi;
    memset(&bi, 0, sizeof(bi));
    bi.bV5Size = sizeof(BITMAPV5HEADER);
    bi.bV5Width = S;
    bi.bV5Height = -S;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask   = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask  = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC hdc = ::GetDC(nullptr);
    HBITMAP color = ::CreateDIBSection(hdc, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ::ReleaseDC(nullptr, hdc);
    if (!color || !bits) return ::LoadIconW(nullptr, IDI_APPLICATION);

    unsigned char* px = (unsigned char*)bits;
    memset(px, 0, (size_t)S * S * 4);

    // 温度分档：绿 <65 / 黄 65~75 / 红 >75 / 青（未知）
    unsigned char r = 34, g = 211, b = 238;
    if (temp >= 0) {
        if (temp > 75)       { r = 248; g = 113; b = 113; }
        else if (temp >= 65) { r = 251; g = 191; b = 36; }
        else                 { r = 52;  g = 211; b = 153; }
    }

    const float cx = S * 0.5f, cy = S * 0.5f;
    const float R  = S * 0.47f;

    for (int y = 0; y < S; y++) {
        for (int x = 0; x < S; x++) {
            float ring = 0.0f, blade = 0.0f, hub = 0.0f;
            for (int sy = 0; sy < 2; sy++) {
                for (int sx = 0; sx < 2; sx++) {
                    float qx = (float)x + 0.25f + sx * 0.5f;
                    float qy = (float)y + 0.25f + sy * 0.5f;
                    float dx = qx - cx, dy = qy - cy;
                    float d = sqrtf(dx * dx + dy * dy) / R;
                    if (d > 1.02f) continue;
                    if (d > 0.84f) { ring += 1.0f; continue; }
                    if (d < 0.20f) { hub += 1.0f; continue; }
                    bool hit = false;
                    for (int i = 0; i < 4; i++) {
                        float ang = (float)i * 1.5707963f + 0.38f;
                        float ca = cosf(ang), sa = sinf(ang);
                        float lx =  ca * dx + sa * dy;
                        float ly = -sa * dx + ca * dy;
                        float ex = (lx - 0.46f * R) / (0.42f * R);
                        float ey = ly / (0.19f * R);
                        if (ex * ex + ey * ey <= 1.0f) { hit = true; break; }
                    }
                    if (hit) blade += 1.0f;
                }
            }
            const float n = 4.0f;
            float aRing = ring / n, aBlade = blade / n, aHub = hub / n;
            float a = aRing + aBlade + aHub;
            if (a <= 0.0f) continue;
            if (a > 1.0f) a = 1.0f;

            unsigned char cr, cg, cb;
            if (aHub >= aRing && aHub >= aBlade) { cr = 14; cg = 17; cb = 22; }
            else                                 { cr = r;  cg = g;  cb = b; }

            size_t o = ((size_t)y * S + x) * 4;
            px[o + 0] = cb;
            px[o + 1] = cg;
            px[o + 2] = cr;
            px[o + 3] = (unsigned char)(255.0f * a);
        }
    }

    HBITMAP mask = ::CreateBitmap(S, S, 1, 1, nullptr);
    ICONINFO ii;
    memset(&ii, 0, sizeof(ii));
    ii.fIcon = TRUE;
    ii.hbmColor = color;
    ii.hbmMask = mask;
    HICON icon = ::CreateIconIndirect(&ii);
    ::DeleteObject(color);
    ::DeleteObject(mask);
    return icon ? icon : ::LoadIconW(nullptr, IDI_APPLICATION);
}
static void fillMenu(HMENU m) {
    ::AppendMenuW(m, MF_STRING, CMD_SHOW, L"显示主界面");
    ::AppendMenuW(m, MF_SEPARATOR, 0, nullptr);

    HMENU modes = ::CreatePopupMenu();
    ::AppendMenuW(modes, MF_STRING, CMD_MODE_CURVE,    L"曲线模式");
    ::AppendMenuW(modes, MF_STRING, CMD_MODE_MANUAL33, L"手动 33%");
    ::AppendMenuW(modes, MF_STRING, CMD_MODE_MANUAL50, L"手动 50%");
    ::AppendMenuW(modes, MF_STRING, CMD_MODE_MANUAL75, L"手动 75%");
    ::AppendMenuW(modes, MF_STRING, CMD_MODE_FULL,     L"全速（不限制）");
    ::AppendMenuW(modes, MF_STRING, CMD_MODE_PAUSE,    L"暂停（保持当前）");
    ::AppendMenuW(m, MF_POPUP, (UINT_PTR)modes, L"模式");

    ::AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(m, MF_STRING, CMD_REVERT_EXIT, L"恢复原厂并退出");
    ::AppendMenuW(m, MF_STRING, CMD_EXIT, L"退出");
}

bool init(HWND hwnd, HINSTANCE inst, const wchar_t* tip, int tempForColor) {
    g_hwnd = hwnd;
    g_inst = inst;
    g_icon = makeIcon(tempForColor);

    NOTIFYICONDATAW nid;
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = kIconId;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_TRAY;
    nid.hIcon = g_icon;
    if (tip) wcsncpy_s(nid.szTip, tip, _TRUNCATE);
    if (!::Shell_NotifyIconW(NIM_ADD, &nid)) {
        LogLine("托盘: 添加图标失败");
        return false;
    }
    nid.uVersion = NOTIFYICON_VERSION_4;
    ::Shell_NotifyIconW(NIM_SETVERSION, &nid);
    g_added = true;
    LogLine("托盘: 图标已添加");
    return true;
}

void shutdown() {
    if (g_added) {
        NOTIFYICONDATAW nid;
        memset(&nid, 0, sizeof(nid));
        nid.cbSize = sizeof(nid);
        nid.hWnd = g_hwnd;
        nid.uID = kIconId;
        ::Shell_NotifyIconW(NIM_DELETE, &nid);
        g_added = false;
    }
    if (g_icon) { ::DestroyIcon(g_icon); g_icon = nullptr; }
}

void update(const wchar_t* tip, int tempForColor) {
    if (!g_added) return;
    NOTIFYICONDATAW nid;
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_hwnd;
    nid.uID = kIconId;
    nid.uFlags = NIF_TIP;
    if (tip) wcsncpy_s(nid.szTip, tip, _TRUNCATE);

    static int lastTemp = -1000;
    if (tempForColor != lastTemp) {
        HICON ni = makeIcon(tempForColor);
        if (ni) {
            if (g_icon) ::DestroyIcon(g_icon);
            g_icon = ni;
            nid.uFlags |= NIF_ICON;
            nid.hIcon = g_icon;
        }
        lastTemp = tempForColor;
    }
    ::Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void setAutostartChecked(bool on) { g_autoChecked = on; }

UINT handleMessage(WPARAM /*wParam*/, LPARAM lParam) {
    UINT ev = LOWORD((DWORD)lParam);

    // 左键双击托盘图标 -> 直接打开主界面（不用右键翻菜单）
    if (ev == WM_LBUTTONDBLCLK) return CMD_SHOW;

    if (ev != WM_RBUTTONUP && ev != WM_CONTEXTMENU) return 0;

    HMENU m = ::CreatePopupMenu();
    fillMenu(m);
    if (g_autoChecked) ::CheckMenuItem(m, CMD_SHOW, MF_BYCOMMAND | MF_CHECKED);

    POINT pt;
    ::GetCursorPos(&pt);
    ::SetForegroundWindow(g_hwnd);
    UINT cmd = ::TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_hwnd, nullptr);
    ::PostMessageW(g_hwnd, WM_NULL, 0, 0);
    ::DestroyMenu(m);
    return cmd;
}

} // namespace tray
} // namespace fanpilot
