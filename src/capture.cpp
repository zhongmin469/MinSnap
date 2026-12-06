// 抓屏：每个显示器一份 32 位 DIB，一次冻结全部画面
#include "app.h"
#include <algorithm>

std::vector<MonitorGrab> g_mons;
RECT g_vrect{};
bool g_overlayOpen = false;

static BOOL CALLBACK EnumProc(HMONITOR hmon, HDC, LPRECT, LPARAM)
{
    MONITORINFO mi{ sizeof(mi) };
    if (!GetMonitorInfoW(hmon, &mi)) return TRUE;

    MonitorGrab g;
    g.hmon = hmon;
    g.rect = mi.rcMonitor;
    g.w    = mi.rcMonitor.right - mi.rcMonitor.left;
    g.h    = mi.rcMonitor.bottom - mi.rcMonitor.top;
    if (g.w <= 0 || g.h <= 0) return TRUE;

    g.dc = CreateCompatibleDC(nullptr);

    BITMAPINFO bi{};
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = g.w;
    bi.bmiHeader.biHeight      = -g.h;
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    g.bmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &g.bits, nullptr, 0);
    if (!g.bmp) {
        DeleteDC(g.dc);
        return TRUE;
    }
    SelectObject(g.dc, g.bmp);

    // 离屏双缓冲：大小与屏幕一致，绘制全部落在这里，最后一 blit 上屏
    g.bufDc  = CreateCompatibleDC(nullptr);
    g.bufBmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &g.bufBits, nullptr, 0);
    if (!g.bufBmp || !g.bufDc) {
        if (g.bufDc) { DeleteDC(g.bufDc); g.bufDc = nullptr; }
        if (g.bufBmp) { DeleteObject(g.bufBmp); g.bufBmp = nullptr; }
        g.bufBits = nullptr;
    } else {
        SelectObject(g.bufDc, g.bufBmp);
    }

    g_mons.push_back(g);
    return TRUE;
}

bool CaptureAllMonitors()
{
    FreeMonitors();
    EnumDisplayMonitors(nullptr, nullptr, EnumProc, 0);
    if (g_mons.empty()) {
        LogF("capture: no monitor");
        return false;
    }

    HDC screen = GetDC(nullptr);
    if (!screen) return false;

    for (auto& m : g_mons) {
        POINT org{};
        SetViewportOrgEx(screen, -m.rect.left, -m.rect.top, &org);
        BitBlt(m.dc, 0, 0, m.w, m.h, screen, 0, 0, SRCCOPY | CAPTUREBLT);
        SetViewportOrgEx(screen, org.x, org.y, nullptr);
    }
    ReleaseDC(nullptr, screen);

    g_vrect.left   = GetSystemMetrics(SM_XVIRTUALSCREEN);
    g_vrect.top    = GetSystemMetrics(SM_YVIRTUALSCREEN);
    g_vrect.right  = g_vrect.left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
    g_vrect.bottom = g_vrect.top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
    return true;
}

void FreeMonitors()
{
    for (auto& m : g_mons) {
        if (m.bufDc) {
            DeleteDC(m.bufDc);
            m.bufDc = nullptr;
        }
        if (m.bufBmp) {
            DeleteObject(m.bufBmp);
            m.bufBmp = nullptr;
        }
        m.bufBits = nullptr;

        if (m.dimDc) {
            DeleteDC(m.dimDc);
            m.dimDc = nullptr;
        }
        if (m.dimBmp) {
            DeleteObject(m.dimBmp);
            m.dimBmp = nullptr;
        }
        m.dimBits = nullptr;

        if (m.dc) {
            DeleteDC(m.dc);
            m.dc = nullptr;
        }
        if (m.bmp) {
            DeleteObject(m.bmp);
            m.bmp = nullptr;
        }
        m.bits = nullptr;
    }
    g_mons.clear();
}

int MonitorIndexAt(POINT v)
{
    for (int i = 0; i < (int)g_mons.size(); ++i) {
        const RECT& r = g_mons[i].rect;
        if (v.x >= r.left && v.x < r.right && v.y >= r.top && v.y < r.bottom) return i;
    }
    return -1;
}

COLORREF SamplePixel(POINT v, bool* ok)
{
    int idx = MonitorIndexAt(v);
    if (idx < 0 || !g_mons[idx].bits) {
        if (ok) *ok = false;
        return RGB(0, 0, 0);
    }
    const MonitorGrab& m = g_mons[idx];
    const BYTE* p = (const BYTE*)m.bits + ((SIZE_T)(v.y - m.rect.top) * m.w + (v.x - m.rect.left)) * 4;
    if (ok) *ok = true;
    return RGB(p[2], p[1], p[0]);
}
