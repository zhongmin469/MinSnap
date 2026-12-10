// 取色器窗口：HSV 方块、色相条、推荐色、吸管
#include "ui_internal.h"

#include <windowsx.h>
#include <cstdio>
#include <cmath>

using Gdiplus::REAL;

void RgbToHsv(COLORREF c, int& h, int& s, int& v)
{
    int r = GetRValue(c), g = GetGValue(c), b = GetBValue(c);
    int mx = std::max(r, std::max(g, b)), mn = std::min(r, std::min(g, b));
    v = mx;
    int d = mx - mn;
    s = mx ? d * 255 / mx : 0;
    if (!d) { h = 0; return; }
    int hh;
    if (mx == r) hh = 60 * (g - b) / d;
    else if (mx == g) hh = 120 + 60 * (b - r) / d;
    else hh = 240 + 60 * (r - g) / d;
    if (hh < 0) hh += 360;
    h = hh;
}

COLORREF HsvToRgb(int h, int s, int v)
{
    if (h < 0) h = 0;
    h %= 360;
    if (s < 0) s = 0; if (s > 255) s = 255;
    if (v < 0) v = 0; if (v > 255) v = 255;
    int c = v * s / 255;
    int x = c * (60 - abs((h % 120) - 60)) / 60;
    int m = v - c;
    int r = 0, g = 0, b = 0;
    if (h < 60) { r = c; g = x; b = 0; }
    else if (h < 120) { r = x; g = c; b = 0; }
    else if (h < 180) { r = 0; g = c; b = x; }
    else if (h < 240) { r = 0; g = x; b = c; }
    else if (h < 300) { r = x; g = 0; b = c; }
    else { r = c; g = 0; b = x; }
    return RGB(r + m, g + m, b + m);
}

static const wchar_t* kPickClass = L"SSPickWnd";
static HWND g_pickWnd = nullptr;
static HWND g_pickHex = nullptr;
int g_pickTarget = 0;  // 0 = 标注颜色  1 = 文字底色
static int g_pickDrag = 0;  // 1 拖 SV 区  2 拖色相条
bool g_eyedrop = false;  // 吸管：等用户点屏幕取色
static int g_pickHue = 0, g_pickSat = 255, g_pickVal = 255;
static POINT g_pickPos{ 0, 0 };

static const int PK_W = 216, PK_H = 264;
static const int PK_SVX = 8, PK_SVY = 8, PK_SVW = 190, PK_SVH = 96;
static const int PK_HUX = 8, PK_HUY = 112, PK_HUW = 190, PK_HUH = 12;
static const int PK_ROWY = 132;
static const int PK_PALX = 8, PK_PALY = 172, PK_CELL = 22, PK_CGAP = 3;

static const COLORREF kPickPalette[24] = {
    RGB(255, 82, 82),  RGB(240, 110, 110), RGB(180, 40, 40),  RGB(140, 50, 40),
    RGB(255, 150, 120), RGB(255, 196, 0),  RGB(240, 150, 30), RGB(180, 120, 20),
    RGB(255, 220, 120), RGB(64, 196, 120), RGB(40, 150, 90),  RGB(120, 200, 60),
    RGB(47, 111, 237), RGB(60, 150, 230),  RGB(30, 70, 160),  RGB(120, 110, 230),
    RGB(230, 120, 200), RGB(255, 255, 255), RGB(220, 220, 224), RGB(160, 162, 168),
    RGB(110, 112, 118), RGB(70, 72, 78),   RGB(24, 24, 26),   RGB(0, 0, 0)
};

void RefreshPickViews()
{
    for (auto h : g_overlays) if (IsWindow(h)) InvalidateRect(h, nullptr, FALSE);
    if (g_colorbar && IsWindow(g_colorbar)) InvalidateRect(g_colorbar, nullptr, FALSE);
}

void ApplyPickColor(COLORREF c)
{
    if (g_pickTarget == 1) {
        g_textBg = c;
        LogF("text bg -> %06X", (unsigned)c);
        if (g_edit) InvalidateRect(g_edit, nullptr, TRUE);
    } else {
        g_color = c;
        g_customColor = c;
        LogF("color -> %06X", (unsigned)c);
        if (g_edit) InvalidateRect(g_edit, nullptr, TRUE);
    }
    RefreshPickViews();
}



bool PickerVisible() { return g_pickWnd && IsWindowVisible(g_pickWnd); }

void SyncPickFromColor(COLORREF c)
{
    RgbToHsv(c, g_pickHue, g_pickSat, g_pickVal);
    if (g_pickSat == 0) g_pickVal = GetRValue(c);  // 灰色时 HSV 的 V 就是亮度
}

// SV 方块按当前色相生成一次（190x96，两万像素，拖动色相条时才重建）
static void BuildSvBitmap(HDC hdc, RECT rc)
{
    static HBITMAP bmp = nullptr;
    static HDC     sdc = nullptr;
    static int builtHue = -1;
    if (!bmp) {
        sdc = CreateCompatibleDC(hdc);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = rc.right;
        bi.bmiHeader.biHeight = -rc.bottom;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        bmp = CreateDIBSection(hdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bmp) return;
        SelectObject(sdc, bmp);
    }
    if (builtHue != g_pickHue) {
        builtHue = g_pickHue;
        DIBSECTION ds{};
        GetObjectW(bmp, sizeof(ds), &ds);
        BYTE* px = (BYTE*)ds.dsBm.bmBits;
        int w = ds.dsBm.bmWidth, h = ds.dsBm.bmHeight;
        for (int y = 0; y < h; ++y) {
            int v = 255 - y * 255 / (h - 1);
            for (int x = 0; x < w; ++x) {
                int s = x * 255 / (w - 1);
                COLORREF c = HsvToRgb(g_pickHue, s, v);
                BYTE* p = px + ((SIZE_T)y * w + x) * 4;
                p[0] = GetBValue(c); p[1] = GetGValue(c); p[2] = GetRValue(c); p[3] = 255;
            }
        }
    }
    BitBlt(hdc, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, sdc, 0, 0, SRCCOPY);
}

static void PaintPicker(HWND hwnd, HDC hdc)
{
    RECT rc;
    GetClientRect(hwnd, &rc);
    HBRUSH bg = CreateSolidBrush(RGB(38, 40, 44));
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(64, 66, 72));
    HGDIOBJ op = SelectObject(hdc, pen);
    HGDIOBJ ob = SelectObject(hdc, bg);
    RoundRect(hdc, 0, 0, rc.right, rc.bottom, 10, 10);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(bg);
    DeleteObject(pen);
    // SV 方块
    RECT sv{ PK_SVX, PK_SVY, PK_SVX + PK_SVW, PK_SVY + PK_SVH };
    BuildSvBitmap(hdc, sv);
    HPEN frm = CreatePen(PS_SOLID, 1, RGB(70, 72, 78));
    op = SelectObject(hdc, frm);
    ob = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    Rectangle(hdc, sv.left - 1, sv.top - 1, sv.right + 1, sv.bottom + 1);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(frm);
    // SV 指示圈
    int sxp = PK_SVX + g_pickSat * (PK_SVW - 1) / 255;
    int syp = PK_SVY + (255 - g_pickVal) * (PK_SVH - 1) / 255;
    HPEN ring = CreatePen(PS_SOLID, 2, RGB(255, 255, 255));
    op = SelectObject(hdc, ring);
    ob = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    Ellipse(hdc, sxp - 5, syp - 5, sxp + 5, syp + 5);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(ring);
    // 色相条
    for (int i = 0; i < PK_HUW; ++i) {
        COLORREF c = HsvToRgb(i * 360 / PK_HUW, 255, 255);
        HPEN p = CreatePen(PS_SOLID, 1, c);
        HGDIOBJ o = SelectObject(hdc, p);
        MoveToEx(hdc, PK_HUX + i, PK_HUY, nullptr);
        LineTo(hdc, PK_HUX + i, PK_HUY + PK_HUH);
        SelectObject(hdc, o);
        DeleteObject(p);
    }
    int hx = PK_HUX + g_pickHue * (PK_HUW - 1) / 359;
    HPEN hp = CreatePen(PS_SOLID, 2, RGB(255, 255, 255));
    op = SelectObject(hdc, hp);
    MoveToEx(hdc, hx, PK_HUY - 2, nullptr);
    LineTo(hdc, hx, PK_HUY + PK_HUH + 2);
    SelectObject(hdc, op);
    DeleteObject(hp);
    // 吸管按钮
    RECT ed{ PK_PALX, PK_ROWY, PK_PALX + 26, PK_ROWY + 26 };
    HBRUSH ebg = CreateSolidBrush(g_eyedrop ? RGB(47, 111, 237) : RGB(52, 54, 60));
    HPEN ep = CreatePen(PS_SOLID, 1, RGB(78, 80, 88));
    op = SelectObject(hdc, ep);
    ob = SelectObject(hdc, ebg);
    RoundRect(hdc, ed.left, ed.top, ed.right, ed.bottom, 6, 6);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(ebg);
    DeleteObject(ep);
    {
        HPEN dp = CreatePen(PS_SOLID, 2, RGB(235, 236, 240));
        op = SelectObject(hdc, dp);
        MoveToEx(hdc, ed.left + 7, ed.bottom - 7, nullptr);
        LineTo(hdc, ed.right - 8, ed.top + 8);
        MoveToEx(hdc, ed.right - 11, ed.top + 5, nullptr);
        LineTo(hdc, ed.right - 5, ed.top + 11);
        SelectObject(hdc, op);
        DeleteObject(dp);
    }

    // 当前色圆点
    COLORREF cur = (g_pickTarget == 1) ? g_textBg : g_color;
    if (cur == CLR_NONE) cur = RGB(60, 62, 68);
    HBRUSH cb = CreateSolidBrush(cur);
    HPEN cp = CreatePen(PS_SOLID, 1, RGB(120, 122, 130));
    op = SelectObject(hdc, cp);
    ob = SelectObject(hdc, cb);
    Ellipse(hdc, PK_PALX + 34, PK_ROWY, PK_PALX + 60, PK_ROWY + 26);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(cb);
    DeleteObject(cp);

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(150, 154, 162));
    HFONT f = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    HGDIOBJ of = SelectObject(hdc, f);
    RECT hr{ PK_PALX + 166, PK_ROWY + 5, PK_PALX + 204, PK_ROWY + 23 };
    DrawTextW(hdc, L"HEX", -1, &hr, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(hdc, of);
    // 推荐色
    for (int i = 0; i < 24; ++i) {
        int cx = PK_PALX + (i % 8) * (PK_CELL + PK_CGAP);
        int cy = PK_PALY + (i / 8) * (PK_CELL + PK_CGAP);
        RECT r{ cx, cy, cx + PK_CELL, cy + PK_CELL };
        HBRUSH b = CreateSolidBrush(kPickPalette[i]);
        bool sel = (g_pickTarget == 1) ? (g_textBg == kPickPalette[i]) : (g_color == kPickPalette[i]);
        HPEN p = CreatePen(PS_SOLID, sel ? 2 : 1, sel ? RGB(255, 255, 255) : RGB(74, 76, 84));
        op = SelectObject(hdc, p);
        ob = SelectObject(hdc, b);
        RoundRect(hdc, r.left, r.top, r.right, r.bottom, 4, 4);
        SelectObject(hdc, ob);
        SelectObject(hdc, op);
        DeleteObject(b);
        DeleteObject(p);
    }
}

static void SetHexFromColor()
{
    if (!g_pickHex || !IsWindow(g_pickHex)) return;
    COLORREF c = (g_pickTarget == 1) ? g_textBg : g_color;
    wchar_t buf[16];
    if (c == CLR_NONE) wcscpy_s(buf, L"");
    else swprintf_s(buf, L"%02X%02X%02X", GetRValue(c), GetGValue(c), GetBValue(c));
    g_sizeGuard = true;
    SetWindowTextW(g_pickHex, buf);
    g_sizeGuard = false;
}

static void PickerFromSv(int x, int y)
{
    int s = (x - PK_SVX) * 255 / (PK_SVW - 1);
    int v = 255 - (y - PK_SVY) * 255 / (PK_SVH - 1);
    g_pickSat = std::max(0, std::min(255, s));
    g_pickVal = std::max(0, std::min(255, v));
    ApplyPickColor(HsvToRgb(g_pickHue, g_pickSat, g_pickVal));
    SetHexFromColor();
    InvalidateRect(g_pickWnd, nullptr, FALSE);
}

static void PickerFromHue(int x)
{
    int h = (x - PK_HUX) * 359 / (PK_HUW - 1);
    g_pickHue = std::max(0, std::min(359, h));
    ApplyPickColor(HsvToRgb(g_pickHue, g_pickSat, g_pickVal));
    SetHexFromColor();
    InvalidateRect(g_pickWnd, nullptr, FALSE);
}

static RECT g_pkHoverRect{};
static bool g_pkTracking = false;

static bool PickCellAt(int x, int y, RECT& r, wchar_t* txt, size_t cap)
{
    if (x >= PK_SVX && x < PK_SVX + PK_SVW && y >= PK_SVY && y < PK_SVY + PK_SVH) {
        r = RECT{ PK_SVX, PK_SVY, PK_SVX + PK_SVW, PK_SVY + PK_SVH };
        wcscpy_s(txt, cap, L"拖动选择饱和度 / 明度");
        return true;
    }
    if (x >= PK_HUX && x < PK_HUX + PK_HUW && y >= PK_HUY - 3 && y < PK_HUY + PK_HUH + 3) {
        r = RECT{ PK_HUX, PK_HUY, PK_HUX + PK_HUW, PK_HUY + PK_HUH };
        wcscpy_s(txt, cap, L"色相");
        return true;
    }
    if (x >= PK_PALX && x < PK_PALX + 26 && y >= PK_ROWY && y < PK_ROWY + 26) {
        r = RECT{ PK_PALX, PK_ROWY, PK_PALX + 26, PK_ROWY + 26 };
        wcscpy_s(txt, cap, L"从屏幕取色");
        return true;
    }
    if (x >= PK_PALX + 64 && x < PK_PALX + 160 && y >= PK_ROWY && y < PK_ROWY + 26) {
        r = RECT{ PK_PALX + 64, PK_ROWY, PK_PALX + 160, PK_ROWY + 26 };
        wcscpy_s(txt, cap, L"十六进制颜色值");
        return true;
    }
    for (int i = 0; i < 24; ++i) {
        int cx = PK_PALX + (i % 8) * (PK_CELL + PK_CGAP);
        int cy = PK_PALY + (i / 8) * (PK_CELL + PK_CGAP);
        if (x >= cx && x < cx + PK_CELL && y >= cy && y < cy + PK_CELL) {
            r = RECT{ cx, cy, cx + PK_CELL, cy + PK_CELL };
            swprintf_s(txt, cap, L"#%02X%02X%02X",
                       GetRValue(kPickPalette[i]), GetGValue(kPickPalette[i]), GetBValue(kPickPalette[i]));
            return true;
        }
    }
    return false;
}

LRESULT CALLBACK PickProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        PaintPicker(hwnd, hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;

    case WM_LBUTTONDOWN: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);

        if (x >= PK_SVX && x < PK_SVX + PK_SVW && y >= PK_SVY && y < PK_SVY + PK_SVH) {
            g_pickDrag = 1;
            SetCapture(hwnd);
            PickerFromSv(x, y);
            return 0;
        }
        if (x >= PK_HUX && x < PK_HUX + PK_HUW && y >= PK_HUY - 3 && y < PK_HUY + PK_HUH + 3) {
            g_pickDrag = 2;
            SetCapture(hwnd);
            PickerFromHue(x);
            return 0;
        }
        if (x >= PK_PALX && x < PK_PALX + 26 && y >= PK_ROWY && y < PK_ROWY + 26) {
            // 吸管：收起面板，下一次点击屏幕取色
            g_eyedrop = true;
            HidePicker();
            if (g_activeOverlay) SetCursor(LoadCursorW(nullptr, IDC_CROSS));
            return 0;
        }
        for (int i = 0; i < 24; ++i) {
            int cx = PK_PALX + (i % 8) * (PK_CELL + PK_CGAP);
            int cy = PK_PALY + (i / 8) * (PK_CELL + PK_CGAP);
            if (x >= cx && x < cx + PK_CELL && y >= cy && y < cy + PK_CELL) {
                ApplyPickColor(kPickPalette[i]);
                SyncPickFromColor(kPickPalette[i]);
                SetHexFromColor();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (g_pickDrag == 1) { PickerFromSv(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); return 0; }
        if (g_pickDrag == 2) { PickerFromHue(GET_X_LPARAM(lp)); return 0; }
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        RECT r{}; wchar_t txt[128];
        if (PickCellAt(x, y, r, txt, 128)) {
            if (!EqualRect(&r, &g_pkHoverRect)) {
                g_pkHoverRect = r;
                KillTimer(hwnd, TIP_TIMER);
                HideTip();
                SetTimer(hwnd, TIP_TIMER, kTipDelay, nullptr);
            }
        } else if (!IsRectEmpty(&g_pkHoverRect)) {
            g_pkHoverRect = {};
            KillTimer(hwnd, TIP_TIMER);
            HideTip();
        }
        if (!g_pkTracking) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            g_pkTracking = true;
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_pkTracking = false;
        g_pkHoverRect = {};
        KillTimer(hwnd, TIP_TIMER);
        HideTip();
        return 0;
    case WM_TIMER:
        if (wp == TIP_TIMER) {
            KillTimer(hwnd, TIP_TIMER);
            POINT pt; GetCursorPos(&pt);
            RECT wr; GetWindowRect(hwnd, &wr);
            RECT r{}; wchar_t txt[128];
            if (PickCellAt(pt.x - wr.left, pt.y - wr.top, r, txt, 128)) {
                OffsetRect(&r, wr.left, wr.top);
                ShowTipAt(txt, r, true);
            }
        }
        return 0;

    case WM_LBUTTONUP:
        if (g_pickDrag) {
            g_pickDrag = 0;
            ReleaseCapture();
        }
        if (g_activeOverlay && IsWindow(g_activeOverlay)) SetFocus(g_activeOverlay);
        return 0;

    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        return TRUE;

    case WM_COMMAND:
        if ((HWND)lp == g_pickHex && HIWORD(wp) == EN_CHANGE && !g_sizeGuard) {
            wchar_t buf[16]{};
            GetWindowTextW(g_pickHex, buf, 16);
            if (wcslen(buf) >= 6) {
                wchar_t* end = nullptr;
                unsigned v = wcstoul(buf, &end, 16);
                if (end && *end == 0) {
                    COLORREF c = RGB((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
                    ApplyPickColor(c);
                    SyncPickFromColor(c);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        }
        break;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// 弹层压工具条：取色器 / 字体列表一开，就把工具条和色板重新码到它们下面。
// 之前的现象：取色器弹出来压在工具条上，鼠标一动（工具条重排 / 拿到焦点）工具条又翻到取色器上面，
// 把取色器的色块区盖掉一半。靠“只在弹层开着时才重排”避免平时多余的 z 序抖动。
void EnforcePanelZOrder()
{
    if (!PickerVisible() && !FontListVisible()) return;
    const UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    if (g_toolbar && IsWindowVisible(g_toolbar))
        SetWindowPos(g_toolbar, HWND_TOPMOST, 0, 0, 0, 0, flags);
    if (g_colorbar && IsWindowVisible(g_colorbar))
        SetWindowPos(g_colorbar, HWND_TOPMOST, 0, 0, 0, 0, flags);
    HWND fl = FontListHwnd();
    if (fl && IsWindowVisible(fl))
        SetWindowPos(fl, HWND_TOPMOST, 0, 0, 0, 0, flags);
    if (PickerVisible())
        SetWindowPos(g_pickWnd, HWND_TOPMOST, 0, 0, 0, 0, flags);
}

void HidePicker()
{
    if (g_pickHex && IsWindow(g_pickHex)) {
        DestroyWindow(g_pickHex);
        g_pickHex = nullptr;
    }
    if (g_pickWnd && IsWindow(g_pickWnd)) {
        KillTimer(g_pickWnd, TIP_TIMER);
        ShowWindow(g_pickWnd, SW_HIDE);
    }
    g_pkHoverRect = {};
    HideTip();
    g_pickDrag = 0;
}

void ShowPicker(int target)
{
    g_pickTarget = target;
    COLORREF c = (target == 1) ? g_textBg : (g_color == g_customColor ? g_customColor : g_color);
    if (c == CLR_NONE) c = RGB(255, 255, 255);
    SyncPickFromColor(c);

    if (!g_pickWnd) {
        g_pickWnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                    kPickClass, L"", WS_POPUP, 0, 0, PK_W, PK_H,
                                    g_activeOverlay, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!g_pickWnd) return;
    }
    if (!g_pickHex) {
        g_pickHex = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_UPPERCASE | ES_LEFT,
                                    PK_PALX + 64, PK_ROWY + 2, 96, 24, g_pickWnd, nullptr,
                                    GetModuleHandleW(nullptr), nullptr);
        if (g_pickHex) {
            SendMessageW(g_pickHex, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
            SendMessageW(g_pickHex, EM_SETLIMITTEXT, 6, 0);
        }
    }
    SetHexFromColor();
    // 贴着色板右侧，越界就挪回屏幕内
    int x = g_pickPos.x, y = g_pickPos.y;
    if (g_colorbar && IsWindow(g_colorbar)) {
        RECT cb{};
        GetWindowRect(g_colorbar, &cb);
        x = cb.left;
        y = cb.bottom + 6;
        RECT work{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        if (y + PK_H > work.bottom) {
            // 下方放不下就翻到上面。翻上去时锚在工具条顶边，而不是色板顶边：
            // 色板顶边在工具条下面，按它算会把工具条盖掉一截，工具按钮就点不到了
            int anchorTop = cb.top;
            RECT tb{};
            if (g_toolbar && IsWindowVisible(g_toolbar) && GetWindowRect(g_toolbar, &tb))
                anchorTop = std::min<LONG>(anchorTop, tb.top);
            y = anchorTop - 6 - PK_H;
        }
        if (x + PK_W > work.right) x = work.right - PK_W - 8;
        if (x < work.left) x = work.left + 8;
        if (y < work.top) y = work.top + 8;
    }
    SetWindowPos(g_pickWnd, HWND_TOPMOST, x, y, PK_W, PK_H, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(g_pickWnd, nullptr, FALSE);
    if (g_activeOverlay && IsWindow(g_activeOverlay)) SetFocus(g_activeOverlay);
    EnforcePanelZOrder();  // 拿焦点/重排之后工具条可能又翻上来，这里统一把取色器压回去
}

void RegisterPickerClass(HINSTANCE inst)
{
    WNDCLASSEXW pk{ sizeof(pk) };
    pk.lpfnWndProc = PickProc;
    pk.hInstance = inst;
    pk.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    pk.lpszClassName = kPickClass;
    RegisterClassExW(&pk);
}
