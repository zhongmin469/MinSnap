// 覆盖层：多显示器窗口、选区交互、放大镜、工具栏
#include "app.h"
#include <windowsx.h>
#include <dwmapi.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

#pragma comment(lib, "msimg32.lib")
#pragma comment(lib, "dwmapi.lib")

// ---------------- 状态 ----------------
RECT g_sel{};
bool g_hasSel = false;
HWND g_toolbar = nullptr;
std::vector<HWND> g_overlays;

static const wchar_t* kOverlayClass = L"SSOverlayWnd";
static const wchar_t* kToolbarClass = L"SSToolbarWnd";

static HFONT g_fontLabel = nullptr;
static HFONT g_fontIcon  = nullptr;
static HFONT g_fontTip   = nullptr;

static int   g_dragMode = 0;          // 0 none 1 新建 2 移动 3 缩放 4 绘制 5 拉文本框
static int   g_dragHandle = -1;
static POINT g_dragStart{};
static RECT  g_selStart{};

static int   g_hoverBtn = -1;
static bool  g_tracking = false;
static HWND  g_activeOverlay = nullptr;   // 最近一次接收输入的覆盖层，工具栏用完要把焦点还回去

static RECT  g_hoverRect{};               // 鼠标悬停命中的窗口边界（虚拟坐标）
static bool  g_haveHover = false;
static bool  g_pressHover = false;        // 按下时是否命中窗口
static RECT  g_pressHoverRect{};
static HWND  g_colorbar  = nullptr;       // 颜色 / 线宽面板

static HWND    g_edit = nullptr;
static WNDPROC g_editProc = nullptr;
static RECT    g_editBox{};              // 正在编辑的文本框（虚拟坐标）
static int     g_editIdx = -1;
static int     g_editFont = 22;          // 开框时的字号，避免中途改字号影响已输入内容

// 上一帧放大镜占用区域（虚拟坐标），用于局部刷新
static RECT    g_magAll{};
static bool    g_magValid = false;
static bool    g_magSuppress = false;    // 模态对话框期间不画

// 绘制耗时统计
static double  g_paintSum = 0.0;
static int     g_paintN   = 0;

static LARGE_INTEGER g_freq{};
static LARGE_INTEGER g_tHotkey{};
static double g_capMs = 0.0;
static bool   g_firstPaint = false;

static double NowMs()
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart * 1000.0 / (double)g_freq.QuadPart;
}

static double MsSince(LARGE_INTEGER t0)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (t.QuadPart - t0.QuadPart) * 1000.0 / (double)g_freq.QuadPart;
}

static RECT Normalize(POINT a, POINT b)
{
    RECT r{};
    r.left   = std::min(a.x, b.x);
    r.top    = std::min(a.y, b.y);
    r.right  = std::max(a.x, b.x);
    r.bottom = std::max(a.y, b.y);
    return r;
}

static RECT ClampRect(RECT r)
{
    r.left   = std::max(r.left, g_vrect.left);
    r.top    = std::max(r.top, g_vrect.top);
    r.right  = std::min(r.right, g_vrect.right);
    r.bottom = std::min(r.bottom, g_vrect.bottom);
    return r;
}

static POINT ClampPoint(POINT p)
{
    p.x = std::max(g_vrect.left, std::min(p.x, g_vrect.right - 1));
    p.y = std::max(g_vrect.top, std::min(p.y, g_vrect.bottom - 1));
    return p;
}

// ---------------- 遮罩 ----------------
// 原来每帧对整屏做 4 次 GdiAlphaBlend（1×1 拉伸），鼠标一动就整屏重算，观感就是“闪”。
// 改成抓屏后一次性生成压暗副本，绘制时整屏只贴一次，再按选区把原图贴回去。
static const int kDimKeep = 143;      // 112/255 的黑：保留 56% 亮度

static void BuildDimCache()
{
    for (auto& m : g_mons) {
        if (m.dimBmp || !m.dc) continue;

        BITMAPINFO bi{};
        bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth       = m.w;
        bi.bmiHeader.biHeight      = -m.h;
        bi.bmiHeader.biPlanes      = 1;
        bi.bmiHeader.biBitCount    = 32;
        bi.bmiHeader.biCompression = BI_RGB;

        m.dimBmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &m.dimBits, nullptr, 0);
        if (!m.dimBmp) continue;

        m.dimDc = CreateCompatibleDC(nullptr);
        if (!m.dimDc) {
            DeleteObject(m.dimBmp);
            m.dimBmp = nullptr;
            m.dimBits = nullptr;
            continue;
        }
        SelectObject(m.dimDc, m.dimBmp);
        BitBlt(m.dimDc, 0, 0, m.w, m.h, m.dc, 0, 0, SRCCOPY);

        // 用 GDI 的加速混合铺一层 112/255 的黑，比逐像素循环快得多
        HDC blackDC = CreateCompatibleDC(nullptr);
        HBITMAP one = CreateBitmap(1, 1, 1, 32, nullptr);   // 全 0 = 黑
        HGDIOBJ ob = SelectObject(blackDC, one);
        BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255 - kDimKeep, 0 };
        GdiAlphaBlend(m.dimDc, 0, 0, m.w, m.h, blackDC, 0, 0, 1, 1, bf);
        SelectObject(blackDC, ob);
        DeleteObject(one);
        DeleteDC(blackDC);
        // 贴到窗口时 alpha 不参与拼接（GDI BitBlt），不必再整形

        BYTE* p = (BYTE*)m.dimBits;
        if (p) {
            SIZE_T off = ((SIZE_T)(m.h / 2) * m.w + m.w / 2) * 4;
            LogF("dim cache %dx%d dc=%p mid=%02X%02X%02X", m.w, m.h, m.dimDc,
                 p[off + 2], p[off + 1], p[off + 0]);
        }
    }
}

// 从压暗层里抠回一块原图（局部清零）
static void BlitLit(HDC hdc, const MonitorGrab& m, int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > m.w) w = m.w - x;
    if (y + h > m.h) h = m.h - y;
    if (w <= 0 || h <= 0) return;
    BitBlt(hdc, x, y, w, h, m.dc, x, y, SRCCOPY);
}

// ---------------- 文字标签 ----------------
static void DrawLabelBox(HDC hdc, int x, int y, const wchar_t* text, HFONT font)
{
    if (!font) return;
    HGDIOBJ oldFont = SelectObject(hdc, font);
    SIZE sz{};
    GetTextExtentPoint32W(hdc, text, (int)wcslen(text), &sz);
    int w = sz.cx + 14, h = sz.cy + 8;

    RECT r{ x, y, x + w, y + h };
    HBRUSH bg = CreateSolidBrush(RGB(43, 45, 49));
    FillRect(hdc, &r, bg);
    DeleteObject(bg);

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(255, 255, 255));
    RECT tr{ x + 7, y + 4, x + w, y + h };
    DrawTextW(hdc, text, -1, &tr, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);

    SelectObject(hdc, oldFont);
}

// ---------------- 选区框 ----------------
static void DrawFrame(HDC hdc, RECT r, bool handles)
{
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
    HGDIOBJ oldPen = SelectObject(hdc, pen);
    HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    Rectangle(hdc, r.left, r.top, r.right, r.bottom);

    if (handles) {
        const int h = 4;
        int cx[8] = { r.left, (r.left + r.right) / 2, r.right, r.right,
                      r.right, (r.left + r.right) / 2, r.left, r.left };
        int cy[8] = { r.top, r.top, r.top, (r.top + r.bottom) / 2,
                      r.bottom, r.bottom, r.bottom, (r.top + r.bottom) / 2 };
        SelectObject(hdc, GetStockObject(WHITE_BRUSH));
        for (int i = 0; i < 8; ++i)
            Rectangle(hdc, cx[i] - h, cy[i] - h, cx[i] + h + 1, cy[i] + h + 1);
    }

    SelectObject(hdc, oldBrush);
    SelectObject(hdc, oldPen);
    DeleteObject(pen);
}

// ---------------- 放大镜 ----------------
// 16×16 源像素、每像素 5px → 80px 见方；带像素网格并高亮光标所在那一个像素
static const int MAG_CELL = 5;
static const int MAG_SRC  = 16;
static const int MAG_BOX  = MAG_CELL * MAG_SRC;
static const int MAG_GAP  = 18;

struct MagInfo {
    bool  shown = false;
    RECT  box{};
    RECT  label{};
    RECT  all{};       // box + label 的并集（虚拟坐标），用于局部刷新
};

static void MagText(int idx, POINT cursor, wchar_t* txt, int cch)
{
    bool ok = false;
    COLORREF c = SamplePixel(cursor, &ok);
    if (ok) swprintf_s(txt, cch, L"#%02X%02X%02X   %d, %d", GetRValue(c), GetGValue(c), GetBValue(c), cursor.x, cursor.y);
    else    swprintf_s(txt, cch, L"%d, %d", cursor.x, cursor.y);
}

static MagInfo MagnifierGeom(int idx, POINT cursor)
{
    MagInfo g;
    if (idx < 0 || idx >= (int)g_mons.size() || !g_fontLabel) return g;
    const MonitorGrab& m = g_mons[idx];

    POINT lp{ cursor.x - m.rect.left, cursor.y - m.rect.top };
    int bx = lp.x + MAG_GAP;
    int by = lp.y - MAG_BOX - MAG_GAP;
    if (by < 8) by = lp.y + MAG_GAP;
    if (bx + MAG_BOX > m.w - 8) bx = lp.x - MAG_BOX - MAG_GAP;
    if (bx < 8) bx = 8;
    if (bx + MAG_BOX > m.w - 4) bx = m.w - MAG_BOX - 4;
    if (by + MAG_BOX + 26 > m.h) by = m.h - MAG_BOX - 26;
    if (by < 4) by = 4;

    wchar_t txt[64];
    MagText(idx, cursor, txt, 64);

    HDC dc = GetDC(nullptr);
    SIZE sz{};
    HGDIOBJ of = SelectObject(dc, g_fontLabel);
    GetTextExtentPoint32W(dc, txt, (int)wcslen(txt), &sz);
    SelectObject(dc, of);
    ReleaseDC(nullptr, dc);

    int lw = sz.cx + 14, lh = sz.cy + 8;
    if (bx + lw > m.w - 4) bx = std::max(4, m.w - lw - 4);

    g.shown = true;
    g.box   = RECT{ bx, by, bx + MAG_BOX, by + MAG_BOX };
    g.label = RECT{ bx, by + MAG_BOX + 5, bx + lw, by + MAG_BOX + 5 + lh };

    g.all = g.box;
    UnionRect(&g.all, &g.all, &g.label);
    // 换算到虚拟坐标并留 3px 余量
    OffsetRect(&g.all, m.rect.left, m.rect.top);
    InflateRect(&g.all, 3, 3);
    return g;
}

static void DrawMagnifier(HDC hdc, int idx, POINT cursor, const MagInfo& mi)
{
    if (!mi.shown) return;
    const MonitorGrab& m = g_mons[idx];

    POINT lp{ cursor.x - m.rect.left, cursor.y - m.rect.top };
    int bx = mi.box.left, by = mi.box.top;

    int sx = (int)std::max<LONG>(0, std::min<LONG>(lp.x - MAG_SRC / 2, m.w - MAG_SRC));
    int sy = (int)std::max<LONG>(0, std::min<LONG>(lp.y - MAG_SRC / 2, m.h - MAG_SRC));

    // 邻居像素块状放大，保持原始锐利度
    SetStretchBltMode(hdc, COLORONCOLOR);
    StretchBlt(hdc, bx, by, MAG_BOX, MAG_BOX, m.dc, sx, sy, MAG_SRC, MAG_SRC, SRCCOPY);

    // 像素网格
    HPEN grid = CreatePen(PS_SOLID, 1, RGB(64, 66, 72));
    HGDIOBJ op = SelectObject(hdc, grid);
    for (int i = 1; i < MAG_SRC; ++i) {
        int x = bx + i * MAG_CELL;
        MoveToEx(hdc, x, by, nullptr);
        LineTo(hdc, x, by + MAG_BOX);
        int y = by + i * MAG_CELL;
        MoveToEx(hdc, bx, y, nullptr);
        LineTo(hdc, bx + MAG_BOX, y);
    }
    SelectObject(hdc, op);
    DeleteObject(grid);

    // 光标所在那一个像素：白底 + 红框，一眼能看出是哪一格
    int cx0 = bx + (MAG_SRC / 2) * MAG_CELL;
    int cy0 = by + (MAG_SRC / 2) * MAG_CELL;
    HPEN white = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
    op = SelectObject(hdc, white);
    HGDIOBJ ob = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    Rectangle(hdc, cx0 - 1, cy0 - 1, cx0 + MAG_CELL + 1, cy0 + MAG_CELL + 1);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(white);

    HPEN red = CreatePen(PS_SOLID, 2, RGB(255, 82, 82));
    op = SelectObject(hdc, red);
    ob = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    Rectangle(hdc, cx0 + 1, cy0 + 1, cx0 + MAG_CELL - 1, cy0 + MAG_CELL - 1);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(red);

    // 外框
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
    op = SelectObject(hdc, pen);
    ob = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    Rectangle(hdc, bx, by, bx + MAG_BOX, by + MAG_BOX);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(pen);

    wchar_t txt[64];
    MagText(idx, cursor, txt, 64);
    DrawLabelBox(hdc, mi.label.left, mi.label.top, txt, g_fontLabel);
}

// ---------------- 窗口边界识别 ----------------
static bool IsOwnWindow(HWND h)
{
    wchar_t cls[64]{};
    GetClassNameW(h, cls, 64);
    if (wcscmp(cls, kOverlayClass) == 0) return true;
    if (wcscmp(cls, kToolbarClass) == 0) return true;
    if (wcscmp(cls, L"SSCbarWnd") == 0) return true;
    return false;
}

// 从 Z 序顶端往下找第一个“不属于自己”的可见窗口
static HWND WindowUnderCursor(POINT pt)
{
    HWND h = GetTopWindow(nullptr);
    while (h) {
        if (IsWindowVisible(h) && !IsOwnWindow(h) && h != GetDesktopWindow()) {
            RECT r{};
            if (GetWindowRect(h, &r) && PtInRect(&r, pt)) return h;
        }
        h = GetWindow(h, GW_HWNDNEXT);
    }
    return nullptr;
}

static bool FrameOfWindow(HWND h, RECT& out)
{
    HWND root = GetAncestor(h, GA_ROOT);
    if (!root) root = h;

    RECT r{};
    if (SUCCEEDED(DwmGetWindowAttribute(root, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r))) &&
        !IsRectEmpty(&r)) {
        out = r;
        return true;
    }
    if (GetWindowRect(root, &r) && !IsRectEmpty(&r)) {
        out = r;
        return true;
    }
    return false;
}

// 重新判定光标下的窗口，返回是否发生变化
static bool UpdateHover()
{
    POINT p{};
    GetCursorPos(&p);

    HWND under = WindowUnderCursor(p);
    RECT r{};
    bool have = (under != nullptr) && FrameOfWindow(under, r);
    if (have) {
        // 逐层钻子窗口：工具条 / 输入框这类小控件也能吸附（微信 / FastStone 式）
        RECT root = r;
        LONG rootArea = (root.right - root.left) * (root.bottom - root.top);
        HWND cur = under;
        for (int depth = 0; depth < 8; ++depth) {
            POINT cp = p;
            ScreenToClient(cur, &cp);
            HWND child = ChildWindowFromPointEx(cur, cp,
                CWP_SKIPINVISIBLE | CWP_SKIPTRANSPARENT | CWP_SKIPDISABLED);
            if (!child || child == cur) break;
            RECT cr{};
            if (!GetWindowRect(child, &cr) || IsRectEmpty(&cr)) break;
            LONG area = (cr.right - cr.left) * (cr.bottom - cr.top);
            if (cr.right - cr.left >= 16 && cr.bottom - cr.top >= 16 && area * 10 < rootArea * 7)
                r = cr;                       // 只采纳明显小于根窗口的子窗口
            cur = child;
        }
        r = ClampRect(r);
    }

    bool changed = (have != g_haveHover);
    if (have && !EqualRect(&r, &g_hoverRect)) changed = true;

    g_haveHover = have;
    if (have) g_hoverRect = r;
    return changed;
}

// ---------------- 颜色 / 线宽面板 ----------------
static const COLORREF kPalette[6] = {
    RGB(255, 82, 82), RGB(255, 196, 0), RGB(64, 196, 120),
    RGB(47, 111, 237), RGB(255, 255, 255), RGB(24, 24, 26)
};
static const int kWidths[5] = { 1, 3, 5, 7, 9 };        // 5 档粗细（马赛克同时是模糊程度）

static const int CB_SW = 20, CB_GAP = 5, CB_PAD = 7;
static const int CB_H1 = 30, CB_H2 = 64;                 // 单行 / 文字工具两行
static const wchar_t* kFaceLabel[5] = { L"雅黑", L"宋体", L"楷体", L"等宽", L"黑体" };
static const int FONT_W = 110;                           // 字体下拉按钮
static const int SPIN_EDIT = 36, SPIN_BTNW = 16;         // 字号：数字 + 右侧上下箭头

static bool g_cbarOpen = true;       // 点工具展开、再点收起
static HWND g_editSize = nullptr;    // 字号输入框（色板子窗口）
static bool g_sizeGuard = false;

static const UINT TIP_TIMER = 11;    // 悬停提示计时（工具栏 / 色板 / 取色器共用）
static RECT g_cbHoverRect{};         // 色板当前悬停格
static bool g_cbTracking = false;

static int CbarHeight() { return (g_tool == T_TEXT) ? CB_H2 : CB_H1; }

static int WidthX(int j)  { return CB_PAD + j * (CB_SW + CB_GAP); }
static int SwatchBase()   { return (g_tool == T_TEXT) ? CB_PAD : WidthX(5) + 8; }
static int SwatchX(int i) { return SwatchBase() + i * (CB_SW + CB_GAP); }
static int BgNoneX()      { return SwatchX(6) + CB_SW + 14; }
static int BgColorX()     { return BgNoneX() + CB_SW + CB_GAP; }
static int FontX()        { return CB_PAD; }
static int SpinX()        { return CB_PAD + FONT_W + 8; }

static int CbarWidth()
{
    if (g_tool == T_MOSAIC) return SwatchX(3) + CB_SW + CB_PAD;
    if (g_tool == T_TEXT) {
        int row1 = BgColorX() + CB_SW + CB_PAD;
        int row2 = SpinX() + SPIN_EDIT + SPIN_BTNW + CB_PAD;
        return std::max(row1, row2);
    }
    return SwatchX(6) + CB_SW + CB_PAD;
}

// 悬停提示 / 字体下拉（定义在后面）
static void ShowTipAt(const wchar_t* text, RECT anchor, bool below);
static void HideTip();
static void HideFontList();
static void ShowFontList();
static bool FontListVisible();

// ---------------- HSV <-> RGB ----------------
static void RgbToHsv(COLORREF c, int& h, int& s, int& v)
{
    int r = GetRValue(c), g = GetGValue(c), b = GetBValue(c);
    int mx = std::max(r, std::max(g, b)), mn = std::min(r, std::min(g, b));
    v = mx;
    int d = mx - mn;
    s = mx ? d * 255 / mx : 0;
    if (!d) { h = 0; return; }
    int hh;
    if (mx == r)      hh = 60 * (g - b) / d;
    else if (mx == g) hh = 120 + 60 * (b - r) / d;
    else              hh = 240 + 60 * (r - g) / d;
    if (hh < 0) hh += 360;
    h = hh;
}

static COLORREF HsvToRgb(int h, int s, int v)
{
    if (h < 0) h = 0;
    h %= 360;
    if (s < 0) s = 0; if (s > 255) s = 255;
    if (v < 0) v = 0; if (v > 255) v = 255;
    int c = v * s / 255;
    int x = c * (60 - abs((h % 120) - 60)) / 60;
    int m = v - c;
    int r = 0, g = 0, b = 0;
    if (h < 60)       { r = c; g = x; b = 0; }
    else if (h < 120) { r = x; g = c; b = 0; }
    else if (h < 180) { r = 0; g = c; b = x; }
    else if (h < 240) { r = 0; g = x; b = c; }
    else if (h < 300) { r = x; g = 0; b = c; }
    else              { r = c; g = 0; b = x; }
    return RGB(r + m, g + m, b + m);
}

// ---------------- 取色器 ----------------
static const wchar_t* kPickClass = L"SSPickWnd";
static HWND g_pickWnd  = nullptr;
static HWND g_pickHex  = nullptr;
static int  g_pickTarget = 0;        // 0 = 标注颜色  1 = 文字底色
static int  g_pickDrag = 0;          // 1 拖 SV 区  2 拖色相条
static bool g_eyedrop = false;       // 吸管：等用户点屏幕取色
static int  g_pickHue = 0, g_pickSat = 255, g_pickVal = 255;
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

static void RefreshPickViews()
{
    for (auto h : g_overlays) if (IsWindow(h)) InvalidateRect(h, nullptr, FALSE);
    if (g_colorbar && IsWindow(g_colorbar)) InvalidateRect(g_colorbar, nullptr, FALSE);
}

static void ApplyPickColor(COLORREF c)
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

static void HidePicker();
static void ShowPicker(int target);
static bool PickerVisible() { return g_pickWnd && IsWindowVisible(g_pickWnd); }

static void SyncPickFromColor(COLORREF c)
{
    RgbToHsv(c, g_pickHue, g_pickSat, g_pickVal);
    if (g_pickSat == 0) g_pickVal = GetRValue(c);   // 灰色时 HSV 的 V 就是亮度
}

// SV 方块按当前色相生成一次（190x96，两万像素，拖动色相条时才重建）
static void BuildSvBitmap(HDC hdc, RECT rc)
{
    static HBITMAP bmp = nullptr;
    static HDC     sdc = nullptr;
    static int     builtHue = -1;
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

static LRESULT CALLBACK PickProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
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
                SetTimer(hwnd, TIP_TIMER, 420, nullptr);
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

static void HidePicker()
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

static void ShowPicker(int target)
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
        if (y + PK_H > work.bottom) y = cb.top - 6 - PK_H;
        if (x + PK_W > work.right) x = work.right - PK_W - 8;
        if (x < work.left) x = work.left + 8;
        if (y < work.top) y = work.top + 8;
    }
    SetWindowPos(g_pickWnd, HWND_TOPMOST, x, y, PK_W, PK_H, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(g_pickWnd, nullptr, FALSE);
    if (g_activeOverlay && IsWindow(g_activeOverlay)) SetFocus(g_activeOverlay);
}

// ---------------- 面板绘制 ----------------
// 透明底用小棋盘表示
static void DrawChecker(HDC hdc, RECT r, int cell)
{
    for (int y = r.top, j = 0; y < r.bottom; y += cell, ++j) {
        for (int x = r.left, i = 0; x < r.right; x += cell, ++i) {
            RECT q{ x, y, std::min<LONG>(x + cell, r.right), std::min<LONG>(y + cell, r.bottom) };
            HBRUSH b = CreateSolidBrush(((i + j) & 1) ? RGB(70, 72, 78) : RGB(96, 98, 106));
            FillRect(hdc, &q, b);
            DeleteObject(b);
        }
    }
}

static void DrawCell(HDC hdc, RECT r, COLORREF fill, bool sel)
{
    HBRUSH b = CreateSolidBrush(fill);
    HPEN p = CreatePen(PS_SOLID, sel ? 2 : 1, sel ? RGB(255, 255, 255) : RGB(80, 82, 88));
    HGDIOBJ op = SelectObject(hdc, p);
    HGDIOBJ ob = SelectObject(hdc, b);
    RoundRect(hdc, r.left, r.top, r.right, r.bottom, 4, 4);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(b);
    DeleteObject(p);
}

// 马赛克风格小预览：0 方块 1 平滑 2 粗颗粒 3 噪点
static void DrawStyleCell(HDC hdc, RECT r, int style, bool sel)
{
    HBRUSH bg = CreateSolidBrush(RGB(52, 54, 60));
    HPEN pn = CreatePen(PS_SOLID, sel ? 2 : 1, sel ? RGB(255, 255, 255) : RGB(80, 82, 88));
    HGDIOBJ o1 = SelectObject(hdc, pn);
    HGDIOBJ o2 = SelectObject(hdc, bg);
    RoundRect(hdc, r.left, r.top, r.right, r.bottom, 4, 4);
    SelectObject(hdc, o2);
    SelectObject(hdc, o1);
    DeleteObject(bg);
    DeleteObject(pn);
    int w = r.right - r.left, h = r.bottom - r.top;
    if (style == 1) {
        for (int y = 2; y < h - 2; ++y) {
            int v = 90 + y * 120 / (h - 4);
            HPEN p = CreatePen(PS_SOLID, 1, RGB(v, v, v));
            HGDIOBJ o = SelectObject(hdc, p);
            MoveToEx(hdc, r.left + 2, r.top + y, nullptr);
            LineTo(hdc, r.right - 2, r.top + y);
            SelectObject(hdc, o);
            DeleteObject(p);
        }
    } else {
        int n = (style == 2) ? 2 : 4;
        int cw = (w - 4) / n, ch = (h - 4) / n;
        for (int j = 0; j < n; ++j)
            for (int i = 0; i < n; ++i) {
                int v = ((i + j) & 1) ? 150 : 96;
                if (style == 3 && ((i * 7 + j * 13) % 5 == 0)) v = 210;
                HBRUSH b = CreateSolidBrush(RGB(v, v, v));
                RECT q{ r.left + 2 + i * cw, r.top + 2 + j * ch,
                        r.left + 2 + (i + 1) * cw, r.top + 2 + (j + 1) * ch };
                FillRect(hdc, &q, b);
                DeleteObject(b);
            }
    }
}

// 自定义色入口：彩虹色环 + 中心当前色，和方形推荐色一眼区分
static void DrawRainbowRing(HDC hdc, RECT r, COLORREF center, bool sel)
{
    int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    const int R = 8;
    for (int i = 0; i < 36; ++i) {
        double a0 = i * 6.2831853 / 36, a1 = (i + 1) * 6.2831853 / 36;
        HPEN pn = CreatePen(PS_SOLID, 4, HsvToRgb(i * 10, 255, 255));
        HGDIOBJ o = SelectObject(hdc, pn);
        MoveToEx(hdc, cx + (int)(cos(a0) * R), cy + (int)(sin(a0) * R), nullptr);
        LineTo(hdc, cx + (int)(cos(a1) * R), cy + (int)(sin(a1) * R));
        SelectObject(hdc, o);
        DeleteObject(pn);
    }
    HBRUSH b = CreateSolidBrush(center);
    HGDIOBJ ob = SelectObject(hdc, b);
    HGDIOBJ op = SelectObject(hdc, GetStockObject(NULL_PEN));
    Ellipse(hdc, cx - 5, cy - 5, cx + 5, cy + 5);
    SelectObject(hdc, op);
    SelectObject(hdc, ob);
    DeleteObject(b);
    if (sel) {
        HPEN pn = CreatePen(PS_SOLID, 2, RGB(255, 255, 255));
        HGDIOBJ o = SelectObject(hdc, pn);
        HGDIOBJ ob2 = SelectObject(hdc, GetStockObject(NULL_BRUSH));
        Ellipse(hdc, r.left, r.top, r.right, r.bottom);
        SelectObject(hdc, ob2);
        SelectObject(hdc, o);
        DeleteObject(pn);
    }
}

static void PaintColorbar(HWND hwnd, HDC hdc)
{
    RECT rc;
    GetClientRect(hwnd, &rc);

    HBRUSH bg = CreateSolidBrush(RGB(35, 37, 41));
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(62, 65, 72));
    HGDIOBJ op = SelectObject(hdc, pen);
    HGDIOBJ ob = SelectObject(hdc, bg);
    RoundRect(hdc, 0, 0, rc.right, rc.bottom, 8, 8);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(bg);
    DeleteObject(pen);

    SetBkMode(hdc, TRANSPARENT);

    // 线宽 5 档（文字工具不放线宽）
    if (g_tool != T_TEXT) {
        int cy = CB_H1 / 2;
        for (int j = 0; j < 5; ++j) {
            RECT r{ WidthX(j), 4, WidthX(j) + CB_SW, CB_H1 - 4 };
            if (g_width == kWidths[j]) {
                HBRUSH b = CreateSolidBrush(RGB(47, 111, 237));
                HGDIOBJ ob2 = SelectObject(hdc, b);
                HGDIOBJ op2 = SelectObject(hdc, GetStockObject(NULL_PEN));
                RoundRect(hdc, r.left, r.top, r.right, r.bottom, 5, 5);
                SelectObject(hdc, op2);
                SelectObject(hdc, ob2);
                DeleteObject(b);
            }
            HPEN p = CreatePen(PS_SOLID, kWidths[j], RGB(240, 240, 240));
            HGDIOBJ op2 = SelectObject(hdc, p);
            MoveToEx(hdc, r.left + 4, cy, nullptr);
            LineTo(hdc, r.right - 4, cy);
            SelectObject(hdc, op2);
            DeleteObject(p);
        }
        // 分隔线
        HPEN sp = CreatePen(PS_SOLID, 1, RGB(66, 69, 76));
        HGDIOBJ o3 = SelectObject(hdc, sp);
        MoveToEx(hdc, WidthX(5), 7, nullptr);
        LineTo(hdc, WidthX(5), CB_H1 - 7);
        SelectObject(hdc, o3);
        DeleteObject(sp);
    }

    // 马赛克：4 种风格；其它工具：6 个推荐色 + 自定义色
    int cy1 = CB_H1 / 2;
    if (g_tool == T_MOSAIC) {
        for (int i = 0; i < 4; ++i) {
            RECT r{ SwatchX(i), cy1 - CB_SW / 2, SwatchX(i) + CB_SW, cy1 + CB_SW / 2 };
            DrawStyleCell(hdc, r, i, g_mosaicStyle == i);
        }
    } else {
        for (int i = 0; i < 6; ++i) {
            RECT r{ SwatchX(i), cy1 - CB_SW / 2, SwatchX(i) + CB_SW, cy1 + CB_SW / 2 };
            DrawCell(hdc, r, kPalette[i], g_color == kPalette[i]);
        }
        RECT r{ SwatchX(6), cy1 - CB_SW / 2, SwatchX(6) + CB_SW, cy1 + CB_SW / 2 };
        DrawRainbowRing(hdc, r, g_customColor, g_color == g_customColor);
    }

    // 文字工具：底色（透明 / 指定色）+ 第二行字体与字号
    if (g_tool == T_TEXT) {
        int sep = SwatchX(6) + CB_SW + 6;
        HPEN sp = CreatePen(PS_SOLID, 1, RGB(66, 69, 76));
        HGDIOBJ o1 = SelectObject(hdc, sp);
        MoveToEx(hdc, sep, 7, nullptr);
        LineTo(hdc, sep, CB_H1 - 7);
        SelectObject(hdc, o1);
        DeleteObject(sp);

        RECT rn{ BgNoneX(), cy1 - CB_SW / 2, BgNoneX() + CB_SW, cy1 + CB_SW / 2 };
        DrawChecker(hdc, rn, 5);
        {
            HPEN p = CreatePen(PS_SOLID, 2, RGB(255, 90, 90));
            HGDIOBJ o = SelectObject(hdc, p);
            MoveToEx(hdc, rn.left + 3, rn.bottom - 3, nullptr);
            LineTo(hdc, rn.right - 3, rn.top + 3);
            SelectObject(hdc, o);
            DeleteObject(p);
        }
        if (g_textBg == CLR_NONE) {
            HPEN p = CreatePen(PS_SOLID, 2, RGB(255, 255, 255));
            HGDIOBJ o = SelectObject(hdc, p);
            HGDIOBJ ob2 = SelectObject(hdc, GetStockObject(NULL_BRUSH));
            RoundRect(hdc, rn.left, rn.top, rn.right, rn.bottom, 4, 4);
            SelectObject(hdc, ob2);
            SelectObject(hdc, o);
            DeleteObject(p);
        }
        RECT rb{ BgColorX(), cy1 - CB_SW / 2, BgColorX() + CB_SW, cy1 + CB_SW / 2 };
        if (g_textBg == CLR_NONE) DrawChecker(hdc, rb, 5);
        else                      DrawCell(hdc, rb, g_textBg, true);

        // 第二行：字体下拉 + 字号（数字 + 右侧上下箭头）
        int y2 = CB_H1 + 2;
        RECT fr{ FontX(), y2, FontX() + FONT_W, y2 + 30 };
        {
            HBRUSH b = CreateSolidBrush(RGB(33, 35, 39));
            HPEN pn = CreatePen(PS_SOLID, 1, RGB(70, 72, 78));
            HGDIOBJ o3 = SelectObject(hdc, pn);
            HGDIOBJ o4 = SelectObject(hdc, b);
            RoundRect(hdc, fr.left, fr.top, fr.right, fr.bottom, 6, 6);
            SelectObject(hdc, o4);
            SelectObject(hdc, o3);
            DeleteObject(b);
            DeleteObject(pn);
        }
        {
            HFONT f = TextFont(14, g_fontFace);
            HGDIOBJ of = SelectObject(hdc, f);
            SetTextColor(hdc, RGB(238, 238, 240));
            RECT tr = fr; tr.left += 10; tr.right -= 24;
            DrawTextW(hdc, kFaceLabel[g_fontFace], -1, &tr,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(hdc, of);
            POINT dt[3]{ { fr.right - 17, fr.top + 13 }, { fr.right - 9, fr.top + 13 },
                         { fr.right - 13, fr.top + 18 } };
            HBRUSH b = CreateSolidBrush(RGB(200, 203, 210));
            HGDIOBJ ob2 = SelectObject(hdc, b);
            HGDIOBJ op2 = SelectObject(hdc, GetStockObject(NULL_PEN));
            Polygon(hdc, dt, 3);
            SelectObject(hdc, op2);
            SelectObject(hdc, ob2);
            DeleteObject(b);
        }

        // 字号：[ 数字 ][▲/▼]
        int sx = SpinX();
        RECT box{ sx, y2 + 1, sx + SPIN_EDIT + SPIN_BTNW, y2 + 29 };
        HBRUSH bb = CreateSolidBrush(RGB(33, 35, 39));
        HPEN bp = CreatePen(PS_SOLID, 1, RGB(70, 72, 78));
        o1 = SelectObject(hdc, bp);
        HGDIOBJ o2 = SelectObject(hdc, bb);
        RoundRect(hdc, box.left, box.top, box.right, box.bottom, 6, 6);
        SelectObject(hdc, o2);
        SelectObject(hdc, o1);
        DeleteObject(bb);
        DeleteObject(bp);

        HPEN vp = CreatePen(PS_SOLID, 1, RGB(70, 72, 78));
        o1 = SelectObject(hdc, vp);
        MoveToEx(hdc, box.left + SPIN_EDIT, box.top + 3, nullptr);
        LineTo(hdc, box.left + SPIN_EDIT, box.bottom - 3);
        int midY = (box.top + box.bottom) / 2;
        MoveToEx(hdc, box.left + SPIN_EDIT, midY, nullptr);
        LineTo(hdc, box.right - 3, midY);
        SelectObject(hdc, o1);
        DeleteObject(vp);

        auto tri = [&](int cx, int cy, bool up) {
            POINT p[3];
            if (up) { p[0] = POINT{ cx - 4, cy + 2 }; p[1] = POINT{ cx + 4, cy + 2 }; p[2] = POINT{ cx, cy - 3 }; }
            else    { p[0] = POINT{ cx - 4, cy - 2 }; p[1] = POINT{ cx + 4, cy - 2 }; p[2] = POINT{ cx, cy + 3 }; }
            HBRUSH b = CreateSolidBrush(RGB(220, 222, 228));
            HGDIOBJ ob2 = SelectObject(hdc, b);
            HGDIOBJ op2 = SelectObject(hdc, GetStockObject(NULL_PEN));
            Polygon(hdc, p, 3);
            SelectObject(hdc, op2);
            SelectObject(hdc, ob2);
            DeleteObject(b);
        };
        int bx = box.left + SPIN_EDIT + SPIN_BTNW / 2;
        tri(bx, box.top + 8, true);
        tri(bx, box.bottom - 8, false);
    }
}

static void ApplyFontSize()
{
    if (g_edit) {
        g_editFont = g_fontH;
        SendMessageW(g_edit, WM_SETFONT, (WPARAM)TextFont(g_fontH, g_fontFace), TRUE);
        InvalidateRect(g_edit, nullptr, TRUE);
        SetFocus(g_edit);
    }
    if (g_editSize && IsWindow(g_editSize)) {
        wchar_t buf[16];
        swprintf_s(buf, L"%d", g_fontH);
        g_sizeGuard = true;
        SetWindowTextW(g_editSize, buf);
        g_sizeGuard = false;
    }
    if (g_colorbar) InvalidateRect(g_colorbar, nullptr, FALSE);
}

// ---------------- 字体下拉列表 ----------------
static const wchar_t* kFontClass = L"SSFontWnd";
static HWND g_fontWnd = nullptr;
static int  g_fontHover = -1;
static bool g_fontTracking = false;
static const int FL_ROW = 28, FL_W = 132;

static bool FontListVisible() { return g_fontWnd && IsWindowVisible(g_fontWnd); }

static void HideFontList()
{
    g_fontHover = -1;
    if (g_fontWnd && IsWindow(g_fontWnd)) ShowWindow(g_fontWnd, SW_HIDE);
}

static LRESULT CALLBACK FontProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc; GetClientRect(hwnd, &rc);
        HBRUSH bg = CreateSolidBrush(RGB(33, 35, 39));
        HPEN pen = CreatePen(PS_SOLID, 1, RGB(70, 72, 78));
        HGDIOBJ o1 = SelectObject(hdc, pen);
        HGDIOBJ o2 = SelectObject(hdc, bg);
        RoundRect(hdc, 0, 0, rc.right, rc.bottom, 8, 8);
        SelectObject(hdc, o2);
        SelectObject(hdc, o1);
        DeleteObject(bg);
        DeleteObject(pen);
        SetBkMode(hdc, TRANSPARENT);
        for (int i = 0; i < FontFaceCount(); ++i) {
            RECT r{ 4, 4 + i * FL_ROW, rc.right - 4, 4 + (i + 1) * FL_ROW };
            if (i == g_fontHover || i == g_fontFace) {
                COLORREF c = (i == g_fontFace) ? RGB(47, 111, 237) : RGB(58, 61, 68);
                HBRUSH b = CreateSolidBrush(c);
                HGDIOBJ ob = SelectObject(hdc, b);
                HGDIOBJ op = SelectObject(hdc, GetStockObject(NULL_PEN));
                RoundRect(hdc, r.left, r.top, r.right, r.bottom, 5, 5);
                SelectObject(hdc, op);
                SelectObject(hdc, ob);
                DeleteObject(b);
            }
            HFONT f = TextFont(14, i);
            HGDIOBJ of = SelectObject(hdc, f);
            SetTextColor(hdc, RGB(238, 238, 240));
            RECT tr = r; tr.left += 10;
            DrawTextW(hdc, kFaceLabel[i], -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(hdc, of);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEMOVE: {
        int i = (GET_Y_LPARAM(lp) - 4) / FL_ROW;
        if (i < 0 || i >= FontFaceCount()) i = -1;
        if (i != g_fontHover) { g_fontHover = i; InvalidateRect(hwnd, nullptr, FALSE); }
        if (!g_fontTracking) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            g_fontTracking = true;
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_fontTracking = false;
        g_fontHover = -1;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_LBUTTONUP: {
        int i = (GET_Y_LPARAM(lp) - 4) / FL_ROW;
        if (i >= 0 && i < FontFaceCount()) {
            g_fontFace = i;
            LogF("font face -> %d", i);
            if (g_edit) {
                SendMessageW(g_edit, WM_SETFONT, (WPARAM)TextFont(g_editFont, g_fontFace), TRUE);
                InvalidateRect(g_edit, nullptr, TRUE);
            }
            if (g_colorbar) InvalidateRect(g_colorbar, nullptr, FALSE);
        }
        HideFontList();
        if (g_edit) SetFocus(g_edit);
        else if (g_activeOverlay && IsWindow(g_activeOverlay)) SetFocus(g_activeOverlay);
        return 0;
    }
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        return TRUE;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void ShowFontList()
{
    if (!g_colorbar) return;
    if (!g_fontWnd) {
        g_fontWnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                    kFontClass, L"", WS_POPUP, 0, 0, 10, 10,
                                    g_colorbar, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!g_fontWnd) return;
    }
    RECT cb; GetWindowRect(g_colorbar, &cb);
    int x = cb.left + FontX();
    int y = cb.top + CB_H1 + 32;
    int h = FontFaceCount() * FL_ROW + 8;
    MONITORINFO mi{ sizeof(mi) };
    HMONITOR hm = MonitorFromPoint(POINT{ x, y }, MONITOR_DEFAULTTONEAREST);
    if (GetMonitorInfoW(hm, &mi) && y + h > mi.rcWork.bottom)
        y = cb.top + CB_H1 + 2 - h - 2;   // 放不下就翻到按钮上方
    SetWindowPos(g_fontWnd, HWND_TOPMOST, x, y, FL_W, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(g_fontWnd, nullptr, FALSE);
}

// 色板悬停命中：给每个格子配提示文案
static bool CbarCellAt(int x, int y, RECT& r, wchar_t* txt, size_t cap)
{
    int cy1 = CB_H1 / 2;
    if (g_tool != T_TEXT) {
        for (int j = 0; j < 5; ++j) {
            if (x >= WidthX(j) && x < WidthX(j) + CB_SW && y >= 4 && y < CB_H1 - 4) {
                r = RECT{ WidthX(j), 4, WidthX(j) + CB_SW, CB_H1 - 4 };
                if (g_tool == T_MOSAIC) swprintf_s(txt, cap, L"模糊程度 %dpx", kWidths[j] + 5);
                else                    swprintf_s(txt, cap, L"线宽 %dpx", kWidths[j]);
                return true;
            }
        }
    }
    if (g_tool == T_MOSAIC) {
        static const wchar_t* kStyleName[4] = { L"传统马赛克", L"高斯模糊", L"粗颗粒", L"噪点磨砂" };
        for (int i = 0; i < 4; ++i) {
            if (x >= SwatchX(i) && x < SwatchX(i) + CB_SW && y >= cy1 - CB_SW / 2 && y < cy1 + CB_SW / 2) {
                r = RECT{ SwatchX(i), cy1 - CB_SW / 2, SwatchX(i) + CB_SW, cy1 + CB_SW / 2 };
                wcscpy_s(txt, cap, kStyleName[i]);
                return true;
            }
        }
        return false;
    }
    for (int i = 0; i < 6; ++i) {
        if (x >= SwatchX(i) && x < SwatchX(i) + CB_SW && y >= cy1 - CB_SW / 2 && y < cy1 + CB_SW / 2) {
            r = RECT{ SwatchX(i), cy1 - CB_SW / 2, SwatchX(i) + CB_SW, cy1 + CB_SW / 2 };
            swprintf_s(txt, cap, L"推荐色 #%02X%02X%02X",
                       GetRValue(kPalette[i]), GetGValue(kPalette[i]), GetBValue(kPalette[i]));
            return true;
        }
    }
    if (x >= SwatchX(6) && x < SwatchX(6) + CB_SW && y >= cy1 - CB_SW / 2 && y < cy1 + CB_SW / 2) {
        r = RECT{ SwatchX(6), cy1 - CB_SW / 2, SwatchX(6) + CB_SW, cy1 + CB_SW / 2 };
        wcscpy_s(txt, cap, L"自定义颜色…");
        return true;
    }
    if (g_tool == T_TEXT) {
        if (x >= BgNoneX() && x < BgNoneX() + CB_SW && y >= cy1 - CB_SW / 2 && y < cy1 + CB_SW / 2) {
            r = RECT{ BgNoneX(), cy1 - CB_SW / 2, BgNoneX() + CB_SW, cy1 + CB_SW / 2 };
            wcscpy_s(txt, cap, L"透明背景");
            return true;
        }
        if (x >= BgColorX() && x < BgColorX() + CB_SW && y >= cy1 - CB_SW / 2 && y < cy1 + CB_SW / 2) {
            r = RECT{ BgColorX(), cy1 - CB_SW / 2, BgColorX() + CB_SW, cy1 + CB_SW / 2 };
            wcscpy_s(txt, cap, L"文字底色…");
            return true;
        }
        int y2 = CB_H1 + 2;
        if (x >= FontX() && x < FontX() + FONT_W && y >= y2 && y < y2 + 30) {
            r = RECT{ FontX(), y2, FontX() + FONT_W, y2 + 30 };
            wcscpy_s(txt, cap, L"选择字体");
            return true;
        }
        int sx = SpinX();
        if (y >= y2 + 1 && y < y2 + 29) {
            if (x >= sx && x < sx + SPIN_EDIT) {
                r = RECT{ sx, y2 + 1, sx + SPIN_EDIT, y2 + 29 };
                wcscpy_s(txt, cap, L"字号（8–120）");
                return true;
            }
            if (x >= sx + SPIN_EDIT && x < sx + SPIN_EDIT + SPIN_BTNW) {
                bool up = y < y2 + 15;
                r = RECT{ sx + SPIN_EDIT, up ? y2 + 1 : y2 + 15,
                          sx + SPIN_EDIT + SPIN_BTNW, up ? y2 + 15 : y2 + 29 };
                wcscpy_s(txt, cap, up ? L"增大字号" : L"减小字号");
                return true;
            }
        }
    }
    return false;
}

static LRESULT CALLBACK ColorbarProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        PaintColorbar(hwnd, hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;

    case WM_COMMAND:
        if ((HWND)lp == g_editSize && HIWORD(wp) == EN_CHANGE && !g_sizeGuard) {
            wchar_t buf[16]{};
            GetWindowTextW(g_editSize, buf, 16);
            int v = _wtoi(buf);
            if (v >= 8 && v <= 120) {
                g_fontH = v;
                LogF("font -> %d", g_fontH);
                if (g_edit) {
                    g_editFont = g_fontH;
                    SendMessageW(g_edit, WM_SETFONT, (WPARAM)TextFont(g_fontH, g_fontFace), TRUE);
                    InvalidateRect(g_edit, nullptr, TRUE);
                }
                if (g_colorbar) InvalidateRect(g_colorbar, nullptr, FALSE);
            }
            return 0;
        }
        break;

    case WM_LBUTTONDOWN: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        KillTimer(hwnd, TIP_TIMER);
        HideTip();

        int cy1 = CB_H1 / 2;
        if (g_tool != T_TEXT) {
            for (int j = 0; j < 5; ++j) {
                if (x >= WidthX(j) && x < WidthX(j) + CB_SW && y >= 4 && y < CB_H1 - 4) {
                    HidePicker(); HideFontList();
                    g_width = kWidths[j];
                    LogF("width -> %d", g_width);
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
            }
        }
        if (g_tool == T_MOSAIC) {
            for (int i = 0; i < 4; ++i) {
                if (x >= SwatchX(i) && x < SwatchX(i) + CB_SW &&
                    y >= cy1 - CB_SW / 2 && y < cy1 + CB_SW / 2) {
                    HidePicker(); HideFontList();
                    g_mosaicStyle = i;
                    LogF("mosaic style -> %d", i);
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
            }
            return 0;
        }
        for (int i = 0; i < 6; ++i) {
            if (x >= SwatchX(i) && x < SwatchX(i) + CB_SW &&
                y >= cy1 - CB_SW / 2 && y < cy1 + CB_SW / 2) {
                HidePicker(); HideFontList();
                g_color = kPalette[i];
                LogF("color -> %06X", (unsigned)g_color);
                if (g_edit) { InvalidateRect(g_edit, nullptr, TRUE); SetFocus(g_edit); }
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }
        if (x >= SwatchX(6) && x < SwatchX(6) + CB_SW &&
            y >= cy1 - CB_SW / 2 && y < cy1 + CB_SW / 2) {
            HideFontList();
            // 取色器开着时再点：取色器和整条面板一起收起
            if (PickerVisible() && g_pickTarget == 0) HidePicker();   // 再点只收取色器，面板保留
            else ShowPicker(0);
            return 0;
        }
        if (g_tool == T_TEXT) {
            if (x >= BgNoneX() && x < BgNoneX() + CB_SW && y >= cy1 - CB_SW / 2 && y < cy1 + CB_SW / 2) {
                HidePicker(); HideFontList();
                g_textBg = CLR_NONE;
                LogF("text bg -> none");
                if (g_edit) InvalidateRect(g_edit, nullptr, TRUE);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (x >= BgColorX() && x < BgColorX() + CB_SW && y >= cy1 - CB_SW / 2 && y < cy1 + CB_SW / 2) {
                HideFontList();
                if (PickerVisible() && g_pickTarget == 1) HidePicker();   // 再点只收取色器，面板保留
                else ShowPicker(1);
                return 0;
            }
            int y2 = CB_H1 + 2;
            if (x >= FontX() && x < FontX() + FONT_W && y >= y2 && y < y2 + 30) {
                HidePicker();
                if (FontListVisible()) HideFontList();
                else ShowFontList();
                return 0;
            }
            int sx = SpinX();
            if (y >= y2 + 1 && y < y2 + 29 && x >= sx + SPIN_EDIT && x < sx + SPIN_EDIT + SPIN_BTNW) {
                HidePicker(); HideFontList();
                bool up = y < y2 + 15;
                g_fontH = up ? std::min(120, g_fontH + 2) : std::max(8, g_fontH - 2);
                LogF("font -> %d", g_fontH);
                ApplyFontSize();
                return 0;
            }
        }
        HidePicker(); HideFontList();
        return 0;
    }
    case WM_MOUSEMOVE: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        RECT r{}; wchar_t txt[128];
        if (CbarCellAt(x, y, r, txt, 128)) {
            if (!EqualRect(&r, &g_cbHoverRect)) {
                g_cbHoverRect = r;
                KillTimer(hwnd, TIP_TIMER);
                HideTip();
                SetTimer(hwnd, TIP_TIMER, 420, nullptr);
            }
        } else if (!IsRectEmpty(&g_cbHoverRect)) {
            g_cbHoverRect = {};
            KillTimer(hwnd, TIP_TIMER);
            HideTip();
        }
        if (!g_cbTracking) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            g_cbTracking = true;
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_cbTracking = false;
        g_cbHoverRect = {};
        KillTimer(hwnd, TIP_TIMER);
        HideTip();
        return 0;
    case WM_TIMER:
        if (wp == TIP_TIMER) {
            KillTimer(hwnd, TIP_TIMER);
            POINT pt; GetCursorPos(&pt);
            RECT wr; GetWindowRect(hwnd, &wr);
            RECT r{}; wchar_t txt[128];
            if (CbarCellAt(pt.x - wr.left, pt.y - wr.top, r, txt, 128)) {
                OffsetRect(&r, wr.left, wr.top);
                ShowTipAt(txt, r, true);
            }
        }
        return 0;
    case WM_LBUTTONUP:
        if (g_edit) SetFocus(g_edit);
        else if (g_activeOverlay && IsWindow(g_activeOverlay)) SetFocus(g_activeOverlay);
        return 0;
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        return TRUE;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------- 覆盖层绘制 ----------------
static bool ShouldShowMag(POINT cursor)
{
    if (g_magSuppress) return false;
    if (g_edit) return false;                 // 正在输入文字时不挡视线
    if (!g_hasSel) return true;
    // 工具激活时也要显示：用户要靠它判断像素位置（缩放/绘制/移动都放行）
    return true;
}

static void InvalidateVirt(RECT v)
{
    for (int i = 0; i < (int)g_mons.size() && i < (int)g_overlays.size(); ++i) {
        RECT in;
        if (!IntersectRect(&in, &v, &g_mons[i].rect)) continue;
        RECT lc{ in.left - g_mons[i].rect.left, in.top - g_mons[i].rect.top,
                 in.right - g_mons[i].rect.left, in.bottom - g_mons[i].rect.top };
        HWND h = g_overlays[i];
        if (IsWindow(h)) InvalidateRect(h, &lc, FALSE);
    }
}

// 光标移动时只刷新“放大镜旧位置 + 新位置”，不再整屏重绘
static void RefreshCursorVisual()
{
    POINT p{};
    GetCursorPos(&p);

    if (g_magValid) {
        InvalidateVirt(g_magAll);
        g_magValid = false;
    }

    int mi = MonitorIndexAt(p);
    if (mi < 0 || !ShouldShowMag(p)) return;

    MagInfo g = MagnifierGeom(mi, p);
    if (!g.shown) return;
    InvalidateVirt(g.all);
    g_magAll   = g.all;
    g_magValid = true;
}

static void DrawOverlay(HWND hwnd, HDC hdc, int idx)
{
    const MonitorGrab& m = g_mons[idx];

    // 底：整屏压暗副本（一次 BitBlt，取代原来的逐帧多次 AlphaBlend）
    if (m.dimDc) BitBlt(hdc, 0, 0, m.w, m.h, m.dimDc, 0, 0, SRCCOPY);
    else         BitBlt(hdc, 0, 0, m.w, m.h, m.dc,    0, 0, SRCCOPY);

    POINT cursor{};
    GetCursorPos(&cursor);
    bool cursorHere = (MonitorIndexAt(cursor) == idx);

    if (!g_hasSel) {
        if (g_haveHover) {
            RECT hs{ g_hoverRect.left - m.rect.left, g_hoverRect.top - m.rect.top,
                     g_hoverRect.right - m.rect.left, g_hoverRect.bottom - m.rect.top };
            RECT hc{ std::max<LONG>(0, hs.left), std::max<LONG>(0, hs.top),
                     std::min<LONG>(m.w, hs.right), std::min<LONG>(m.h, hs.bottom) };

            // 把要选的窗口从压暗层里“点亮”
            BlitLit(hdc, m, hc.left, hc.top, hc.right - hc.left, hc.bottom - hc.top);
            DrawFrame(hdc, hs, false);

            POINT tl{ g_hoverRect.left, g_hoverRect.top };
            if (tl.x >= m.rect.left && tl.x < m.rect.right &&
                tl.y >= m.rect.top && tl.y < m.rect.bottom) {
                wchar_t txt[64];
                swprintf_s(txt, L"%d × %d   单击采纳",
                           (int)(g_hoverRect.right - g_hoverRect.left),
                           (int)(g_hoverRect.bottom - g_hoverRect.top));
                int x = hs.left, y = hs.top - 30;
                if (y < 4) y = hs.top + 6;
                DrawLabelBox(hdc, x, y, txt, g_fontLabel);
            }
        } else if (idx == 0) {
            const wchar_t* hint = L"拖拽选择区域    悬停单击选窗口    Enter 复制    Ctrl+S 保存    Esc 取消";
            int tw = 0;
            HGDIOBJ of = SelectObject(hdc, g_fontLabel);
            SIZE sz{};
            GetTextExtentPoint32W(hdc, hint, (int)wcslen(hint), &sz);
            tw = sz.cx + 14;
            SelectObject(hdc, of);
            DrawLabelBox(hdc, (m.w - tw) / 2, 48, hint, g_fontLabel);
        }
        if (cursorHere && ShouldShowMag(cursor)) DrawMagnifier(hdc, idx, cursor, MagnifierGeom(idx, cursor));
        return;
    }

    RECT ls{ g_sel.left - m.rect.left, g_sel.top - m.rect.top,
             g_sel.right - m.rect.left, g_sel.bottom - m.rect.top };
    RECT lsClipped{ std::max<LONG>(0, ls.left), std::max<LONG>(0, ls.top),
                    std::min<LONG>(m.w, ls.right), std::min<LONG>(m.h, ls.bottom) };

    // 选区恢复原亮度
    BlitLit(hdc, m, lsClipped.left, lsClipped.top,
            lsClipped.right - lsClipped.left, lsClipped.bottom - lsClipped.top);

    // 标注裁剪在选区内
    int saved = SaveDC(hdc);
    IntersectClipRect(hdc, lsClipped.left, lsClipped.top, lsClipped.right, lsClipped.bottom);
    DrawShapes(hdc, POINT{ m.rect.left, m.rect.top });

    // 正在拉文本框时给个虚线预览
    if (g_dragMode == 5 && g_pendingActive) {
        HPEN dash = CreatePen(PS_DASH, 1, RGB(47, 111, 237));
        HGDIOBJ op = SelectObject(hdc, dash);
        HGDIOBJ ob = SelectObject(hdc, GetStockObject(NULL_BRUSH));
        RECT r{ std::min(g_pending.a.x, g_pending.b.x) - m.rect.left,
                std::min(g_pending.a.y, g_pending.b.y) - m.rect.top,
                std::max(g_pending.a.x, g_pending.b.x) - m.rect.left,
                std::max(g_pending.a.y, g_pending.b.y) - m.rect.top };
        Rectangle(hdc, r.left, r.top, r.right, r.bottom);
        SelectObject(hdc, ob);
        SelectObject(hdc, op);
        DeleteObject(dash);
    }
    RestoreDC(hdc, saved);

    DrawFrame(hdc, ls, g_dragMode == 0);

    // 文本框编辑态描边（EDIT 内缩 2px，边框落在父窗口上）
    if (g_edit && g_editIdx == idx) {
        RECT r{ g_editBox.left - m.rect.left, g_editBox.top - m.rect.top,
                g_editBox.right - m.rect.left, g_editBox.bottom - m.rect.top };
        HPEN bp = CreatePen(PS_SOLID, 1, RGB(47, 111, 237));
        HGDIOBJ op = SelectObject(hdc, bp);
        HGDIOBJ ob = SelectObject(hdc, GetStockObject(NULL_BRUSH));
        Rectangle(hdc, r.left, r.top, r.right, r.bottom);
        SelectObject(hdc, ob);
        SelectObject(hdc, op);
        DeleteObject(bp);
    }

    // 尺寸标签只画在选区左上角所在屏
    RECT monitor = m.rect;
    POINT tl{ g_sel.left, g_sel.top };
    if (tl.x >= monitor.left && tl.x < monitor.right && tl.y >= monitor.top && tl.y < monitor.bottom) {
        wchar_t txt[64];
        swprintf_s(txt, L"%d × %d", g_sel.right - g_sel.left, g_sel.bottom - g_sel.top);
        int x = ls.left, y = ls.top - 30;
        if (y < 4) y = ls.top + 6;
        DrawLabelBox(hdc, x, y, txt, g_fontLabel);
    }

    if (cursorHere && ShouldShowMag(cursor)) DrawMagnifier(hdc, idx, cursor, MagnifierGeom(idx, cursor));
}

// ---------------- 命中测试 ----------------
static int HitHandle(RECT r, POINT p)
{
    // 整条边框都可抓：外侧 8px、内侧最多 4px；四角优先。
    // 小选区内侧容差按尺寸收缩，避免四角/对边互相吞并。
    const int kOut = 8;
    int w = r.right - r.left, h = r.bottom - r.top;
    int inX = std::min(4, w / 4), inY = std::min(4, h / 4);
    bool nearL = p.x >= r.left - kOut   && p.x <= r.left + inX;
    bool nearR = p.x >= r.right - inX   && p.x <= r.right + kOut;
    bool nearT = p.y >= r.top - kOut    && p.y <= r.top + inY;
    bool nearB = p.y >= r.bottom - inY  && p.y <= r.bottom + kOut;
    bool bandY = p.y >= r.top - kOut && p.y <= r.bottom + kOut;
    bool bandX = p.x >= r.left - kOut && p.x <= r.right + kOut;
    if (nearL && nearT) return 0;
    if (nearR && nearT) return 2;
    if (nearR && nearB) return 4;
    if (nearL && nearB) return 6;
    if (nearT && bandX) return 1;
    if (nearR && bandY) return 3;
    if (nearB && bandX) return 5;
    if (nearL && bandY) return 7;
    return -1;
}

static void ApplyResize(POINT p)
{
    RECT r = g_sel;
    switch (g_dragHandle) {
    case 0: r.left = p.x; r.top = p.y; break;
    case 1: r.top = p.y; break;
    case 2: r.right = p.x; r.top = p.y; break;
    case 3: r.right = p.x; break;
    case 4: r.right = p.x; r.bottom = p.y; break;
    case 5: r.bottom = p.y; break;
    case 6: r.left = p.x; r.bottom = p.y; break;
    case 7: r.left = p.x; break;
    default: break;
    }
    if (r.left > r.right) std::swap(r.left, r.right);
    if (r.top > r.bottom) std::swap(r.top, r.bottom);
    r = ClampRect(r);
    if (r.right - r.left < 2) r.right = r.left + 2;
    if (r.bottom - r.top < 2) r.bottom = r.top + 2;
    g_sel = r;
}

// ---------------- 选区 / 标注整体移动 ----------------
static RECT g_selSnap{ 0, 0, 0, 0 };
static std::vector<Shape> g_shapesSnap;
static int  g_moveIdx = -1;          // Ctrl 拖动时被选中的标注下标

static void OffsetShape(Shape& s, int dx, int dy)
{
    s.a.x += dx; s.a.y += dy;
    s.b.x += dx; s.b.y += dy;
    for (auto& q : s.pts) { q.x += dx; q.y += dy; }
}

// 判断点在标注上（框选内部或线条附近）
static bool ShapeHit(const Shape& s, POINT p)
{
    int pad = std::max(4, s.width);
    if (s.type == T_PEN) {
        for (auto& q : s.pts)
            if (abs(q.x - p.x) <= pad && abs(q.y - p.y) <= pad) return true;
        return false;
    }
    if (s.type == T_LINE || s.type == T_ARROW) {
        int x1 = s.a.x, y1 = s.a.y, x2 = s.b.x, y2 = s.b.y;
        int dx = x2 - x1, dy = y2 - y1;
        int len2 = dx * dx + dy * dy;
        if (!len2) return abs(p.x - x1) <= pad && abs(p.y - y1) <= pad;
        int t = ((p.x - x1) * dx + (p.y - y1) * dy) * 100 / len2;
        t = std::max(0, std::min(100, t));
        int px = x1 + dx * t / 100, py = y1 + dy * t / 100;
        return abs(p.x - px) <= pad && abs(p.y - py) <= pad;
    }
    RECT r = Normalize(s.a, s.b);
    InflateRect(&r, pad, pad);
    return PtInRect(&r, p) != 0;
}

static RECT ShapeBox(const Shape& s)
{
    RECT r = Normalize(s.a, s.b);
    for (auto& q : s.pts) {
        r.left = std::min<LONG>(r.left, q.x);  r.top = std::min<LONG>(r.top, q.y);
        r.right = std::max<LONG>(r.right, q.x); r.bottom = std::max<LONG>(r.bottom, q.y);
    }
    return r;
}

// Shift 约束：矩形/椭圆 → 正方形/正圆；直线/箭头 → 水平或竖直
static POINT ShiftConstrain(const Shape& s, POINT q)
{
    if (!(GetKeyState(VK_SHIFT) & 0x8000)) return q;
    int dx = q.x - s.a.x, dy = q.y - s.a.y;
    if (s.type == T_RECT || s.type == T_ELLIPSE) {
        int m = std::max(abs(dx), abs(dy));
        q.x = s.a.x + (dx < 0 ? -m : m);
        q.y = s.a.y + (dy < 0 ? -m : m);
    } else if (s.type == T_LINE || s.type == T_ARROW) {
        if (abs(dx) >= abs(dy)) q.y = s.a.y;
        else                    q.x = s.a.x;
    }
    return q;
}

// ---------------- 文字输入 ----------------
static void ClampToSel(RECT& r)
{
    r.left   = std::max(r.left, g_sel.left);
    r.top    = std::max(r.top, g_sel.top);
    r.right  = std::min(r.right, g_sel.right);
    r.bottom = std::min(r.bottom, g_sel.bottom);
    if (r.right - r.left < 12) r.right = std::min<LONG>(g_sel.right, r.left + 12);
    if (r.bottom - r.top < 12) r.bottom = std::min<LONG>(g_sel.bottom, r.top + 12);
}

static void CommitText()
{
    if (!g_edit) return;
    HWND h = g_edit;
    g_edit = nullptr;

    wchar_t buf[2048]{};
    GetWindowTextW(h, buf, 2048);

    RECT box = g_editBox;
    int  fh  = g_editFont;

    DestroyWindow(h);
    g_editIdx = -1;

    std::wstring t = buf;
    while (!t.empty() && (t.back() == L'\r' || t.back() == L'\n' || t.back() == L' ' || t.back() == L'\t'))
        t.pop_back();

    if (!t.empty()) {
        Shape s;
        s.type  = T_TEXT;
        s.color = g_color;
        s.fontH = fh;
        s.a = POINT{ box.left,  box.top };
        s.b = POINT{ box.right, box.bottom };
        s.text = t;
        s.fontFace = g_fontFace;
        s.bg = g_textBg;
        g_shapes.push_back(s);
        g_redo.clear();
        LogF("text: %d chars, font %d, box %ldx%ld", (int)t.size(), fh,
             box.right - box.left, box.bottom - box.top);
    }
    RefreshOverlays();
    UpdateToolbar();
}

static void CancelText()
{
    if (!g_edit) return;
    HWND h = g_edit;
    g_edit = nullptr;
    g_editIdx = -1;
    DestroyWindow(h);
    RefreshOverlays();
}

static LRESULT CALLBACK EditProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_KEYDOWN) {
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if (w == VK_ESCAPE) { CancelText(); return 0; }
        if (w == VK_RETURN && ctrl) { CommitText(); return 0; }   // 普通 Enter 换行
    }
    // 透明底：输入框背景直接贴冻结画面，不用黑底
    if (m == WM_ERASEBKGND && g_textBg == CLR_NONE) {
        HDC dc = (HDC)w;
        if (g_editIdx >= 0 && g_editIdx < (int)g_mons.size()) {
            const MonitorGrab& mg = g_mons[g_editIdx];
            RECT wr{};
            GetWindowRect(h, &wr);
            if (mg.dc) {
                BitBlt(dc, 0, 0, wr.right - wr.left, wr.bottom - wr.top, mg.dc,
                       wr.left - mg.rect.left, wr.top - mg.rect.top, SRCCOPY);
                return 1;
            }
        }
        return 1;
    }
    // 焦点跑到自己的工具栏 / 色板上（改字号、改颜色）时不算结束输入
    if (m == WM_KILLFOCUS) {
        HWND nf = (HWND)l;
        DWORD pid = 0;
        if (nf) GetWindowThreadProcessId(nf, &pid);
        // nf==NULL：点到工具栏/色板这类不激活窗口，焦点被系统清空，不算结束输入
        if (nf && pid != GetCurrentProcessId()) CommitText();
    }
    return CallWindowProcW(g_editProc, h, m, w, l);
}

// 在 boxVirt 处开一个多行输入框（内缩 2px，边框由父窗口绘制）
static void StartTextEdit(HWND owner, RECT boxVirt)
{
    CommitText();
    int idx = (int)GetWindowLongPtrW(owner, GWLP_USERDATA);
    if (idx < 0 || idx >= (int)g_mons.size()) return;
    const MonitorGrab& m = g_mons[idx];

    ClampToSel(boxVirt);
    g_editBox  = boxVirt;
    g_editIdx  = idx;
    g_editFont = g_fontH;

    int lx = boxVirt.left - m.rect.left + 2;
    int ly = boxVirt.top - m.rect.top + 2;
    int lw = (boxVirt.right - boxVirt.left) - 4;
    int lh = (boxVirt.bottom - boxVirt.top) - 4;
    if (lw < 16) lw = 16;
    if (lh < 16) lh = 16;

    g_edit = CreateWindowExW(0, L"EDIT", L"",
                             WS_CHILD | WS_VISIBLE | ES_LEFT | ES_MULTILINE |
                             ES_AUTOVSCROLL | ES_NOHIDESEL | ES_WANTRETURN,
                             lx, ly, lw, lh, owner, (HMENU)1001,
                             GetModuleHandleW(nullptr), nullptr);
    if (!g_edit) { g_editIdx = -1; return; }

    SendMessageW(g_edit, WM_SETFONT, (WPARAM)TextFont(g_editFont, g_fontFace), TRUE);
    SendMessageW(g_edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(2, 2));
    SendMessageW(g_edit, EM_SETLIMITTEXT, 2000, 0);
    g_editProc = (WNDPROC)SetWindowLongPtrW(g_edit, GWLP_WNDPROC, (LONG_PTR)EditProc);
    SetFocus(g_edit);
    HideToolbar();                 // 输入时收起工具栏，避免挡住文本框
    InvalidateRect(owner, nullptr, FALSE);
    LogF("text edit: box %ldx%ld font %d", boxVirt.right - boxVirt.left,
         boxVirt.bottom - boxVirt.top, g_editFont);
}

// ---------------- 覆盖层窗口过程 ----------------
// 另存为：覆盖层是 TOPMOST，保存框必须指定 owner 且临时把覆盖层降级，否则会被压在下面看不见
static bool SaveWithDialog(HWND owner)
{
    HideToolbar();
    g_magSuppress = true;          // 模态期间不画放大镜，免得贴在对话框上面
    RefreshOverlays();

    // 对话框以覆盖层为 owner，会插在 owner 之上，冻结画面不用撤 topmost
    bool ok = SaveSelectionAs(owner);

    if (owner && IsWindow(owner)) SetForegroundWindow(owner);
    g_magSuppress = false;
    RefreshOverlays();
    UpdateToolbar();

    // 另存为会临时把 shell 命名空间加载进来，收尾把工作集还回去
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
    LogMem("after save dialog");
    return ok;
}

static LRESULT CALLBACK OverlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    int idx = (int)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (idx < 0 || idx >= (int)g_mons.size()) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        double t0 = NowMs();
        HDC hdc = BeginPaint(hwnd, &ps);
        const MonitorGrab& m = g_mons[idx];
        if (m.bufDc) {
            // 全画在离屏缓冲里，最后一次 BitBlt 上屏：光标拖动时不再逐图元闪烁
            DrawOverlay(hwnd, m.bufDc, idx);
            RECT r = ps.rcPaint;
            if (IsRectEmpty(&r)) r = RECT{ 0, 0, m.w, m.h };
            r.left   = std::max<LONG>(0, r.left);
            r.top    = std::max<LONG>(0, r.top);
            r.right  = std::min<LONG>(m.w, r.right);
            r.bottom = std::min<LONG>(m.h, r.bottom);
            if (r.right > r.left && r.bottom > r.top)
                BitBlt(hdc, r.left, r.top, r.right - r.left, r.bottom - r.top,
                       m.bufDc, r.left, r.top, SRCCOPY);
        } else {
            DrawOverlay(hwnd, hdc, idx);
        }
        EndPaint(hwnd, &ps);
        g_paintSum += NowMs() - t0;
        ++g_paintN;

        if (g_firstPaint) {
            g_firstPaint = false;
            DwmFlush();
            LogF("hotkey->visible %.1f ms (capture %.1f ms)", MsSince(g_tHotkey), g_capMs);
        }
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_SETCURSOR: {
        static const wchar_t* kResizeCur[8] = {
            IDC_SIZENWSE, IDC_SIZENS, IDC_SIZENESW, IDC_SIZEWE,
            IDC_SIZENWSE, IDC_SIZENS, IDC_SIZENESW, IDC_SIZEWE
        };
        if (g_eyedrop) SetCursor(LoadCursorW(nullptr, IDC_CROSS));
        else if (g_dragMode == 3 && g_dragHandle >= 0) SetCursor(LoadCursorW(nullptr, kResizeCur[g_dragHandle]));
        else if (g_dragMode == 2 || g_dragMode == 6) SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
        else if (g_tool == T_MOVE && g_hasSel) SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
        else if (g_hasSel && !g_edit) {
            POINT pt; GetCursorPos(&pt);
            int h = HitHandle(g_sel, pt);
            if (h >= 0) SetCursor(LoadCursorW(nullptr, kResizeCur[h]));
            else if (g_tool == T_NONE && PtInRect(&g_sel, pt)) SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
            else SetCursor(LoadCursorW(nullptr, IDC_CROSS));
        }
        else SetCursor(LoadCursorW(nullptr, IDC_CROSS));
        return TRUE;
    }

    case WM_LBUTTONDOWN: {

        // 正在输入文字时，点一下只负责“结束输入”，不再顺手开始新的动作
        if (g_edit) {
            CommitText();
            SetFocus(hwnd);
            return 0;
        }

        // 吸管模式：点击屏幕任意位置取色，然后重开取色面板
        if (g_eyedrop) {
            POINT s;
            GetCursorPos(&s);
            g_eyedrop = false;
            bool ok = false;
            COLORREF c = SamplePixel(s, &ok);
            if (ok) {
                ApplyPickColor(c);
                SyncPickFromColor(c);
            }
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            ShowPicker(g_pickTarget);
            return 0;
        }
        if (PickerVisible()) {
            HidePicker();            // 点回覆盖层：先收起取色面板
            return 0;
        }
        if (FontListVisible()) {
            HideFontList();
            return 0;
        }

        SetFocus(hwnd);
        g_activeOverlay = hwnd;
        SetCapture(hwnd);
        POINT p;
        GetCursorPos(&p);
        p = ClampPoint(p);

        if (!g_hasSel) {
            g_pressHover     = g_haveHover;
            g_pressHoverRect = g_hoverRect;
            g_dragMode = 1;
            SetCapture(hwnd);
            g_dragStart = p;
            g_sel = ClampRect(RECT{ p.x, p.y, p.x + 2, p.y + 2 });
            g_hasSel = true;
            HideToolbar();
        } else if (g_tool == T_MOVE) {
            // 移动工具：整体平移选区连同所有标注
            bool inSel = PtInRect(&g_sel, p) != 0;
            if (inSel || HitHandle(g_sel, p) >= 0) {
                g_dragMode   = 6;
                g_dragStart  = p;
                g_selSnap    = g_sel;
                g_shapesSnap = g_shapes;
                HideToolbar();
            }
        } else if (g_tool != T_NONE) {
            int h = HitHandle(g_sel, p);
            if (h >= 0 && !(GetKeyState(VK_CONTROL) & 0x8000)) {
                // 工具激活时，边框 / 四角拖拽仍然是调整选区
                g_dragMode = 3;
                g_dragHandle = h;
                HideToolbar();
            } else if (PtInRect(&g_sel, p)) {
                // Ctrl + 左键：选中并拖动单个已有标注（再点一次切换到下层的对象）
                if (GetKeyState(VK_CONTROL) & 0x8000) {
                    int pick = -1;
                    for (int i = (int)g_shapes.size() - 1; i >= 0; --i) {
                        if (!ShapeHit(g_shapes[i], p)) continue;
                        if (i == g_moveIdx) continue;      // 跳过上次选中的，实现轮选
                        pick = i;
                        break;
                    }
                    if (pick < 0) {
                        for (int i = (int)g_shapes.size() - 1; i >= 0; --i)
                            if (ShapeHit(g_shapes[i], p)) { pick = i; break; }
                    }
                    if (pick >= 0) {
                        g_moveIdx    = pick;
                        g_dragMode   = 7;
                        g_dragStart  = p;
                        g_shapesSnap = g_shapes;
                        LogF("layer pick %d/%d", pick + 1, (int)g_shapes.size());
                        RefreshOverlays();
                        return 0;
                    }
                }
                if (g_tool == T_TEXT) {
                    // 文本：按下后拖出文本框，松手才进输入
                    g_dragMode = 5;
                    g_pending.type   = T_TEXT;
                    g_pending.a      = p;
                    g_pending.b      = p;
                    g_pending.color  = g_color;
                    g_pending.fontH  = g_fontH;
                    g_pending.width  = g_width;
                    g_pending.pts.clear();
                    g_pendingActive  = true;
                    HideToolbar();
                } else {
                    g_dragMode = 4;
                    g_pending.type  = g_tool;
                    g_pending.a     = p;
                    g_pending.b     = p;
                    g_pending.color = g_color;
                    g_pending.width = g_width;
                    g_pending.style = g_mosaicStyle;
                    g_pending.pts.clear();
                    g_pending.pts.push_back(p);
                    g_pendingActive = true;
                    HideToolbar();
                }
            } else {
                g_dragMode = 1;
                g_dragStart = p;
                g_sel = RECT{ p.x, p.y, p.x + 1, p.y + 1 };
                HideToolbar();
            }
        } else {
            int h = HitHandle(g_sel, p);
            if (h >= 0) {
                g_dragMode = 3;
                g_dragHandle = h;
                HideToolbar();
            } else if (PtInRect(&g_sel, p)) {
                g_dragMode = 2;
                g_dragStart = p;
                g_selStart = g_sel;
                HideToolbar();
            } else {
                g_dragMode = 1;
                g_dragStart = p;
                g_sel = RECT{ p.x, p.y, p.x + 1, p.y + 1 };
                HideToolbar();
            }
        }
        RefreshOverlays();
        return 0;
    }

    case WM_MOUSEMOVE: {
        POINT p;
        GetCursorPos(&p);

        if (g_dragMode == 1) {
            RECT r = Normalize(g_dragStart, p);
            g_sel = ClampRect(r);
            if (g_sel.right - g_sel.left < 2) g_sel.right = g_sel.left + 2;
            if (g_sel.bottom - g_sel.top < 2) g_sel.bottom = g_sel.top + 2;
            RefreshOverlays();
        } else if (g_dragMode == 2) {
            int dx = p.x - g_dragStart.x;
            int dy = p.y - g_dragStart.y;
            RECT r = g_selStart;
            OffsetRect(&r, dx, dy);
            if (r.left < g_vrect.left) OffsetRect(&r, g_vrect.left - r.left, 0);
            if (r.top < g_vrect.top) OffsetRect(&r, 0, g_vrect.top - r.top);
            if (r.right > g_vrect.right) OffsetRect(&r, g_vrect.right - r.right, 0);
            if (r.bottom > g_vrect.bottom) OffsetRect(&r, 0, g_vrect.bottom - r.bottom);
            g_sel = r;
            RefreshOverlays();
        } else if (g_dragMode == 3) {
            ApplyResize(ClampPoint(p));
            RefreshOverlays();
        } else if (g_dragMode == 4) {
            POINT q = ClampPoint(p);
            if (g_pending.type == T_PEN) {
                if (g_pending.pts.empty() ||
                    abs(q.x - g_pending.pts.back().x) + abs(q.y - g_pending.pts.back().y) >= 2)
                    g_pending.pts.push_back(q);
            }
            q = ShiftConstrain(g_pending, q);
            g_pending.b = q;
            RefreshOverlays();
        } else if (g_dragMode == 6) {
            int dx = p.x - g_dragStart.x, dy = p.y - g_dragStart.y;
            RECT r = g_selSnap;
            OffsetRect(&r, dx, dy);
            if (r.left < g_vrect.left)   { dx += g_vrect.left - r.left;  OffsetRect(&r, g_vrect.left - r.left, 0); }
            if (r.top < g_vrect.top)     { dy += g_vrect.top - r.top;    OffsetRect(&r, 0, g_vrect.top - r.top); }
            if (r.right > g_vrect.right) { dx -= r.right - g_vrect.right; OffsetRect(&r, g_vrect.right - r.right, 0); }
            if (r.bottom > g_vrect.bottom) { dy -= r.bottom - g_vrect.bottom; OffsetRect(&r, 0, g_vrect.bottom - r.bottom); }
            g_sel = r;
            g_shapes = g_shapesSnap;
            for (auto& s : g_shapes) OffsetShape(s, dx, dy);
            RefreshOverlays();
        } else if (g_dragMode == 7) {
            if (g_moveIdx >= 0 && g_moveIdx < (int)g_shapesSnap.size() && g_moveIdx < (int)g_shapes.size()) {
                Shape s = g_shapesSnap[g_moveIdx];
                int dx = p.x - g_dragStart.x, dy = p.y - g_dragStart.y;
                RECT bb = ShapeBox(s);
                if (bb.left + dx < g_sel.left)     dx = g_sel.left - bb.left;
                if (bb.top + dy < g_sel.top)       dy = g_sel.top - bb.top;
                if (bb.right + dx > g_sel.right)   dx = g_sel.right - bb.right;
                if (bb.bottom + dy > g_sel.bottom) dy = g_sel.bottom - bb.bottom;
                OffsetShape(s, dx, dy);
                g_shapes[g_moveIdx] = s;
                RefreshOverlays();
            }
        } else if (g_dragMode == 5) {
            POINT q = ClampPoint(p);
            q.x = std::max(g_sel.left, std::min<LONG>(q.x, g_sel.right));
            q.y = std::max(g_sel.top,  std::min<LONG>(q.y, g_sel.bottom));
            g_pending.b = q;
            RefreshOverlays();
        } else {
            bool hoverChanged = false;
            if (!g_hasSel) hoverChanged = UpdateHover();
            if (hoverChanged) RefreshOverlays();   // 悬停窗口变了才整屏刷
            else RefreshCursorVisual();            // 否则只刷放大镜那一小块
        }
        return 0;
    }

    case WM_LBUTTONUP: {
        if (!g_dragMode) return 0;
        ReleaseCapture();
        POINT p;
        GetCursorPos(&p);

        if (g_dragMode == 1) {
            RECT r = ClampRect(Normalize(g_dragStart, p));
            if (r.right - r.left < 4 || r.bottom - r.top < 4) {
                if (g_pressHover) {
                    g_sel = ClampRect(g_pressHoverRect);   // 单击 → 采纳窗口
                    g_hasSel = true;
                    LogF("adopt window %ld,%ld %ldx%ld", g_sel.left, g_sel.top,
                         g_sel.right - g_sel.left, g_sel.bottom - g_sel.top);
                } else {
                    g_hasSel = false;
                }
            } else {
                g_sel = r;
                g_hasSel = true;
            }
            g_pressHover = false;
        } else if (g_dragMode == 4) {
            POINT q = ClampPoint(p);
            q = ShiftConstrain(g_pending, q);
            g_pending.b = q;
            if (g_pending.type == T_PEN) g_pending.pts.push_back(q);
            bool ok = true;
            if (g_pending.type == T_PEN) ok = g_pending.pts.size() >= 2;
            else ok = (abs(g_pending.b.x - g_pending.a.x) > 2 || abs(g_pending.b.y - g_pending.a.y) > 2);
            if (ok) {
                g_shapes.push_back(g_pending);
                g_redo.clear();
            }
            g_pendingActive = false;
        } else if (g_dragMode == 5) {
            POINT q = ClampPoint(p);
            q.x = std::max(g_sel.left, std::min<LONG>(q.x, g_sel.right));
            q.y = std::max(g_sel.top,  std::min<LONG>(q.y, g_sel.bottom));
            g_pending.b = q;

            RECT box = Normalize(g_pending.a, g_pending.b);
            // 只点了一下没拖：给一个默认大小的文本框
            if (box.right - box.left < 40 || box.bottom - box.top < 18) {
                box.left = std::min<LONG>(g_pending.a.x, g_sel.right - 12);
                box.top  = std::min<LONG>(g_pending.a.y, g_sel.bottom - 12);
                box.right  = box.left + 260;
                box.bottom = box.top + (int)(g_fontH * 2.4) + 6;
                ClampToSel(box);
            }
            g_pendingActive = false;
            g_dragMode = 0;
            g_dragHandle = -1;
            StartTextEdit(hwnd, box);
            RefreshOverlays();
            UpdateToolbar();
            return 0;
        }

        g_dragMode = 0;
        g_dragHandle = -1;
        RefreshOverlays();
        UpdateToolbar();
        return 0;
    }

    case WM_RBUTTONUP:
        PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"cancel by right click");
        return 0;

    case WM_KEYDOWN: {
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if (g_edit) CommitText();      // 焦点被清空后仍能靠键盘收尾

        if (wp == VK_ESCAPE) {
            if (PickerVisible()) { HidePicker(); return 0; }
            if (FontListVisible()) { HideFontList(); return 0; }
            if (g_tool != T_NONE) { SetTool(T_NONE); UpdateToolbar(); return 0; }
            PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"cancel by Esc");
            return 0;
        }
        if (wp == VK_RETURN) {
            PerformAfterAction();          // 按设置：复制 / 保存 / 贴图 / 仅关闭
            PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"after enter");
            return 0;
        }
        if (ctrl && (wp == 'C')) {
            double t0 = NowMs();
            bool ok = CopySelectionToClipboard();
            LogF("clipboard %s in %.1f ms", ok ? "ok" : "FAILED", NowMs() - t0);
            PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"after copy");
            return 0;
        }
        if (ctrl && (wp == 'S')) {
            bool ok = SaveWithDialog(hwnd);
            LogF("save %s", ok ? "ok" : "cancel/fail");
            if (ok) PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"after save");
            return 0;
        }
        if (ctrl && (wp == 'Z')) { UndoShape(); RefreshOverlays(); return 0; }
        if (ctrl && (wp == 'Y')) { RedoShape(); RefreshOverlays(); return 0; }

        if (g_hasSel && (wp == VK_LEFT || wp == VK_RIGHT || wp == VK_UP || wp == VK_DOWN)) {
            int step = shift ? 10 : 1;
            RECT r = g_sel;
            if (wp == VK_LEFT)  { if (r.left - step >= g_vrect.left) OffsetRect(&r, -step, 0); }
            if (wp == VK_RIGHT) { if (r.right + step <= g_vrect.right) OffsetRect(&r, step, 0); }
            if (wp == VK_UP)    { if (r.top - step >= g_vrect.top) OffsetRect(&r, 0, -step); }
            if (wp == VK_DOWN)  { if (r.bottom + step <= g_vrect.bottom) OffsetRect(&r, 0, step); }
            g_sel = r;
            RefreshOverlays();
            UpdateToolbar();
            return 0;
        }
        return 0;
    }

    case WM_CTLCOLOREDIT: {
        HDC hdc = (HDC)wp;
        // 输入时就用最终颜色，所见即所得；颜色太暗时退回白色免得看不见
        int lum = (GetRValue(g_color) * 299 + GetGValue(g_color) * 587 + GetBValue(g_color) * 114) / 1000;
        SetTextColor(hdc, lum < 70 ? RGB(255, 255, 255) : g_color);
        if (g_textBg == CLR_NONE) {
            SetBkMode(hdc, TRANSPARENT);          // 透明底：只画字
            return (LRESULT)GetStockObject(HOLLOW_BRUSH);
        }
        SetBkColor(hdc, g_textBg);
        static HBRUSH br = nullptr;
        static COLORREF brc = 0xFFFFFFFF;
        if (!br || brc != g_textBg) {
            if (br) DeleteObject(br);
            br  = CreateSolidBrush(g_textBg);
            brc = g_textBg;
        }
        return (LRESULT)br;
    }

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ============================================================
//  工具栏
// ============================================================
static const int TB_BTN   = 28;
static const int TB_PAD   = 6;
static const int TB_SEP   = 8;
static const int TB_H     = 36;
static const int TB_COUNT = 14;

static int ButtonX(int i)
{
    int x = TB_PAD;
    for (int k = 0; k < i; ++k) {
        if (k == 8 || k == 10) x += TB_SEP;
        x += TB_BTN;
    }
    return x;
}

static int ToolbarWidth() { return ButtonX(TB_COUNT) + TB_PAD; }

static int ButtonAt(int x, int y)
{
    if (y < TB_PAD || y > TB_PAD + TB_BTN) return -1;
    for (int i = 0; i < TB_COUNT; ++i) {
        int bx = ButtonX(i);
        if (x >= bx && x < bx + TB_BTN) return i;
    }
    return -1;
}

// 实心三角箭头（tip 为尖端，ang 为指向，屏幕坐标）
static void FillTri(HDC hdc, POINT tip, double ang, int size, COLORREF col)
{
    double ux = cos(ang), uy = sin(ang);
    double px = -uy, py = ux;
    POINT p1{ (LONG)(tip.x - ux * size + px * size * 0.62),
              (LONG)(tip.y - uy * size + py * size * 0.62) };
    POINT p2{ (LONG)(tip.x - ux * size - px * size * 0.62),
              (LONG)(tip.y - uy * size - py * size * 0.62) };
    HBRUSH br = CreateSolidBrush(col);
    HGDIOBJ ob = SelectObject(hdc, br);
    HGDIOBJ op = SelectObject(hdc, GetStockObject(NULL_PEN));
    POINT tri[3]{ tip, p1, p2 };
    Polygon(hdc, tri, 3);
    SelectObject(hdc, op);
    SelectObject(hdc, ob);
    DeleteObject(br);
}

// 顶部半圆弧，撤销/重做共用
static void ArcTop(HDC hdc, int cx, int cy, int r, double a0, double a1)
{
    const int seg = 18;
    POINT pts[seg + 1];
    for (int i = 0; i <= seg; ++i) {
        double a = (a0 + (a1 - a0) * i / seg) * 3.14159265358979 / 180.0;
        pts[i].x = (LONG)(cx + r * cos(a));
        pts[i].y = (LONG)(cy + r * sin(a));
    }
    Polyline(hdc, pts, seg + 1);
}

static void DrawIcon(HDC hdc, int idx, int cx, int cy, COLORREF col)
{
    HPEN pen = CreatePen(PS_SOLID, 2, col);
    HGDIOBJ op = SelectObject(hdc, pen);
    HGDIOBJ ob = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    const int s = 7;

    switch (idx) {
    case 0:     // 矩形
        RoundRect(hdc, cx - s, cy - s, cx + s, cy + s, 4, 4);
        break;
    case 1:     // 椭圆
        Ellipse(hdc, cx - s, cy - s, cx + s, cy + s);
        break;
    case 2: {   // 箭头：杆 + 实心箭头
        MoveToEx(hdc, cx - s + 1, cy + s - 1, nullptr);
        LineTo(hdc, cx + s - 1, cy - s + 1);
        FillTri(hdc, POINT{ cx + s,     cy - s     }, -45.0 * 3.14159265 / 180.0, 11, col);
        break;
    }
    case 3:     // 直线
        MoveToEx(hdc, cx - s, cy + s, nullptr);
        LineTo(hdc, cx + s, cy - s);
        break;
    case 4: {   // 画笔：笔杆 + 笔尖
        MoveToEx(hdc, cx - 4, cy + 4, nullptr);
        LineTo(hdc, cx + 4, cy - 4);
        MoveToEx(hdc, cx - 2, cy + 6, nullptr);
        LineTo(hdc, cx + 6, cy - 2);
        MoveToEx(hdc, cx + 5, cy - 5, nullptr);
        LineTo(hdc, cx + 7, cy - 7);
        // 笔尖
        POINT nib[3] = { { cx - s, cy + s }, { cx - 5, cy + 2 }, { cx - 2, cy + 5 } };
        HBRUSH b = CreateSolidBrush(col);
        HGDIOBJ ob2 = SelectObject(hdc, b);
        HGDIOBJ op2 = SelectObject(hdc, GetStockObject(NULL_PEN));
        Polygon(hdc, nib, 3);
        SelectObject(hdc, op2);
        SelectObject(hdc, ob2);
        DeleteObject(b);
        break;
    }
    case 5: {   // 文字
        HGDIOBJ of = SelectObject(hdc, g_fontIcon);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, col);
        RECT r{ cx - s, cy - s - 1, cx + s + 2, cy + s + 2 };
        DrawTextW(hdc, L"T", -1, &r, DT_LEFT | DT_TOP | DT_NOPREFIX | DT_SINGLELINE);
        SelectObject(hdc, of);
        break;
    }
    case 6: {   // 马赛克：3×3 棋盘格
        HBRUSH br = CreateSolidBrush(col);
        HGDIOBJ ob2 = SelectObject(hdc, br);
        HGDIOBJ op2 = SelectObject(hdc, GetStockObject(NULL_PEN));
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                if ((i + j) % 2 == 0)
                    Rectangle(hdc, cx - s + i * 5, cy - s + j * 5,
                              cx - s + i * 5 + 5, cy - s + j * 5 + 5);
        SelectObject(hdc, op2);
        SelectObject(hdc, ob2);
        DeleteObject(br);
        break;
    }
    case 7: {   // 移动：四向箭头
        MoveToEx(hdc, cx - s, cy, nullptr);
        LineTo(hdc, cx + s, cy);
        MoveToEx(hdc, cx, cy - s, nullptr);
        LineTo(hdc, cx, cy + s);
        const double PI = 3.14159265358979;
        FillTri(hdc, POINT{ cx + s + 1, cy }, 0, 7, col);
        FillTri(hdc, POINT{ cx - s - 1, cy }, PI, 7, col);
        FillTri(hdc, POINT{ cx, cy - s - 1 }, -PI / 2, 7, col);
        FillTri(hdc, POINT{ cx, cy + s + 1 }, PI / 2, 7, col);
        break;
    }
    case 8:     // 撤销：向左回转的箭头
    case 9: {   // 重做：向右回转的箭头
        const double R = 7.0;
        double PI = 3.14159265358979;
        if (idx == 8) {
            ArcTop(hdc, cx, cy + 2, (int)R, 200.0, 370.0);
            double a = 200.0 * PI / 180.0;
            POINT tip{ (LONG)(cx + R * cos(a)) - 1, (LONG)(cy + 2 + R * sin(a)) + 2 };
            FillTri(hdc, tip, 110.0 * PI / 180.0, 9, col);
        } else {
            ArcTop(hdc, cx, cy + 2, (int)R, 340.0, 170.0);
            double a = 340.0 * PI / 180.0;
            POINT tip{ (LONG)(cx + R * cos(a)) + 1, (LONG)(cy + 2 + R * sin(a)) + 2 };
            FillTri(hdc, tip, 70.0 * PI / 180.0, 9, col);
        }
        break;
    }
    case 10: {  // 复制：两页纸
        RoundRect(hdc, cx - 3, cy - 3, cx + s + 1, cy + s + 1, 3, 3);
        POINT back[4] = { { cx + 2, cy - s }, { cx - s, cy - s }, { cx - s, cy + 2 }, { cx - s, cy + 2 } };
        Polyline(hdc, back, 3);
        break;
    }
    case 11: {  // 保存：向下装入托盘
        MoveToEx(hdc, cx, cy - s, nullptr);
        LineTo(hdc, cx, cy + 1);
        FillTri(hdc, POINT{ cx, cy + 2 }, 90.0 * 3.14159265 / 180.0, 8, col);
        POINT tray[4] = { { cx - 6, cy + 3 }, { cx - 6, cy + s }, { cx + 6, cy + s }, { cx + 6, cy + 3 } };
        Polyline(hdc, tray, 4);
        break;
    }
    case 12: {  // 贴图：图钉
        MoveToEx(hdc, cx - 4, cy - s + 1, nullptr);
        LineTo(hdc, cx + 4, cy - s + 1);
        MoveToEx(hdc, cx - 3, cy - s + 2, nullptr);
        LineTo(hdc, cx - 3, cy + 1);
        MoveToEx(hdc, cx + 3, cy - s + 2, nullptr);
        LineTo(hdc, cx + 3, cy + 1);
        MoveToEx(hdc, cx - 5, cy + 1, nullptr);
        LineTo(hdc, cx + 5, cy + 1);
        MoveToEx(hdc, cx, cy + 2, nullptr);
        LineTo(hdc, cx, cy + s);
        break;
    }
    case 13:    // 关闭
        MoveToEx(hdc, cx - s + 1, cy - s + 1, nullptr);
        LineTo(hdc, cx + s - 1, cy + s - 1);
        MoveToEx(hdc, cx + s - 1, cy - s + 1, nullptr);
        LineTo(hdc, cx - s + 1, cy + s - 1);
        break;
    default:
        break;
    }

    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(pen);
}

static void PaintToolbar(HWND hwnd, HDC hdc)
{
    RECT rc;
    GetClientRect(hwnd, &rc);

    HBRUSH bg = CreateSolidBrush(RGB(35, 37, 41));
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(62, 65, 72));
    HGDIOBJ op = SelectObject(hdc, pen);
    HGDIOBJ ob = SelectObject(hdc, bg);
    RoundRect(hdc, 0, 0, rc.right, rc.bottom, 8, 8);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(bg);
    DeleteObject(pen);

    for (int i = 0; i < TB_COUNT; ++i) {
        int bx = ButtonX(i);
        bool active = (i < 8 && (int)g_tool == i + 1);
        bool enabled = true;
        if (i == 8) enabled = !g_shapes.empty();
        if (i == 9) enabled = !g_redo.empty();

        if (active || g_hoverBtn == i) {
            HBRUSH b = CreateSolidBrush(active ? RGB(47, 111, 237) : RGB(56, 59, 66));
            HGDIOBJ ob2 = SelectObject(hdc, b);
            HGDIOBJ op2 = SelectObject(hdc, GetStockObject(NULL_PEN));
            RoundRect(hdc, bx + 2, TB_PAD + 2, bx + TB_BTN - 2, TB_PAD + TB_BTN - 2, 6, 6);
            SelectObject(hdc, op2);
            SelectObject(hdc, ob2);
            DeleteObject(b);
        }

        COLORREF col = enabled ? RGB(238, 238, 240) : RGB(104, 108, 116);
        DrawIcon(hdc, i, bx + TB_BTN / 2, TB_PAD + TB_BTN / 2 + 1, col);
    }
}

// ---------------- 悬浮提示 ----------------
static const wchar_t* kTipClass = L"SSTipWnd";
static HWND g_tipWnd = nullptr;
static wchar_t g_tipText[128] = L"";

static const wchar_t* kTipText[TB_COUNT] = {
    L"矩形",            L"椭圆",          L"箭头",          L"直线",
    L"画笔",            L"文字（拖动拉出文本框）",            L"马赛克",
    L"移动选区（连同标注一起拖动）",
    L"撤销   Ctrl+Z",   L"重做   Ctrl+Y",
    L"复制到剪贴板   Ctrl+C",
    L"另存为…   Ctrl+S",
    L"贴图到屏幕",
    L"关闭   Esc"
};

static void PaintTip(HWND hwnd, HDC hdc)
{
    RECT rc;
    GetClientRect(hwnd, &rc);

    HBRUSH bg  = CreateSolidBrush(RGB(28, 29, 33));
    HPEN   pen = CreatePen(PS_SOLID, 1, RGB(74, 78, 86));
    HGDIOBJ op = SelectObject(hdc, pen);
    HGDIOBJ ob = SelectObject(hdc, bg);
    RoundRect(hdc, 0, 0, rc.right, rc.bottom, 8, 8);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(bg);
    DeleteObject(pen);

    if (!g_tipText[0]) return;

    HFONT f = g_fontTip ? g_fontTip : (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    HGDIOBJ of = SelectObject(hdc, f);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(232, 233, 236));
    DrawTextW(hdc, g_tipText, -1, &rc,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(hdc, of);
}

static LRESULT CALLBACK TipProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        PaintTip(hwnd, hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void HideTip()
{
    g_tipText[0] = 0;
    if (g_tipWnd && IsWindow(g_tipWnd)) ShowWindow(g_tipWnd, SW_HIDE);
}

static void ShowTipAt(const wchar_t* text, RECT anchor, bool below)
{
    if (!text || !text[0]) return;
    if (!g_tipWnd) {
        g_tipWnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
                                   kTipClass, L"", WS_POPUP, 0, 0, 10, 10,
                                   g_toolbar, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!g_tipWnd) return;
    }
    wcsncpy_s(g_tipText, text, _TRUNCATE);

    HDC dc = GetDC(nullptr);
    HFONT f = g_fontTip ? g_fontTip : (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    HGDIOBJ of = SelectObject(dc, f);
    SIZE sz{};
    GetTextExtentPoint32W(dc, g_tipText, (int)wcslen(g_tipText), &sz);
    SelectObject(dc, of);
    ReleaseDC(nullptr, dc);

    int w = sz.cx + 18, h = sz.cy + 12;
    int cx = (anchor.left + anchor.right) / 2;
    int x = cx - w / 2;
    int y = below ? anchor.bottom + 6 : anchor.top - h - 6;

    MONITORINFO mi{ sizeof(mi) };
    HMONITOR hm = MonitorFromPoint(POINT{ cx, (anchor.top + anchor.bottom) / 2 }, MONITOR_DEFAULTTONEAREST);
    if (GetMonitorInfoW(hm, &mi)) {
        if (below && y + h > mi.rcWork.bottom) y = anchor.top - h - 6;
        if (!below && y < mi.rcWork.top) y = anchor.bottom + 6;
        if (x < mi.rcWork.left) x = mi.rcWork.left;
        if (x + w > mi.rcWork.right) x = mi.rcWork.right - w;
    }
    SetWindowPos(g_tipWnd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(g_tipWnd, nullptr, FALSE);
}

static void ShowTip(int btn)
{
    if (btn < 0 || btn >= TB_COUNT || !g_toolbar) return;
    RECT tb{};
    GetWindowRect(g_toolbar, &tb);
    RECT r{ tb.left + ButtonX(btn), tb.top + TB_PAD,
            tb.left + ButtonX(btn) + TB_BTN, tb.top + TB_PAD + TB_BTN };
    ShowTipAt(kTipText[btn], r, false);
}

static void ToolbarAction(int i)
{
    if (i < 0) return;

    if (i < 8) {
        SetTool((ToolType)(i + 1));
        if (g_activeOverlay && IsWindow(g_activeOverlay)) SetFocus(g_activeOverlay);
        return;
    }

    switch (i) {
    case 8:
        UndoShape();
        RefreshOverlays();
        break;
    case 9:
        RedoShape();
        RefreshOverlays();
        break;
    case 10: {
        double t0 = NowMs();
        bool ok = CopySelectionToClipboard();
        LogF("clipboard %s in %.1f ms", ok ? "ok" : "FAILED", NowMs() - t0);
        PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"after copy");
        break;
    }
    case 11: {
        bool ok = SaveWithDialog(g_activeOverlay);
        LogF("save %s", ok ? "ok" : "cancel/fail");
        if (ok) PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"after save");
        break;
    }
    case 12: {
        bool ok = PinSelection();
        LogF("pin %s", ok ? "ok" : "FAILED");
        if (ok) PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"after pin");
        break;
    }
    case 13:
        PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"close button");
        break;
    default:
        break;
    }
    if (g_toolbar) InvalidateRect(g_toolbar, nullptr, FALSE);
    if (g_activeOverlay && IsWindow(g_activeOverlay)) SetFocus(g_activeOverlay);
}

static LRESULT CALLBACK ToolbarProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        PaintToolbar(hwnd, hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;

    case WM_MOUSEMOVE: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        int b = ButtonAt(x, y);
        if (b != g_hoverBtn) {
            g_hoverBtn = b;
            InvalidateRect(hwnd, nullptr, FALSE);
            KillTimer(hwnd, TIP_TIMER);
            HideTip();
            if (b >= 0) SetTimer(hwnd, TIP_TIMER, 420, nullptr);   // 悬停 0.4s 出提示
        }
        if (!g_tracking) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            g_tracking = true;
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_tracking = false;
        g_hoverBtn = -1;
        KillTimer(hwnd, TIP_TIMER);
        HideTip();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_TIMER:
        if (wp == TIP_TIMER) {
            KillTimer(hwnd, TIP_TIMER);
            ShowTip(g_hoverBtn);
        }
        return 0;

    case WM_LBUTTONDOWN: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);

        KillTimer(hwnd, TIP_TIMER);
        HideTip();
        HideFontList();
        if (g_edit) CommitText();      // 换工具 / 保存 / 复制前先把文字落下去
        ToolbarAction(ButtonAt(x, y));
        return 0;
    }
    case WM_RBUTTONUP:
        return 0;
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        return TRUE;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ============================================================
//  生命周期
// ============================================================
static void EnsureClasses()
{
    static bool done = false;
    if (done) return;
    done = true;

    QueryPerformanceFrequency(&g_freq);

    HINSTANCE inst = GetModuleHandleW(nullptr);

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = OverlayProc;
    wc.hInstance     = inst;
    wc.hCursor       = LoadCursorW(nullptr, IDC_CROSS);
    wc.lpszClassName = kOverlayClass;
    RegisterClassExW(&wc);

    WNDCLASSEXW tw{ sizeof(tw) };
    tw.lpfnWndProc   = ToolbarProc;
    tw.hInstance     = inst;
    tw.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    tw.lpszClassName = kToolbarClass;
    RegisterClassExW(&tw);

    WNDCLASSEXW cb{ sizeof(cb) };
    cb.lpfnWndProc   = ColorbarProc;
    cb.hInstance     = inst;
    cb.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    cb.lpszClassName = L"SSCbarWnd";
    RegisterClassExW(&cb);

    WNDCLASSEXW tp{ sizeof(tp) };
    tp.lpfnWndProc   = TipProc;
    tp.hInstance     = inst;
    tp.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    tp.lpszClassName = kTipClass;
    RegisterClassExW(&tp);

    WNDCLASSEXW pk{ sizeof(pk) };
    pk.lpfnWndProc   = PickProc;
    pk.hInstance     = inst;
    pk.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    pk.lpszClassName = kPickClass;
    RegisterClassExW(&pk);

    WNDCLASSEXW fl{ sizeof(fl) };
    fl.lpfnWndProc   = FontProc;
    fl.hInstance     = inst;
    fl.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    fl.lpszClassName = kFontClass;
    RegisterClassExW(&fl);

    g_fontLabel = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    g_fontTip   = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    g_fontIcon  = CreateFontW(-19, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
}

void RefreshOverlays()
{
    for (auto h : g_overlays) {
        if (IsWindow(h)) InvalidateRect(h, nullptr, FALSE);
    }
}

void SetTool(ToolType t)
{
    // 点同一个工具：展开 / 收起下方的颜色面板；切换工具：重新展开
    if (t == g_tool && t != T_NONE && t != T_MOVE) g_cbarOpen = !g_cbarOpen;
    else g_cbarOpen = (t != T_MOVE);
    if (t != g_tool) { HidePicker(); HideFontList(); }
    g_tool = t;
    if (g_toolbar) InvalidateRect(g_toolbar, nullptr, FALSE);
    if (g_hasSel) UpdateToolbar();
    RefreshOverlays();
}

void HideToolbar()
{
    if (g_toolbar && IsWindow(g_toolbar)) ShowWindow(g_toolbar, SW_HIDE);
    if (g_colorbar && IsWindow(g_colorbar)) ShowWindow(g_colorbar, SW_HIDE);
    if (g_toolbar && IsWindow(g_toolbar)) KillTimer(g_toolbar, TIP_TIMER);
    HideTip();
    HideFontList();
    g_hoverBtn = -1;
}

void UpdateToolbar()
{
    if (!g_hasSel || g_dragMode != 0) {
        HideToolbar();
        return;
    }

    HideFontList();
    EnsureClasses();
    if (!g_toolbar) {
        g_toolbar = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                    kToolbarClass, L"",
                                    WS_POPUP, 0, 0, ToolbarWidth(), TB_H,
                                    g_activeOverlay, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!g_toolbar) return;
    }

    int w = ToolbarWidth();
    int h = TB_H;
    int x = g_sel.right - w;
    int y = g_sel.bottom + 10;

    POINT anchor{ g_sel.right - 1, g_sel.bottom - 1 };
    int mi = MonitorIndexAt(anchor);
    if (mi < 0) mi = 0;
    RECT mr = g_mons[mi].rect;

    if (y + h > mr.bottom) y = g_sel.top - 10 - h;
    if (y < mr.top) y = std::min<LONG>(mr.bottom - h, g_sel.bottom + 10);
    if (x < mr.left) x = mr.left + 8;
    if (x + w > mr.right) x = mr.right - w - 8;

    SetWindowPos(g_toolbar, HWND_TOP, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(g_toolbar, nullptr, FALSE);

    // 工具激活且面板展开时，工具栏下方浮出颜色 / 线宽面板
    if (!g_colorbar) {
        g_colorbar = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                     L"SSCbarWnd", L"", WS_POPUP, 0, 0, CbarWidth(), CB_H1,
                                     g_activeOverlay, nullptr, GetModuleHandleW(nullptr), nullptr);
    }
    if (g_colorbar) {
        bool want = (g_tool != T_NONE && g_tool != T_MOVE && g_cbarOpen);
        if (!want) {
            ShowWindow(g_colorbar, SW_HIDE);
            if (g_editSize && IsWindow(g_editSize)) ShowWindow(g_editSize, SW_HIDE);
            HidePicker();
        } else {
            int cw = CbarWidth(), ch = CbarHeight();
            int cx = x;
            int cy = y + h + 3;
            if (cy + ch > mr.bottom) cy = y - 3 - ch;
            if (cy < mr.top) cy = std::min<LONG>(mr.bottom - ch, y + h + 3);
            if (cx + cw > mr.right) cx = mr.right - cw - 8;
            if (cx < mr.left) cx = mr.left + 8;

            SetWindowPos(g_colorbar, HWND_TOP, cx, cy, cw, ch, SWP_NOACTIVATE | SWP_SHOWWINDOW);

            // 文字工具才需要的字号输入框
            if (g_tool == T_TEXT) {
                if (!g_editSize) {
                    g_editSize = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_NUMBER | ES_CENTER,
                                                 SpinX() + 1, CB_H1 + 4, SPIN_EDIT - 2, 24,
                                                 g_colorbar, nullptr, GetModuleHandleW(nullptr), nullptr);
                    if (g_editSize)
                        SendMessageW(g_editSize, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
                }
                if (g_editSize) {
                    wchar_t buf[16];
                    swprintf_s(buf, L"%d", g_fontH);
                    g_sizeGuard = true;
                    SetWindowTextW(g_editSize, buf);
                    g_sizeGuard = false;
                    SetWindowPos(g_editSize, HWND_TOP, SpinX() + 1, CB_H1 + 4, SPIN_EDIT - 2, 24,
                                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
                }
            } else if (g_editSize && IsWindow(g_editSize)) {
                ShowWindow(g_editSize, SW_HIDE);
            }
            InvalidateRect(g_colorbar, nullptr, FALSE);
        }
    }
}

void OpenOverlay()
{
    if (g_overlayOpen) return;

    EnsureClasses();
    QueryPerformanceCounter(&g_tHotkey);

    if (!CaptureAllMonitors()) return;
    g_capMs = MsSince(g_tHotkey);

    BuildDimCache();          // 压暗副本只算一次，之后整屏贴图

    g_shapes.clear();
    g_redo.clear();
    g_pendingActive = false;
    g_width       = 3;          // 每次截图默认线宽 3px
    g_mosaicStyle = 0;          // 默认传统马赛克
    g_hasSel   = false;
    g_tool     = T_NONE;
    g_dragMode = 0;
    g_dragHandle = -1;
    g_haveHover = false;
    g_hoverRect = RECT{ 0, 0, 0, 0 };
    g_magValid  = false;
    g_paintSum  = 0.0;
    g_paintN    = 0;

    POINT cur{};
    GetCursorPos(&cur);
    int activeIdx = MonitorIndexAt(cur);
    if (activeIdx < 0) activeIdx = 0;

    HWND active = nullptr;

    bool canReuse = (g_overlays.size() == g_mons.size());
    if (canReuse) {
        for (auto h : g_overlays) {
            if (!IsWindow(h)) { canReuse = false; break; }
        }
    }

    if (canReuse) {
        for (int i = 0; i < (int)g_mons.size(); ++i) {
            RECT r = g_mons[i].rect;
            SetWindowLongPtrW(g_overlays[i], GWLP_USERDATA, (LONG_PTR)i);
            SetWindowPos(g_overlays[i], HWND_TOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top,
                         SWP_NOACTIVATE | SWP_NOZORDER);
            if (i == activeIdx) active = g_overlays[i];
        }
        LogF("overlay windows reused (%d)", (int)g_overlays.size());
    } else {
        for (auto h : g_overlays) {
            if (IsWindow(h)) DestroyWindow(h);
        }
        g_overlays.clear();
        g_toolbar  = nullptr;
        g_colorbar = nullptr;

        for (int i = 0; i < (int)g_mons.size(); ++i) {
            RECT r = g_mons[i].rect;
            HWND h = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kOverlayClass, L"",
                                     WS_POPUP, r.left, r.top, r.right - r.left, r.bottom - r.top,
                                     nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            if (!h) continue;
            SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)i);
            g_overlays.push_back(h);
            if (i == activeIdx) active = h;
        }
        LogF("overlay windows created (%d)", (int)g_overlays.size());
    }

    if (g_overlays.empty()) {
        FreeMonitors();
        return;
    }

    g_overlayOpen = true;
    g_firstPaint  = true;

    for (auto h : g_overlays) ShowWindow(h, SW_SHOWNOACTIVATE);
    if (active) {
        SetForegroundWindow(active);
        SetFocus(active);
        g_activeOverlay = active;
    }
    for (auto h : g_overlays) UpdateWindow(h);

    LogF("open: %d monitor(s)", (int)g_mons.size());
}

void CloseOverlay(const char* why)
{
    if (g_edit) {
        HWND h = g_edit;
        g_edit = nullptr;
        DestroyWindow(h);
    }
    HideToolbar();

    for (auto h : g_overlays) {
        if (IsWindow(h)) ShowWindow(h, SW_HIDE);   // 复用：只隐藏
    }

    g_overlayOpen  = false;
    g_hasSel       = false;
    g_dragMode     = 0;
    g_pendingActive = false;
    g_activeOverlay = nullptr;
    g_shapes.clear();
    g_redo.clear();
    g_magValid     = false;
    g_editIdx      = -1;

    if (g_paintN > 0)
        LogF("paint avg %.2f ms over %d frames", g_paintSum / g_paintN, g_paintN);

    FreeMonitors();
    LogF("close (%s)", why);
    LogMem("after close");
}

