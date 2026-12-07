// 覆盖层：多显示器窗口、选区交互、放大镜、工具栏
#include "app.h"
#include <windowsx.h>
#include <dwmapi.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

using std::min;
using std::max;

#include <objidl.h>   // WIN32_LEAN_AND_MEAN 下 GDI+ 需要 IStream/IUnknown
#include <gdiplus.h>

using Gdiplus::REAL;      // GDI+ 把它放在命名空间里，画图代码直接用会清爽很多

#pragma comment(lib, "msimg32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "gdiplus.lib")

// ---------------- 状态 ----------------
RECT g_sel{};
bool g_hasSel = false;
HWND g_toolbar = nullptr;
std::vector<HWND> g_overlays;

// ---------------- 界面主题（深色 / 浅色） ----------------
bool g_lightTheme = false;      // 由设置里的 theme=light|dark 决定

struct UiTheme {
    COLORREF barBg, barBorder, iconFg, iconDim, pillSel, pillHover;
    COLORREF panelBg, panelBorder, divider;
    COLORREF fieldBg, fieldBorder, hoverBg, text, textDim, tri, streak;
    COLORREF labelBg, labelBorder, labelFg;
    COLORREF tipBg, tipBorder, tipFg;
};

static const UiTheme kDarkTheme = {
    RGB(35, 37, 41),   RGB(66, 69, 76),   RGB(238, 238, 240), RGB(104, 108, 116),
    RGB(47, 111, 237), RGB(56, 59, 66),
    RGB(35, 37, 41),   RGB(66, 69, 76),   RGB(66, 69, 76),
    RGB(33, 35, 39),   RGB(70, 72, 78),   RGB(58, 61, 68),
    RGB(238, 238, 240), RGB(140, 144, 152), RGB(206, 209, 216), RGB(240, 240, 240),
    RGB(35, 37, 41),   RGB(72, 75, 82),   RGB(250, 250, 252),
    RGB(253, 253, 250), RGB(178, 178, 180), RGB(28, 28, 30)
};

static const UiTheme kLightTheme = {
    RGB(252, 252, 253), RGB(203, 206, 212), RGB(56, 60, 68),  RGB(166, 170, 179),
    RGB(47, 111, 237),  RGB(232, 234, 240),
    RGB(252, 252, 253), RGB(203, 206, 212), RGB(214, 216, 221),
    RGB(244, 245, 248), RGB(205, 207, 213), RGB(233, 235, 240),
    RGB(56, 60, 68),    RGB(126, 131, 140), RGB(118, 122, 130), RGB(94, 98, 106),
    RGB(250, 250, 252), RGB(178, 181, 188), RGB(38, 42, 50),
    RGB(253, 253, 250), RGB(178, 178, 180), RGB(28, 28, 30)
};

static const UiTheme& Th() { return g_lightTheme ? kLightTheme : kDarkTheme; }
static Gdiplus::Color ToC(COLORREF c)
{
    return Gdiplus::Color(255, GetRValue(c), GetGValue(c), GetBValue(c));
}

// ---------------- 面板绘制（GDI+ 抗锯齿，圆角/圆头/色环都干净） ----------------
static void RoundPath(Gdiplus::GraphicsPath& p, Gdiplus::RectF rc, float r)
{
    float d = r * 2;
    p.AddArc(rc.X, rc.Y, d, d, 180, 90);
    p.AddArc(rc.X + rc.Width - d, rc.Y, d, d, 270, 90);
    p.AddArc(rc.X + rc.Width - d, rc.Y + rc.Height - d, d, d, 0, 90);
    p.AddArc(rc.X, rc.Y + rc.Height - d, d, d, 90, 90);
    p.CloseFigure();
}

static void GdiPlusBegin(Gdiplus::Graphics& g)
{
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    g.SetCompositingQuality(Gdiplus::CompositingQualityHighQuality);
}

// 圆角窗口：GDI+ 只填充圆角路径内部，路径之外那几个像素从来没被画过，
// 浅色主题下就露出四个黑角。给窗口设一个同样的圆角 region，角上直接透出桌面。
static void ApplyRoundRegion(HWND hwnd, int radius)
{
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return;
    if (rc.right <= 2 || rc.bottom <= 2) return;
    HRGN rgn = CreateRoundRectRgn(0, 0, rc.right + 1, rc.bottom + 1, radius * 2, radius * 2);
    if (!rgn) return;
    SetWindowRgn(hwnd, rgn, TRUE);    // 成功时 system 接管这个 region
}
static const wchar_t* kOverlayClass = L"SSOverlayWnd";
static const wchar_t* kToolbarClass = L"SSToolbarWnd";

static HFONT g_fontLabel = nullptr;
static HFONT g_fontIcon  = nullptr;
static HFONT g_fontTip   = nullptr;

static int   g_dragMode = 0;          // 0 none 1 新建 2 移动 3 缩放 4 绘制 5 拉文本框
static int   g_dragHandle = -1;
static POINT g_dragStart{};
static RECT  g_selStart{};

// 边缘吸附命中的参考线（虚拟坐标），绘制时画一条高亮细线做反馈
static bool  g_snapV  = false;
static int   g_snapVX = 0;
static bool  g_snapH  = false;
static int   g_snapHY = 0;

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
static int     g_editShape = -1;         // 正在改的已有文字图层（-1 = 新建）
static int     g_moveIdx   = -1;         // Ctrl 拖动时被选中的标注下标
static RECT    ShapeBox(const Shape& s); // 前置声明：描边 / 移动都要用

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

// 离屏缓冲画一帧、最后一次 BitBlt 上屏：工具栏 / 色板这类自绘子窗口共用，
// 免得每次重绘都手抄一遍 CreateCompatibleDC..DeleteDC 的样板代码
template <class Fn>
static void PaintBuffered(HDC hdc, int w, int h, Fn draw)
{
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);
    draw(mem);
    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}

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

// ---------------- 拖拽时的边缘吸附 ----------------
// 吸附源是冻结位图上的真实边界（见 snap.cpp），所以浏览器、任意软件、
// 自绘控件、圆角对话框都能吸；按住 Alt 临时关掉。
static const int SNAP_TOL = 10;      // 离边 10px 内开始吸

static void ClearSnapGuides()
{
    g_snapV = false;
    g_snapH = false;
}

static POINT SnapDragPoint(POINT p, bool allowX, bool allowY)
{
    ClearSnapGuides();
    if (GetKeyState(VK_MENU) & 0x8000) return p;

    POINT q = p;
    bool gotX = false, gotY = false;
    SnapPointEdges(p, SNAP_TOL, allowX, allowY, q, gotX, gotY);
    if (gotX) { g_snapV = true; g_snapVX = q.x; }
    if (gotY) { g_snapH = true; g_snapHY = q.y; }
    return q;
}

// 拖动整个选区时：让最近的一条边贴上画面上的边界线（整体位移，不改尺寸）
static void SnapMoveRect(RECT& r)
{
    ClearSnapGuides();
    if (GetKeyState(VK_MENU) & 0x8000) return;

    int yc = (r.top + r.bottom) / 2;
    int xc = (r.left + r.right) / 2;
    int v = 0;

    int bestDx = 0, bestAx = SNAP_TOL + 1, edgeX = 0;
    if (SnapEdgeX(r.left, yc, SNAP_TOL, v)) {
        int d = v - r.left;
        if (abs(d) < bestAx) { bestAx = abs(d); bestDx = d; edgeX = v; }
    }
    if (SnapEdgeX(r.right, yc, SNAP_TOL, v)) {
        int d = v - r.right;
        if (abs(d) < bestAx) { bestAx = abs(d); bestDx = d; edgeX = v; }
    }
    if (bestAx <= SNAP_TOL) {
        OffsetRect(&r, bestDx, 0);
        g_snapV = true;
        g_snapVX = edgeX;
    }

    int bestDy = 0, bestAy = SNAP_TOL + 1, edgeY = 0;
    if (SnapEdgeY(r.top, xc, SNAP_TOL, v)) {
        int d = v - r.top;
        if (abs(d) < bestAy) { bestAy = abs(d); bestDy = d; edgeY = v; }
    }
    if (SnapEdgeY(r.bottom, xc, SNAP_TOL, v)) {
        int d = v - r.bottom;
        if (abs(d) < bestAy) { bestAy = abs(d); bestDy = d; edgeY = v; }
    }
    if (bestAy <= SNAP_TOL) {
        OffsetRect(&r, 0, bestDy);
        g_snapH = true;
        g_snapHY = edgeY;
    }
}

// ---------------- 遮罩 ----------------
// 原来每帧对整屏做 4 次 GdiAlphaBlend（1×1 拉伸），鼠标一动就整屏重算，观感就是“闪”。
// 改成抓屏后一次性生成压暗副本，绘制时整屏只贴一次，再按选区把原图贴回去。
static const int kDimKeep = 143;      // 112/255 的黑：保留 56% 亮度

static void BuildDimCache()
{
    // 1×1 黑画刷与 DC 是常量，session 内只建一次
    static HDC blackDC = nullptr;
    static HBITMAP oneBlack = nullptr;
    if (!blackDC) {
        blackDC = CreateCompatibleDC(nullptr);
        oneBlack = CreateBitmap(1, 1, 1, 32, nullptr);      // 全 0 = 黑
        SelectObject(blackDC, oneBlack);
    }
    BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255 - kDimKeep, 0 };

    for (auto& m : g_mons) {
        if (!m.dc) continue;

        // DIB 复用（显示器布局不变时只重画内容），避免每次热键都重新分配 8 MB
        if (!m.dimBmp) {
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
        }

        BitBlt(m.dimDc, 0, 0, m.w, m.h, m.dc, 0, 0, SRCCOPY);
        // 用 GDI 的加速混合铺一层 112/255 的黑，比逐像素循环快得多
        GdiAlphaBlend(m.dimDc, 0, 0, m.w, m.h, blackDC, 0, 0, 1, 1, bf);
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

    {
        Gdiplus::Graphics g(hdc);
        GdiPlusBegin(g);
        Gdiplus::RectF rr((REAL)x + 0.5f, (REAL)y + 0.5f, (REAL)w - 1.0f, (REAL)h - 1.0f);
        Gdiplus::GraphicsPath p;
        RoundPath(p, rr, 5.0f);
        Gdiplus::SolidBrush bg(ToC(Th().labelBg));
        g.FillPath(&bg, &p);
        Gdiplus::Pen pen(ToC(Th().labelBorder), 1.0f);
        g.DrawPath(&pen, &p);
    }

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, Th().labelFg);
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

// 吸附参考线：吸到哪条边就在那儿亮一条品红细线，一眼能看出"贴上了"
static void DrawSnapGuides(HDC hdc, RECT ls, POINT org)
{
    if (!g_snapV && !g_snapH) return;

    HPEN pen = CreatePen(PS_SOLID, 1, RGB(255, 64, 158));
    HGDIOBJ oldPen = SelectObject(hdc, pen);

    if (g_snapV) {
        int x = g_snapVX - org.x;
        if (x > ls.left - 2 && x < ls.right + 2) {
            MoveToEx(hdc, x, ls.top, nullptr);
            LineTo(hdc, x, ls.bottom);
        }
    }
    if (g_snapH) {
        int y = g_snapHY - org.y;
        if (y > ls.top - 2 && y < ls.bottom + 2) {
            MoveToEx(hdc, ls.left, y, nullptr);
            LineTo(hdc, ls.right, y);
        }
    }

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

static void MagText(POINT cursor, wchar_t* txt, int cch)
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
    MagText(cursor, txt, 64);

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
    MagText(cursor, txt, 64);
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

// “整屏但对鼠标透明”的合成层：Windows.UI.Core.CoreWindow 且没有重定向位图
// （TextInputHost / ShellExperienceHost / SearchHost 这类 XAML 宿主）。
// 它们压在任务栏之上，用户看到的仍是任务栏，纯几何判断会把整屏当成目标。
static bool IsClickThroughLayer(HWND h)
{
    LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if (ex & WS_EX_TRANSPARENT) return true;
    if (!(ex & WS_EX_NOREDIRECTIONBITMAP)) return false;
    wchar_t cls[64]{};
    GetClassNameW(h, cls, 64);
    return wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0;
}

// 从 Z 序顶端往下找第一个“真的是光标下那块界面”的顶层窗口。
// 自己的覆盖层、鼠标透明合成层、桌面窗口都要跳过。
static HWND HitTestRootWindow(POINT pt)
{
    HWND h = GetTopWindow(nullptr);
    int guard = 0;
    while (h && guard++ < 4000) {
        if (IsWindowVisible(h) && !IsOwnWindow(h) && h != GetDesktopWindow() &&
            !IsClickThroughLayer(h)) {
            RECT r{};
            if (GetWindowRect(h, &r) && PtInRect(&r, pt)) {
                HWND root = GetAncestor(h, GA_ROOT);
                if (root && root != GetDesktopWindow() && !IsOwnWindow(root)) return root;
            }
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

// ---------------- 悬停候选：窗口 → 子控件 → UIA 元素 ----------------
// 一条链从粗到细，默认取最细那层；滚轮上下换层。
struct HoverCand {
    RECT    r;
    wchar_t kind[12];
    wchar_t name[44];
};

static const int kMaxUiaHover = 8;
static std::vector<HoverCand> g_cands;
static int  g_level     = 0;         // 0 = 最细；向上滚一层 = 更外一层
static HWND g_hoverRoot = nullptr;

static void PushCand(RECT r, const wchar_t* kind, const wchar_t* name)
{
    if (r.right - r.left < 4 || r.bottom - r.top < 4) return;
    for (auto& c : g_cands) {
        if (abs((int)(c.r.left - r.left)) <= 2 && abs((int)(c.r.top - r.top)) <= 2 &&
            abs((int)(c.r.right - r.right)) <= 2 && abs((int)(c.r.bottom - r.bottom)) <= 2) {
            // 同一块：把更有信息量的标签补上
            if (!c.kind[0] && kind && kind[0]) wcsncpy_s(c.kind, kind, _TRUNCATE);
            if (!c.name[0] && name && name[0]) wcsncpy_s(c.name, name, _TRUNCATE);
            return;
        }
    }
    HoverCand c{};
    c.r = r;
    if (kind) wcsncpy_s(c.kind, kind, _TRUNCATE);
    if (name) wcsncpy_s(c.name, name, _TRUNCATE);
    g_cands.push_back(c);
}

static void SortCands()
{
    std::stable_sort(g_cands.begin(), g_cands.end(), [](const HoverCand& a, const HoverCand& b) {
        LONG aa = (a.r.right - a.r.left) * (a.r.bottom - a.r.top);
        LONG bb = (b.r.right - b.r.left) * (b.r.bottom - b.r.top);
        return aa > bb;
    });
}

// 按当前层级挑出要显示的矩形
static void ApplyHoverLevel()
{
    if (g_cands.empty()) { g_haveHover = false; return; }
    if (g_level < 0) g_level = 0;
    if (g_level >= (int)g_cands.size()) g_level = (int)g_cands.size() - 1;
    int i = (int)g_cands.size() - 1 - g_level;
    g_hoverRect = g_cands[i].r;
    g_haveHover = true;
}

static const HoverCand* HoverCandNow()
{
    if (g_cands.empty()) return nullptr;
    int i = (int)g_cands.size() - 1 - g_level;
    if (i < 0 || i >= (int)g_cands.size()) i = (int)g_cands.size() - 1;
    return &g_cands[i];
}

// 重新判定光标下的目标，返回是否发生变化
static bool UpdateHover()
{
    POINT p{};
    GetCursorPos(&p);

    HWND rootWnd = HitTestRootWindow(p);
    HWND under = rootWnd;

    RECT r{};
    bool have = (under != nullptr) && FrameOfWindow(under, r);

    RECT oldRect = g_hoverRect;
    bool oldHave = g_haveHover;

    g_cands.clear();
    if (have) {
        r = ClampRect(r);
        PushCand(r, L"窗口", nullptr);

        // 逐层钻子窗口：工具条 / 输入框这类小控件也能吸附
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
                PushCand(ClampRect(cr), L"控件", nullptr);
            cur = child;
        }

        // 元素级：任务栏上的单个图标、聊天窗口里的每一块（HWND 体系里不存在）
        UiaSetTarget(rootWnd);
        UiaItem ui[kMaxUiaHover];
        int n = UiaGet(p, ui, kMaxUiaHover);
        for (int i = 0; i < n; ++i)
            PushCand(ClampRect(ui[i].r), ui[i].kind, ui[i].name);

        SortCands();
        if (rootWnd != g_hoverRoot) { g_level = 0; g_hoverRoot = rootWnd; }
        ApplyHoverLevel();
    } else {
        g_haveHover = false;
        g_hoverRoot = nullptr;
        g_level = 0;
    }

    bool changed = (g_haveHover != oldHave);
    if (g_haveHover && !EqualRect(&oldRect, &g_hoverRect)) changed = true;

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
// 字号数字自绘（不用原生 EDIT：EDIT 是顶对齐的，怎么摆都偏上，还带系统白底）
static wchar_t g_sizeBuf[8] = L"";   // 正在输入的内容
static bool    g_sizeTyping = false; // 是否处于输入态
static bool    g_sizeFresh  = false; // 刚点进来，第一个数字直接替换原值
static bool    g_sizeGuard = false;

static const UINT TIP_TIMER = 11;    // 悬停提示计时（工具栏 / 色板 / 取色器共用）
static const UINT HOVER_TIMER = 12;  // 悬停判定轮询（等 UIA 结果回来后再精修一次）
static const UINT kTipDelay = 160;   // 提示出现延迟：原来 420ms 偏慢
static RECT g_cbHoverRect{};         // 色板当前悬停格
static bool g_cbTracking = false;

static int CbarHeight() { return (g_tool == T_TEXT || g_tool == T_ARROW) ? CB_H2 : CB_H1; }

static int WidthX(int j)  { return CB_PAD + j * (CB_SW + CB_GAP); }
static int SwatchBase()   { return (g_tool == T_TEXT) ? CB_PAD : WidthX(5) + 8; }
static int SwatchX(int i) { return SwatchBase() + i * (CB_SW + CB_GAP); }
static int BgNoneX()      { return SwatchX(6) + CB_SW + 14; }
static int BgColorX()     { return BgNoneX() + CB_SW + CB_GAP; }
static int FontX()        { return CB_PAD; }
static int SpinX()        { return CB_PAD + FONT_W + 8; }
static int ArrowStyleX(int i) { return CB_PAD + i * (CB_SW + CB_GAP); }
static const int ARROW_STYLES = 4;

static int CbarWidth()
{
    if (g_tool == T_MOSAIC) return SwatchX(2) + CB_SW + CB_PAD;
    if (g_tool == T_STEP)   return WidthX(5) + CB_SW + CB_PAD;   // 只出 5 档尺寸，不出颜色
    if (g_tool == T_TEXT) {
        int row1 = BgColorX() + CB_SW + CB_PAD;
        int row2 = SpinX() + SPIN_EDIT + SPIN_BTNW + CB_PAD;
        return std::max(row1, row2);
    }
    int row1 = SwatchX(6) + CB_SW + CB_PAD;
    if (g_tool == T_ARROW) {
        int row2 = ArrowStyleX(ARROW_STYLES) + CB_PAD;
        return std::max(row1, row2);
    }
    return row1;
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


// 一个格子的底 + 边框；sel = 选中态（白边加粗）
static void CellBack(HDC hdc, RECT r, COLORREF fill, bool sel, bool hollow)
{
    Gdiplus::Graphics g(hdc);
    GdiPlusBegin(g);
    Gdiplus::RectF rc((REAL)r.left + 0.75f, (REAL)r.top + 0.75f,
                      (REAL)(r.right - r.left) - 1.5f, (REAL)(r.bottom - r.top) - 1.5f);
    Gdiplus::GraphicsPath p;
    RoundPath(p, rc, 4.0f);
    if (!hollow) {
        Gdiplus::SolidBrush br(Gdiplus::Color(255, GetRValue(fill), GetGValue(fill), GetBValue(fill)));
        g.FillPath(&br, &p);
    }
    Gdiplus::Color bc = sel ? (g_lightTheme ? Gdiplus::Color(255, 47, 111, 237)
                                            : Gdiplus::Color(255, 255, 255, 255))
                            : Gdiplus::Color(255, GetRValue(Th().panelBorder),
                                                  GetGValue(Th().panelBorder),
                                                  GetBValue(Th().panelBorder));
    Gdiplus::Pen pen(bc, sel ? 1.8f : 1.0f);
    g.DrawPath(&pen, &p);
}

static void DrawCell(HDC hdc, RECT r, COLORREF fill, bool sel)
{
    CellBack(hdc, r, fill, sel, false);
}

// 马赛克风格小预览：0 方块 1 平滑 2 粗颗粒 3 噪点
static void DrawStyleCell(HDC hdc, RECT r, int style, bool sel)
{
    bool light = g_lightTheme;
    CellBack(hdc, r, light ? RGB(236, 238, 242) : RGB(52, 54, 60), sel, false);

    int w = r.right - r.left, h = r.bottom - r.top;
    if (style == 1) {
        // 高斯模糊：纵向平滑渐变（无阶梯），一眼是“糊开”的
        for (int y = 2; y < h - 2; ++y) {
            int v = light ? 152 + y * 84 / std::max(1, h - 4)
                          : 66 + y * 132 / std::max(1, h - 4);
            HPEN p = CreatePen(PS_SOLID, 1, RGB(v, v, v));
            HGDIOBJ o = SelectObject(hdc, p);
            MoveToEx(hdc, r.left + 2, r.top + y, nullptr);
            LineTo(hdc, r.right - 2, r.top + y);
            SelectObject(hdc, o);
            DeleteObject(p);
        }
    } else if (style == 2) {
        // 毛玻璃：柔和渐变底 + 细颗粒亮点，看着像起了一层雾
        for (int y = 2; y < h - 2; ++y) {
            int v = light ? 198 + y * 40 / std::max(1, h - 4)
                          : 92 + y * 92 / std::max(1, h - 4);
            HPEN p = CreatePen(PS_SOLID, 1, RGB(v, v, std::min(255, v + 10)));
            HGDIOBJ o = SelectObject(hdc, p);
            MoveToEx(hdc, r.left + 2, r.top + y, nullptr);
            LineTo(hdc, r.right - 2, r.top + y);
            SelectObject(hdc, o);
            DeleteObject(p);
        }
        for (int k = 0; k < 9; ++k) {
            int px = r.left + 4 + (k * 7 + 3) % std::max(1, w - 8);
            int py = r.top + 4 + (k * 11 + 5) % std::max(1, h - 8);
            SetPixelV(hdc, px, py, light ? RGB(255, 255, 255) : RGB(240, 242, 246));
        }
    } else {
        // 普通马赛克：4×4 交错格（格子平均色，微信那种一眼是马赛克）
        int n = 4, cw = (w - 4) / n, ch = (h - 4) / n;
        for (int j = 0; j < n; ++j)
            for (int i = 0; i < n; ++i) {
                int v = ((i + j) & 1) ? (light ? 200 : 152) : (light ? 148 : 94);
                HBRUSH b = CreateSolidBrush(RGB(v, v, v));
                RECT q{ r.left + 2 + i * cw, r.top + 2 + j * ch,
                        r.left + 2 + (i + 1) * cw, r.top + 2 + (j + 1) * ch };
                FillRect(hdc, &q, b);
                DeleteObject(b);
            }
    }
}
// 箭头风格预览格：直接复用绘制函数，看到的就是画出来的样子
static void DrawArrowCell(HDC hdc, RECT r, int style, bool sel)
{
    CellBack(hdc, r, RGB(52, 54, 60), sel, false);
    POINT a{ r.left + 5, r.bottom - 5 };
    POINT b{ r.right - 4, r.top + 5 };
    DrawArrowShape(hdc, a, b, 2, sel ? RGB(255, 255, 255) : RGB(228, 231, 237), style);
}

// 自定义色入口：彩虹色环 + 中心当前色，和方形推荐色一眼区分
static void DrawRainbowRing(HDC hdc, RECT r, COLORREF center, bool sel)
{
    int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    const REAL R = 7.6f;

    Gdiplus::Graphics g(hdc);
    GdiPlusBegin(g);
    for (int i = 0; i < 72; ++i) {
        double a0 = (i * 5.0 - 90.0) * 3.14159265358979 / 180.0;
        double a1 = ((i + 1) * 5.0 - 90.0) * 3.14159265358979 / 180.0;
        COLORREF c = HsvToRgb(i * 5, 235, 255);
        Gdiplus::Pen p(Gdiplus::Color(255, GetRValue(c), GetGValue(c), GetBValue(c)), 3.6f);
        p.SetLineCap(Gdiplus::LineCapFlat, Gdiplus::LineCapFlat, Gdiplus::DashCapFlat);
        g.DrawLine(&p, (REAL)(cx + cos(a0) * R), (REAL)(cy + sin(a0) * R),
                       (REAL)(cx + cos(a1) * R), (REAL)(cy + sin(a1) * R));
    }
    {
        Gdiplus::SolidBrush br(Gdiplus::Color(255, GetRValue(center), GetGValue(center), GetBValue(center)));
        g.FillEllipse(&br, (REAL)(cx - 4.6), (REAL)(cy - 4.6), 9.2f, 9.2f);
        Gdiplus::Pen ring(Gdiplus::Color(255, 30, 32, 36), 1.0f);
        g.DrawEllipse(&ring, (REAL)(cx - 4.6), (REAL)(cy - 4.6), 9.2f, 9.2f);
    }
    if (sel) {
        Gdiplus::Pen sp(Gdiplus::Color(255, 255, 255, 255), 1.8f);
        g.DrawEllipse(&sp, (REAL)r.left + 1.2f, (REAL)r.top + 1.2f,
                      (REAL)(r.right - r.left) - 2.4f, (REAL)(r.bottom - r.top) - 2.4f);
    }
}

static void PaintColorbar(HWND hwnd, HDC hdc)
{
    EnsureGdiPlus();
    RECT rc;
    GetClientRect(hwnd, &rc);

    {
        Gdiplus::Graphics g(hdc);
        GdiPlusBegin(g);
        Gdiplus::SolidBrush bg(ToC(Th().panelBg));
        // 先把整块填满：即使 region 没设上，四角也是面板色而不是黑的
        g.FillRectangle(&bg, (REAL)0, (REAL)0, (REAL)rc.right, (REAL)rc.bottom);
        Gdiplus::RectF r(0.5f, 0.5f, (REAL)rc.right - 1.0f, (REAL)rc.bottom - 1.0f);
        Gdiplus::GraphicsPath p;
        RoundPath(p, r, 8.0f);
        g.FillPath(&bg, &p);
        Gdiplus::Pen pen(ToC(Th().panelBorder), 1.0f);
        g.DrawPath(&pen, &p);
    }

    SetBkMode(hdc, TRANSPARENT);

    // 线宽 5 档（文字工具不放线宽）
    if (g_tool != T_TEXT) {
        int cy = CB_H1 / 2;
        for (int j = 0; j < 5; ++j) {
            RECT r{ WidthX(j), 4, WidthX(j) + CB_SW, CB_H1 - 4 };
            if (g_width == kWidths[j]) {
                Gdiplus::Graphics g(hdc);
                GdiPlusBegin(g);
                Gdiplus::RectF pill((REAL)r.left, (REAL)r.top,
                                    (REAL)(r.right - r.left), (REAL)(r.bottom - r.top));
                Gdiplus::GraphicsPath p;
                RoundPath(p, pill, 5.0f);
                Gdiplus::SolidBrush b(ToC(Th().pillSel));
                g.FillPath(&b, &p);
            }
        }
        {
            Gdiplus::Graphics g(hdc);
            GdiPlusBegin(g);
            for (int j = 0; j < 5; ++j) {
                Gdiplus::Pen p(ToC(Th().streak), (REAL)kWidths[j]);
                p.SetLineCap(Gdiplus::LineCapRound, Gdiplus::LineCapRound, Gdiplus::DashCapRound);
                g.DrawLine(&p, (REAL)(WidthX(j) + 5), (REAL)cy,
                               (REAL)(WidthX(j) + CB_SW - 5), (REAL)cy);
            }
            Gdiplus::Pen sp(ToC(Th().panelBorder), 1.0f);
            g.DrawLine(&sp, (REAL)WidthX(5) + 2, 7.0f, (REAL)WidthX(5) + 2, (REAL)(CB_H1 - 7));
        }
    }

    // 马赛克：3 种风格；步骤序号：颜色固定红、不出色板；其它工具：6 个推荐色 + 自定义色
    int cy1 = CB_H1 / 2;
    if (g_tool == T_MOSAIC) {
        for (int i = 0; i < 3; ++i) {
            RECT r{ SwatchX(i), cy1 - CB_SW / 2, SwatchX(i) + CB_SW, cy1 + CB_SW / 2 };
            DrawStyleCell(hdc, r, i, g_mosaicStyle == i);
        }
    } else if (g_tool != T_STEP) {
        for (int i = 0; i < 6; ++i) {
            RECT r{ SwatchX(i), cy1 - CB_SW / 2, SwatchX(i) + CB_SW, cy1 + CB_SW / 2 };
            DrawCell(hdc, r, kPalette[i], g_color == kPalette[i]);
        }
        RECT r{ SwatchX(6), cy1 - CB_SW / 2, SwatchX(6) + CB_SW, cy1 + CB_SW / 2 };
        DrawRainbowRing(hdc, r, g_customColor, g_color == g_customColor);
    }

    // 箭头：第二行是 4 种箭头风格（预览就是实际画法）
    if (g_tool == T_ARROW) {
        int y2 = CB_H1 + 3;
        RECT lb{ CB_PAD, y2, CB_PAD + 16, y2 + 22 };
        (void)lb;
        for (int i = 0; i < ARROW_STYLES; ++i) {
            RECT r{ ArrowStyleX(i), y2, ArrowStyleX(i) + CB_SW, y2 + CB_SW + 2 };
            DrawArrowCell(hdc, r, i, g_arrowStyle == i);
        }
        {
            HFONT f = TextFont(12, 0);
            HGDIOBJ of = SelectObject(hdc, f);
            SetTextColor(hdc, Th().textDim);
            SetBkMode(hdc, TRANSPARENT);
            RECT tr{ ArrowStyleX(ARROW_STYLES) + 6, y2, ArrowStyleX(ARROW_STYLES) + 78, y2 + CB_SW + 2 };
            DrawTextW(hdc, L"箭头样式", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(hdc, of);
        }
    }

    // 文字工具：底色（透明 / 指定色）+ 第二行字体与字号
    if (g_tool == T_TEXT) {
        int sep = SwatchX(6) + CB_SW + 6;
        HPEN sp = CreatePen(PS_SOLID, 1, Th().panelBorder);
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
            Gdiplus::Graphics g(hdc);
            GdiPlusBegin(g);
            Gdiplus::RectF r((REAL)fr.left, (REAL)fr.top,
                             (REAL)(fr.right - fr.left), (REAL)(fr.bottom - fr.top));
            Gdiplus::GraphicsPath p;
            RoundPath(p, r, 6.0f);
            Gdiplus::SolidBrush b(ToC(Th().fieldBg));
            g.FillPath(&b, &p);
            Gdiplus::Pen pn(ToC(Th().fieldBorder), 1.0f);
            g.DrawPath(&pn, &p);
        }
        {
            HFONT f = TextFont(14, g_fontFace);
            HGDIOBJ of = SelectObject(hdc, f);
            SetTextColor(hdc, Th().text);
            RECT tr = fr; tr.left += 10; tr.right -= 24;
            DrawTextW(hdc, kFaceLabel[g_fontFace], -1, &tr,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(hdc, of);
            POINT dt[3]{ { fr.right - 17, fr.top + 13 }, { fr.right - 9, fr.top + 13 },
                         { fr.right - 13, fr.top + 18 } };
            HBRUSH b = CreateSolidBrush(Th().tri);
            HGDIOBJ ob2 = SelectObject(hdc, b);
            HGDIOBJ op2 = SelectObject(hdc, GetStockObject(NULL_PEN));
            Polygon(hdc, dt, 3);
            SelectObject(hdc, op2);
            SelectObject(hdc, ob2);
            DeleteObject(b);
        }

        // 字号：[ 数字 ][▲/▼]（分格 + 抗锯齿三角，和系统数字框的心智一致）
        int sx = SpinX();
        RECT box{ sx, y2 + 1, sx + SPIN_EDIT + SPIN_BTNW, y2 + 29 };
        int midY = (box.top + box.bottom) / 2;
        {
            Gdiplus::Graphics g(hdc);
            GdiPlusBegin(g);
            Gdiplus::RectF r((REAL)box.left, (REAL)box.top,
                             (REAL)(box.right - box.left), (REAL)(box.bottom - box.top));
            Gdiplus::GraphicsPath p;
            RoundPath(p, r, 6.0f);
            Gdiplus::SolidBrush b(ToC(Th().fieldBg));
            g.FillPath(&b, &p);
            Gdiplus::Pen pn(ToC(Th().fieldBorder), 1.0f);
            g.DrawPath(&pn, &p);
            Gdiplus::Pen div(ToC(Th().divider), 1.0f);
            g.DrawLine(&div, (REAL)(box.left + SPIN_EDIT), (REAL)box.top + 2.0f,
                             (REAL)(box.left + SPIN_EDIT), (REAL)box.bottom - 2.0f);
            g.DrawLine(&div, (REAL)(box.left + SPIN_EDIT), (REAL)midY,
                             (REAL)box.right - 2.0f, (REAL)midY);
        }

        auto tri = [&](int cx, int cy, bool up) {
            Gdiplus::Graphics g(hdc);
            GdiPlusBegin(g);
            Gdiplus::SolidBrush b(ToC(Th().tri));
            Gdiplus::PointF p[3];
            if (up) { p[0] = Gdiplus::PointF((REAL)cx - 3.6f, (REAL)cy + 1.8f);
                      p[1] = Gdiplus::PointF((REAL)cx + 3.6f, (REAL)cy + 1.8f);
                      p[2] = Gdiplus::PointF((REAL)cx, (REAL)cy - 2.4f); }
            else    { p[0] = Gdiplus::PointF((REAL)cx - 3.6f, (REAL)cy - 1.8f);
                      p[1] = Gdiplus::PointF((REAL)cx + 3.6f, (REAL)cy - 1.8f);
                      p[2] = Gdiplus::PointF((REAL)cx, (REAL)cy + 2.4f); }
            g.FillPolygon(&b, p, 3);
        };
        int bx = box.left + SPIN_EDIT + SPIN_BTNW / 2;
        tri(bx, (box.top + midY) / 2, true);
        tri(bx, (midY + box.bottom) / 2, false);

        // 数字：自绘 + 墨迹居中（原生 EDIT 是顶对齐的，怎么摆都偏上）
        wchar_t numBuf[8]{};
        if (g_sizeTyping) wcsncpy_s(numBuf, g_sizeBuf, _TRUNCATE);
        else              swprintf_s(numBuf, L"%d", g_fontH);
        RECT nb{ box.left + 1, box.top, box.left + SPIN_EDIT - 1, box.bottom };
        DrawTextInkCentered(hdc, numBuf, 14, false, nb, Th().text);
        if (g_sizeTyping) {
            // 输入态：数字右侧一根 1px 光标，位置按当前内容宽度算
            HDC dc = hdc;
            HGDIOBJ of = SelectObject(dc, TextFont(14, g_fontFace));
            SIZE sz{};
            GetTextExtentPoint32W(dc, numBuf, (int)wcslen(numBuf), &sz);
            SelectObject(dc, of);
            int cxr = (nb.left + nb.right) / 2 + sz.cx / 2 + 2;
            int cyr = (nb.top + nb.bottom) / 2;
            Gdiplus::Graphics gc(dc);
            GdiPlusBegin(gc);
            Gdiplus::SolidBrush cb(ToC(Th().text));
            gc.FillRectangle(&cb, (REAL)cxr, (REAL)cyr - 6.5f, 1.0f, 13.0f);
        }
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
    if (g_colorbar) InvalidateRect(g_colorbar, nullptr, FALSE);
}

// 输入态里改了数字：合法就立刻套到当前文字上（和以前的 EN_CHANGE 一致）
static void SetFontSizeFromBuf()
{
    int v = _wtoi(g_sizeBuf);
    if (v >= 8 && v <= 120) {
        g_fontH = v;
        if (g_edit) {
            g_editFont = g_fontH;
            SendMessageW(g_edit, WM_SETFONT, (WPARAM)TextFont(g_fontH, g_fontFace), TRUE);
            InvalidateRect(g_edit, nullptr, TRUE);
        }
    }
    if (g_colorbar) InvalidateRect(g_colorbar, nullptr, FALSE);
}

// 输入态吃一个字符：数字追加 / 退格删；吃掉返回 true
static bool SizeTypingKey(wchar_t ch)
{
    if (ch == 8) {
        if (g_sizeFresh) { g_sizeBuf[0] = 0; g_sizeFresh = false; }
        else {
            size_t n = wcslen(g_sizeBuf);
            if (n) g_sizeBuf[n - 1] = 0;
        }
        SetFontSizeFromBuf();
        return true;
    }
    if (ch >= L'0' && ch <= L'9') {
        if (g_sizeFresh) { g_sizeBuf[0] = 0; g_sizeFresh = false; }
        size_t n = wcslen(g_sizeBuf);
        if (n < 3) {
            g_sizeBuf[n] = ch;
            g_sizeBuf[n + 1] = 0;
            SetFontSizeFromBuf();
        }
        return true;
    }
    return false;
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
        HBRUSH bg = CreateSolidBrush(Th().fieldBg);
        HPEN pen = CreatePen(PS_SOLID, 1, Th().fieldBorder);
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
                COLORREF c = (i == g_fontFace) ? Th().pillSel : Th().hoverBg;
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
            SetTextColor(hdc, Th().text);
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
                if (g_tool == T_MOSAIC) {
                    if (g_mosaicStyle == 0)      swprintf_s(txt, cap, L"马赛克格 %dpx", 4 + kWidths[j]);
                    else if (g_mosaicStyle == 1) swprintf_s(txt, cap, L"模糊半径 %dpx", 3 * kWidths[j] + 3);
                    else                         swprintf_s(txt, cap, L"毛玻璃强度 %d 档", j + 1);
                } else if (g_tool == T_STEP) {
                    swprintf_s(txt, cap, L"标号直径 %dpx", StepDiameter(kWidths[j]));
                } else {
                    swprintf_s(txt, cap, L"线宽 %dpx", kWidths[j]);
                }
                return true;
            }
        }
    }
    if (g_tool == T_MOSAIC) {
        static const wchar_t* kStyleName[3] = { L"普通马赛克（微信式）", L"加强高斯模糊", L"毛玻璃" };
        for (int i = 0; i < 3; ++i) {
            if (x >= SwatchX(i) && x < SwatchX(i) + CB_SW && y >= cy1 - CB_SW / 2 && y < cy1 + CB_SW / 2) {
                r = RECT{ SwatchX(i), cy1 - CB_SW / 2, SwatchX(i) + CB_SW, cy1 + CB_SW / 2 };
                wcscpy_s(txt, cap, kStyleName[i]);
                return true;
            }
        }
        return false;
    }
    if (g_tool != T_STEP) {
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
    }
    if (g_tool == T_ARROW) {
        static const wchar_t* kArrowName[ARROW_STYLES] = {
            L"实心箭头", L"细线箭头", L"圆点箭头", L"燕尾箭头"
        };
        int y2 = CB_H1 + 3;
        for (int i = 0; i < ARROW_STYLES; ++i) {
            if (x >= ArrowStyleX(i) && x < ArrowStyleX(i) + CB_SW &&
                y >= y2 && y < y2 + CB_SW + 2) {
                r = RECT{ ArrowStyleX(i), y2, ArrowStyleX(i) + CB_SW, y2 + CB_SW + 2 };
                wcscpy_s(txt, cap, kArrowName[i]);
                return true;
            }
        }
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
        RECT rc{}; GetClientRect(hwnd, &rc);
        PaintBuffered(hdc, rc.right, rc.bottom, [&](HDC mem) { PaintColorbar(hwnd, mem); });
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;

    case WM_SIZE: {
        ApplyRoundRegion(hwnd, 8);      // 颜色面板圆角半径 8
        return 0;
    }
    case WM_CREATE:
        ApplyRoundRegion(hwnd, 8);
        return 0;

    case WM_CTLCOLOREDIT: {
        // 字号输入框跟着深色面板走，别露出一块系统白底
        HDC hdc = (HDC)wp;
        SetTextColor(hdc, Th().text);
        SetBkColor(hdc, Th().fieldBg);
        static HBRUSH sb = nullptr;
        if (!sb) sb = CreateSolidBrush(Th().fieldBg);
        return (LRESULT)sb;
    }

    case WM_COMMAND:
        break;

    case WM_CHAR:
        // 字号输入态：只吃数字与退格，Enter/Esc 在 WM_KEYDOWN 里收尾
        if (g_sizeTyping && g_tool == T_TEXT) {
            if (SizeTypingKey((wchar_t)wp)) return 0;
            if (wp >= 32) return 0;           // 其它字符一律吞掉，别响系统提示音
        }
        break;

    case WM_KEYDOWN:
        if (g_sizeTyping) {
            if (wp == VK_RETURN || wp == VK_ESCAPE || wp == VK_TAB) {
                g_sizeTyping = false;
                if (g_colorbar) InvalidateRect(g_colorbar, nullptr, FALSE);
                return 0;
            }
            if (wp == VK_BACK) { SendMessageW(hwnd, WM_CHAR, 8, 1); return 0; }
        }
        break;

    case WM_KILLFOCUS:
        // 色板是 NOACTIVATE 弹窗，点一下就会“失焦”一次；
        // 字号输入态由键盘（Enter/Esc）、点击别处或换工具来收尾，不跟焦点走
        break;

    case WM_LBUTTONDOWN: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        KillTimer(hwnd, TIP_TIMER);
        HideTip();

        // 点到别处就退出字号输入态
        bool inSizeNum = false;
        if (g_tool == T_TEXT) {
            int y2 = CB_H1 + 2, sx = SpinX();
            inSizeNum = (y >= y2 + 1 && y < y2 + 29 && x >= sx && x < sx + SPIN_EDIT);
        }
        if (g_sizeTyping && !inSizeNum) {
            g_sizeTyping = false;
            InvalidateRect(hwnd, nullptr, FALSE);
        }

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
            for (int i = 0; i < 3; ++i) {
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
        if (g_tool != T_STEP) {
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
        }
        if (g_tool == T_ARROW) {
            int y2 = CB_H1 + 3;
            for (int i = 0; i < ARROW_STYLES; ++i) {
                if (x >= ArrowStyleX(i) && x < ArrowStyleX(i) + CB_SW &&
                    y >= y2 && y < y2 + CB_SW + 2) {
                    HidePicker(); HideFontList();
                    g_arrowStyle = i;
                    LogF("arrow style -> %d", i);
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
            }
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
            if (inSizeNum) {
                // 点数字区域：进入输入态，第一个数字直接替换原值。
                // 键盘消息交给覆盖层处理（色板是 NOACTIVATE 弹窗，抢不到焦点）
                HidePicker(); HideFontList();
                swprintf_s(g_sizeBuf, L"%d", g_fontH);
                g_sizeTyping = true;
                g_sizeFresh  = true;
                InvalidateRect(hwnd, nullptr, FALSE);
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
                SetTimer(hwnd, TIP_TIMER, kTipDelay, nullptr);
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
static bool ShouldShowMag()
{
    if (g_magSuppress) return false;
    if (g_edit) return false;                 // 正在输入文字时不挡视线
    // 正在吸附窗口/控件时，80px 的放大镜恰好压在“W × H 按钮 名称”标签上，
    // 而且这时用户看的是整块区域，不需要像素级取样，藏起来更干净。
    if (!g_hasSel && g_haveHover) return false;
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
    if (mi < 0 || !ShouldShowMag()) return;

    MagInfo g = MagnifierGeom(mi, p);
    if (!g.shown) return;
    InvalidateVirt(g.all);
    g_magAll   = g.all;
    g_magValid = true;
}

// 屏幕坐标的「旧 + 新」并集（带外扩），用于拖动时只刷变化的那几块
static void InvalidateUnion(const RECT& a, const RECT& b, int margin)
{
    RECT u;
    UnionRect(&u, &a, &b);
    InflateRect(&u, margin, margin);
    InvalidateVirt(u);
}

static void DrawOverlay(HDC hdc, int idx, const RECT* dirty)
{
    const MonitorGrab& m = g_mons[idx];

    // 脏矩形：只在 ps.rcPaint 范围内重铺底色 + 裁掉区外图元。
    // 拖动标注时每帧从「整屏 8 MB 重铺」降到「几个几十像素的小方块」。
    RECT clip{ 0, 0, m.w, m.h };
    if (dirty && !IntersectRect(&clip, &clip, dirty)) return;
    int savedDc = SaveDC(hdc);
    IntersectClipRect(hdc, clip.left, clip.top, clip.right, clip.bottom);

    // 底：压暗副本（一次 BitBlt，取代原来的逐帧多次 AlphaBlend）
    HDC base = m.dimDc ? m.dimDc : m.dc;
    BitBlt(hdc, clip.left, clip.top, clip.right - clip.left, clip.bottom - clip.top,
           base, clip.left, clip.top, SRCCOPY);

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
                wchar_t txt[128];
                const HoverCand* cand = HoverCandNow();
                wchar_t extra[64] = L"";
                if (cand && cand->kind[0]) {
                    swprintf_s(extra, L"  %s", cand->kind);
                    if (cand->name[0]) {
                        wchar_t nm[40];
                        wcsncpy_s(nm, cand->name, 18);
                        // 截断后可能停在 "App - " 这种分隔符上，收掉尾部空格与连字符
                        for (size_t k = wcslen(nm); k > 0; --k) {
                            wchar_t c = nm[k - 1];
                            if (c == L' ' || c == L'-' || c == L'|') nm[k - 1] = 0;
                            else break;
                        }
                        if (nm[0]) {
                            wcscat_s(extra, L" ");
                            wcscat_s(extra, nm);
                        }
                    }
                }
                if (g_cands.size() > 1)
                    swprintf_s(txt, L"%d × %d%s   滚轮换层 · 单击采纳",
                               (int)(g_hoverRect.right - g_hoverRect.left),
                               (int)(g_hoverRect.bottom - g_hoverRect.top), extra);
                else
                    swprintf_s(txt, L"%d × %d%s   单击采纳",
                               (int)(g_hoverRect.right - g_hoverRect.left),
                               (int)(g_hoverRect.bottom - g_hoverRect.top), extra);
                int x = hs.left, y = hs.top - 30;
                if (y < 4) y = hs.top + 6;
                DrawLabelBox(hdc, x, y, txt, g_fontLabel);
            }
        } else if (idx == 0) {
            const wchar_t* hint = L"拖拽选择区域    悬停单击选窗口/控件（滚轮换层）    Enter 复制    Ctrl+S 保存    Esc 取消";
            int tw = 0;
            HGDIOBJ of = SelectObject(hdc, g_fontLabel);
            SIZE sz{};
            GetTextExtentPoint32W(hdc, hint, (int)wcslen(hint), &sz);
            tw = sz.cx + 14;
            SelectObject(hdc, of);
            DrawLabelBox(hdc, (m.w - tw) / 2, 48, hint, g_fontLabel);
        }
        if (cursorHere && ShouldShowMag()) DrawMagnifier(hdc, idx, cursor, MagnifierGeom(idx, cursor));
        RestoreDC(hdc, savedDc);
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
    DrawSnapGuides(hdc, ls, POINT{ m.rect.left, m.rect.top });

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

    // 拖动已有标注（Ctrl + 拖）时也描一圈虚线，知道在挪哪一层
    if (!g_edit && g_dragMode == 7 && g_moveIdx >= 0 && g_moveIdx < (int)g_shapes.size()) {
        RECT b = ShapeBox(g_shapes[g_moveIdx]);
        RECT r{ b.left - m.rect.left - 2, b.top - m.rect.top - 2,
                b.right - m.rect.left + 2, b.bottom - m.rect.top + 2 };
        HPEN bp = CreatePen(PS_DOT, 1, RGB(47, 111, 237));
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

    if (cursorHere && ShouldShowMag()) DrawMagnifier(hdc, idx, cursor, MagnifierGeom(idx, cursor));
    RestoreDC(hdc, savedDc);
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
    if (s.type == T_STEP) {
        int r = StepDiameter(s.width) / 2 + pad;
        int dx = p.x - s.a.x, dy = p.y - s.a.y;
        return dx * dx + dy * dy <= r * r;
    }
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
    if (s.type == T_STEP) {
        int r = StepDiameter(s.width) / 2;
        return RECT{ s.a.x - r, s.a.y - r, s.a.x + r, s.a.y + r };
    }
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

    RECT box   = g_editBox;
    int  fh    = g_editFont;
    int  sidx  = g_editShape;

    DestroyWindow(h);
    g_editIdx   = -1;
    g_editShape = -1;

    std::wstring t = buf;
    while (!t.empty() && (t.back() == L'\r' || t.back() == L'\n' || t.back() == L' ' || t.back() == L'\t'))
        t.pop_back();

    if (sidx >= 0 && sidx < (int)g_shapes.size()) {
        // 改的是已有文字图层：内容清空就当删掉这一层
        Shape& s = g_shapes[sidx];
        if (t.empty()) {
            g_shapes.erase(g_shapes.begin() + sidx);
            LogF("text layer %d removed (empty)", sidx);
        } else {
            s.text     = t;
            s.a        = POINT{ box.left,  box.top };
            s.b        = POINT{ box.right, box.bottom };
            s.fontH    = fh;
            s.fontFace = g_fontFace;
            s.bg       = g_textBg;
            s.color    = g_color;
            LogF("text layer %d edited: %d chars", sidx, (int)t.size());
        }
        g_redo.clear();
    } else if (!t.empty()) {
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
    g_editShape = -1;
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
// base 非空 = 正在改一条已有的文字图层（shapeIdx 是它在 g_shapes 里的下标）
static void StartTextEditOn(HWND owner, RECT boxVirt, const Shape* base, int shapeIdx)
{
    CommitText();
    int idx = (int)GetWindowLongPtrW(owner, GWLP_USERDATA);
    if (idx < 0 || idx >= (int)g_mons.size()) return;
    const MonitorGrab& m = g_mons[idx];

    ClampToSel(boxVirt);
    g_editBox   = boxVirt;
    g_editIdx   = idx;
    g_editShape = base ? shapeIdx : -1;
    if (base) {
        g_editFont = base->fontH;
        g_fontFace = base->fontFace;
        g_color    = base->color;
        g_textBg   = base->bg;
    } else {
        g_editFont = g_fontH;
    }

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
    if (!g_edit) { g_editIdx = -1; g_editShape = -1; return; }

    SendMessageW(g_edit, WM_SETFONT, (WPARAM)TextFont(g_editFont, g_fontFace), TRUE);
    SendMessageW(g_edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(2, 2));
    SendMessageW(g_edit, EM_SETLIMITTEXT, 2000, 0);
    if (base && !base->text.empty()) {
        SetWindowTextW(g_edit, base->text.c_str());
        SendMessageW(g_edit, EM_SETSEL, (WPARAM)base->text.size(), -1);   // 光标落到末尾，接着往下改
    }
    g_editProc = (WNDPROC)SetWindowLongPtrW(g_edit, GWLP_WNDPROC, (LONG_PTR)EditProc);
    SetFocus(g_edit);
    InvalidateRect(owner, nullptr, FALSE);
    if (base)
        LogF("text edit layer %d: box %ldx%ld font %d", shapeIdx,
             boxVirt.right - boxVirt.left, boxVirt.bottom - boxVirt.top, g_editFont);
    else
        LogF("text edit: box %ldx%ld font %d",
             boxVirt.right - boxVirt.left, boxVirt.bottom - boxVirt.top, g_editFont);
}

static void StartTextEdit(HWND owner, RECT boxVirt)
{
    StartTextEditOn(owner, boxVirt, nullptr, -1);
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

// 右键 = 重新拉选区：清掉选区与所有标注，回到刚进截图时的状态（画面仍冻结）。
// 没选区时右键才是“退出”。
static void ResetToSelecting(const char* why)
{
    if (g_edit) CancelText();
    HidePicker();
    HideFontList();
    HideTip();

    g_shapes.clear();
    g_redo.clear();
    g_pendingActive = false;
    g_hasSel   = false;
    g_tool     = T_NONE;
    g_dragMode = 0;
    g_dragHandle = -1;
    g_haveHover  = false;
    g_hoverRect  = RECT{ 0, 0, 0, 0 };
    ClearSnapGuides();

    LogF("reselect: %s", why);
    HideToolbar();
    RefreshOverlays();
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
            RECT r = ps.rcPaint;
            if (IsRectEmpty(&r)) r = RECT{ 0, 0, m.w, m.h };
            bool full = (r.left <= 0 && r.top <= 0 && r.right >= m.w && r.bottom >= m.h);
            DrawOverlay(m.bufDc, idx, full ? nullptr : &r);
            r.left   = std::max<LONG>(0, r.left);
            r.top    = std::max<LONG>(0, r.top);
            r.right  = std::min<LONG>(m.w, r.right);
            r.bottom = std::min<LONG>(m.h, r.bottom);
            if (r.right > r.left && r.bottom > r.top)
                BitBlt(hdc, r.left, r.top, r.right - r.left, r.bottom - r.top,
                       m.bufDc, r.left, r.top, SRCCOPY);
        } else {
            DrawOverlay(hdc, idx, nullptr);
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

    case WM_TIMER:
        // 光标不动时也要跟：UIA 元素树是异步算的，晚到一步就让选区自动变精细
        if (wp == HOVER_TIMER && g_overlayOpen && !g_hasSel && g_dragMode == 0 && !g_edit) {
            if (UpdateHover()) RefreshOverlays();
        }
        return 0;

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

    case WM_MOUSEWHEEL: {
        // 悬停时滚轮换层：任务栏那一条 / 单个图标、整块聊天区 / 其中某一条
        if (g_hasSel || g_cands.size() < 2) return 0;
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        int lvl = g_level + (delta > 0 ? 1 : -1);
        if (lvl < 0) lvl = 0;
        if (lvl > (int)g_cands.size() - 1) lvl = (int)g_cands.size() - 1;
        if (lvl != g_level) {
            g_level = lvl;
            ApplyHoverLevel();
            const HoverCand* hc = HoverCandNow();
            if (hc) LogF("hover level %d/%d -> %ldx%ld", g_level + 1, (int)g_cands.size(),
                         hc->r.right - hc->r.left, hc->r.bottom - hc->r.top);
            RefreshOverlays();
        }
        return 0;
    }

    case WM_LBUTTONDOWN: {

        // 正在输入字号时，点画面只负责收尾，不再顺手起一个新标注
        if (g_sizeTyping) {
            g_sizeTyping = false;
            if (g_colorbar && IsWindow(g_colorbar)) InvalidateRect(g_colorbar, nullptr, FALSE);
            return 0;
        }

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
        // 只有真正开始拖动时才捕获鼠标。“点一下就完成”的动作（步骤序号、
        // 点已有文字图层再编辑）如果也捕获，WM_LBUTTONUP 会因为 g_dragMode==0
        // 提前 return，捕获永远不释放 —— 之后所有鼠标消息都被吞到覆盖层上，
        // 工具栏就再也点不动了。
        auto beginDrag = [hwnd](int mode) {
            g_dragMode = mode;
            SetCapture(hwnd);
        };
        POINT p;
        GetCursorPos(&p);
        p = ClampPoint(p);

        if (!g_hasSel) {
            g_pressHover     = g_haveHover;
            g_pressHoverRect = g_hoverRect;
            beginDrag(1);
            g_dragStart = p;
            g_sel = ClampRect(RECT{ p.x, p.y, p.x + 2, p.y + 2 });
            g_hasSel = true;
            HideToolbar();
        } else if (g_tool == T_MOVE) {
            // 移动工具：整体平移选区连同所有标注
            bool inSel = PtInRect(&g_sel, p) != 0;
            if (inSel || HitHandle(g_sel, p) >= 0) {
                beginDrag(6);
                g_dragStart  = p;
                g_selSnap    = g_sel;
                g_shapesSnap = g_shapes;
            }
        } else if (g_tool != T_NONE) {
            int h = HitHandle(g_sel, p);
            if (h >= 0 && !(GetKeyState(VK_CONTROL) & 0x8000)) {
                // 工具激活时，边框 / 四角拖拽仍然是调整选区
                beginDrag(3);
                g_dragHandle = h;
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
                        beginDrag(7);
                        g_dragStart  = p;
                        g_shapesSnap = g_shapes;
                        LogF("layer pick %d/%d", pick + 1, (int)g_shapes.size());
                        RefreshOverlays();
                        return 0;
                    }
                }
                if (g_tool == T_STEP) {
                    // 步骤序号：单击落点，不拖拽；编号由 RenumberSteps 按顺序重排
                    Shape sh;
                    sh.type  = T_STEP;
                    sh.a = sh.b = p;
                    sh.width = g_width;
                    g_shapes.push_back(sh);
                    g_redo.clear();
                    LogF("step badge at (%d,%d)", p.x, p.y);
                    RefreshOverlays();
                    return 0;
                }
                if (g_tool == T_TEXT) {
                    // 点在已有文字图层上：直接接着改这一条，不必重新拉框
                    int hit = -1;
                    for (int i = (int)g_shapes.size() - 1; i >= 0; --i) {
                        if (g_shapes[i].type == T_TEXT && ShapeHit(g_shapes[i], p)) { hit = i; break; }
                    }
                    if (hit >= 0) {
                        RECT box = Normalize(g_shapes[hit].a, g_shapes[hit].b);
                        g_moveIdx = hit;
                        Shape base = g_shapes[hit];     // 先拷贝：CommitText 里可能改动容器
                        g_dragMode = 0;
                        StartTextEditOn(hwnd, box, &base, hit);
                        RefreshOverlays();
                        UpdateToolbar();
                        return 0;
                    }
                    // 文本：按下后拖出文本框，松手才进输入
                    beginDrag(5);
                    g_pending.type   = T_TEXT;
                    g_pending.a      = p;
                    g_pending.b      = p;
                    g_pending.color  = g_color;
                    g_pending.fontH  = g_fontH;
                    g_pending.width  = g_width;
                    g_pending.pts.clear();
                    g_pendingActive  = true;
                } else {
                    beginDrag(4);
                    g_pending.type  = g_tool;
                    g_pending.a     = p;
                    g_pending.b     = p;
                    g_pending.color = g_color;
                    g_pending.width = g_width;
                    g_pending.style = g_mosaicStyle;
                    g_pending.arrow = g_arrowStyle;
                    g_pending.pts.clear();
                    g_pending.pts.push_back(p);
                    g_pendingActive = true;
                }
            } else {
                beginDrag(1);
                g_dragStart = p;
                g_sel = RECT{ p.x, p.y, p.x + 1, p.y + 1 };
            }
        } else {
            int h = HitHandle(g_sel, p);
            if (h >= 0) {
                beginDrag(3);
                g_dragHandle = h;
            } else if (PtInRect(&g_sel, p)) {
                beginDrag(2);
                g_dragStart = p;
                g_selStart = g_sel;
            } else {
                beginDrag(1);
                g_dragStart = p;
                g_sel = RECT{ p.x, p.y, p.x + 1, p.y + 1 };
            }
        }
        RefreshOverlays();
        return 0;
    }

    case WM_MOUSEMOVE: {
        POINT p;
        GetCursorPos(&p);

        if (g_dragMode == 1) {
            RECT was = g_sel;
            POINT q = SnapDragPoint(ClampPoint(p), true, true);
            RECT r = Normalize(g_dragStart, q);
            g_sel = ClampRect(r);
            if (g_sel.right - g_sel.left < 2) g_sel.right = g_sel.left + 2;
            if (g_sel.bottom - g_sel.top < 2) g_sel.bottom = g_sel.top + 2;
            InvalidateUnion(was, g_sel, 40);
            UpdateToolbar();
        } else if (g_dragMode == 2) {
            RECT was = g_sel;
            int dx = p.x - g_dragStart.x;
            int dy = p.y - g_dragStart.y;
            RECT r = g_selStart;
            OffsetRect(&r, dx, dy);
            if (r.left < g_vrect.left) OffsetRect(&r, g_vrect.left - r.left, 0);
            if (r.top < g_vrect.top) OffsetRect(&r, 0, g_vrect.top - r.top);
            if (r.right > g_vrect.right) OffsetRect(&r, g_vrect.right - r.right, 0);
            if (r.bottom > g_vrect.bottom) OffsetRect(&r, 0, g_vrect.bottom - r.bottom);
            SnapMoveRect(r);                    // 整块移动时贴着画面上的边
            g_sel = r;
            InvalidateUnion(was, g_sel, 40);
            UpdateToolbar();
        } else if (g_dragMode == 3) {
            // 只吸"正在动的那几条边"：竖边拖只改 x，横边拖只改 y，四角两边都吸
            int hh = g_dragHandle;
            bool moveX = (hh == 0 || hh == 2 || hh == 3 || hh == 4 || hh == 6 || hh == 7);
            bool moveY = (hh == 0 || hh == 1 || hh == 2 || hh == 4 || hh == 5 || hh == 6);
            RECT was = g_sel;
            ApplyResize(SnapDragPoint(ClampPoint(p), moveX, moveY));
            InvalidateUnion(was, g_sel, 40);
            UpdateToolbar();
        } else if (g_dragMode == 4) {
            RECT was = ShapeBox(g_pending);
            POINT q = ClampPoint(p);
            if (g_pending.type == T_PEN) {
                if (g_pending.pts.empty() ||
                    abs(q.x - g_pending.pts.back().x) + abs(q.y - g_pending.pts.back().y) >= 2)
                    g_pending.pts.push_back(q);
            }
            q = ShiftConstrain(g_pending, q);
            g_pending.b = q;
            InvalidateUnion(was, ShapeBox(g_pending), 24);
        } else if (g_dragMode == 6) {
            RECT was = g_sel;
            int dx = p.x - g_dragStart.x, dy = p.y - g_dragStart.y;
            RECT r = g_selSnap;
            OffsetRect(&r, dx, dy);
            if (r.left < g_vrect.left)   { dx += g_vrect.left - r.left;  OffsetRect(&r, g_vrect.left - r.left, 0); }
            if (r.top < g_vrect.top)     { dy += g_vrect.top - r.top;    OffsetRect(&r, 0, g_vrect.top - r.top); }
            if (r.right > g_vrect.right) { dx -= r.right - g_vrect.right; OffsetRect(&r, g_vrect.right - r.right, 0); }
            if (r.bottom > g_vrect.bottom) { dy -= r.bottom - g_vrect.bottom; OffsetRect(&r, 0, g_vrect.bottom - r.bottom); }
            // 吸附可能微调整块位置：位移量要跟着重算，标注才不会跟选区脱开
            int oldLeft = r.left, oldTop = r.top;
            SnapMoveRect(r);
            dx += r.left - oldLeft;
            dy += r.top - oldTop;
            g_sel = r;
            g_shapes = g_shapesSnap;
            for (auto& s : g_shapes) OffsetShape(s, dx, dy);
            InvalidateUnion(was, g_sel, 40);
            UpdateToolbar();
        } else if (g_dragMode == 7) {
            if (g_moveIdx >= 0 && g_moveIdx < (int)g_shapesSnap.size() && g_moveIdx < (int)g_shapes.size()) {
                Shape s = g_shapesSnap[g_moveIdx];
                RECT was = ShapeBox(s);
                int dx = p.x - g_dragStart.x, dy = p.y - g_dragStart.y;
                RECT bb = ShapeBox(s);
                if (bb.left + dx < g_sel.left)     dx = g_sel.left - bb.left;
                if (bb.top + dy < g_sel.top)       dy = g_sel.top - bb.top;
                if (bb.right + dx > g_sel.right)   dx = g_sel.right - bb.right;
                if (bb.bottom + dy > g_sel.bottom) dy = g_sel.bottom - bb.bottom;
                OffsetShape(s, dx, dy);
                g_shapes[g_moveIdx] = s;
                InvalidateUnion(was, ShapeBox(s), 24);
            }
        } else if (g_dragMode == 5) {
            RECT was = ShapeBox(g_pending);
            POINT q = ClampPoint(p);
            q.x = std::max(g_sel.left, std::min<LONG>(q.x, g_sel.right));
            q.y = std::max(g_sel.top,  std::min<LONG>(q.y, g_sel.bottom));
            g_pending.b = q;
            InvalidateUnion(was, ShapeBox(g_pending), 24);
        } else {
            bool hoverChanged = false;
            if (!g_hasSel) hoverChanged = UpdateHover();
            if (hoverChanged) RefreshOverlays();   // 悬停窗口变了才整屏刷
            else RefreshCursorVisual();            // 否则只刷放大镜那一小块
        }
        return 0;
    }

    case WM_LBUTTONUP: {
        if (!g_dragMode) {
            // 兜底：任何路径下都不该留着悬空的鼠标捕获
            if (GetCapture() == hwnd) ReleaseCapture();
            return 0;
        }
        ReleaseCapture();
        POINT p;
        GetCursorPos(&p);

        if (g_dragMode == 1) {
            // 松手这一下也要吸：否则最后一步的坐标会把拖拽中的吸附结果覆盖掉
            POINT q = SnapDragPoint(ClampPoint(p), true, true);
            RECT r = ClampRect(Normalize(g_dragStart, q));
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

        LogF("sel %ld,%ld %ldx%ld%s", g_sel.left, g_sel.top,
             g_sel.right - g_sel.left, g_sel.bottom - g_sel.top,
             (g_snapV || g_snapH) ? " snap" : "");
        g_dragMode = 0;
        g_dragHandle = -1;
        ClearSnapGuides();
        RefreshOverlays();
        UpdateToolbar();
        return 0;
    }

    case WM_RBUTTONUP:
        if (g_hasSel) {                     // 已有选区：右键重新拉选区，不退出
            ResetToSelecting("right click");
            return 0;
        }
        PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"cancel by right click");
        return 0;

    case WM_CHAR:
        if (g_sizeTyping) {
            if (SizeTypingKey((wchar_t)wp)) return 0;
            if (wp >= 32) return 0;
        }
        break;

    case WM_KEYDOWN: {
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if (g_edit) CommitText();      // 焦点被清空后仍能靠键盘收尾

        // 字号输入态：Enter/Esc 收尾，别的键（含撤销、工具快捷键）先别触发
        if (g_sizeTyping) {
            if (wp == VK_RETURN || wp == VK_ESCAPE || wp == VK_TAB) {
                g_sizeTyping = false;
                if (g_colorbar && IsWindow(g_colorbar)) InvalidateRect(g_colorbar, nullptr, FALSE);
                return 0;
            }
            if (wp == VK_BACK) { SizeTypingKey(8); return 0; }
            return 0;
        }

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

        // 工具快捷键（和悬停提示里写的一致）
        if (!ctrl) {
            ToolType t = T_NONE;
            switch (wp) {
            case 'R': t = T_RECT;    break;
            case 'O': t = T_ELLIPSE; break;
            case 'A': t = T_ARROW;   break;
            case 'L': t = T_LINE;    break;
            case 'P': t = T_PEN;     break;
            case 'T': t = T_TEXT;    break;
            case 'M': t = T_MOSAIC;  break;
            case 'N': t = T_STEP;    break;
            case 'V': t = T_MOVE;    break;
            default: break;
            }
            if (t != T_NONE) {
                if (g_hasSel) { SetTool(t); UpdateToolbar(); }
                return 0;
            }
        }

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
        // 输入时就按选的颜色显示，所见即所得。
        // 以前这里把“太暗的颜色”强行换成白色，结果选黑色也变白，等于配色失效。
        SetTextColor(hdc, g_color);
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
static const int TB_SEP   = 15;      // 分组间距，中间画一条 1px 短竖线
static const int TB_H     = 36;
static const int TB_COUNT = 15;

// 工具栏全表驱动：顺序 / 分组 / 图标 / 提示都写在这里
// 布局：0 移动选区 | 1-8 工具 | 9-10 撤销重做 | 11-13 另存为、贴图、关闭 | 14 复制到剪贴板
enum { TBK_TOOL = 0, TBK_ACT };
enum { TBA_UNDO = 0, TBA_REDO, TBA_COPY, TBA_SAVE, TBA_PIN, TBA_CLOSE };

struct TbBtnDef {
    int            kind;       // TBK_TOOL / TBK_ACT
    ToolType       tool;       // kind == TBK_TOOL 时有效
    int            action;     // kind == TBK_ACT 时有效
    int            icon;       // DrawIcon 图标下标
    const wchar_t* tip;
    bool           sepBefore;  // 前面留一段分组空隙
};

static const TbBtnDef kBtns[TB_COUNT] = {
    { TBK_TOOL, T_MOVE,    0,          7, L"移动选区（连同标注一起拖动）  <V>", false },
    { TBK_TOOL, T_RECT,    0,          0, L"矩形  <R>",                        true  },
    { TBK_TOOL, T_ELLIPSE, 0,          1, L"椭圆  <O>",                        false },
    { TBK_TOOL, T_ARROW,   0,          2, L"箭头  <A>",                        false },
    { TBK_TOOL, T_LINE,    0,          3, L"直线  <L>",                        false },
    { TBK_TOOL, T_PEN,     0,          4, L"画笔  <P>",                        false },
    { TBK_TOOL, T_TEXT,    0,          5, L"文字，拖动拉出文本框  <T>",        false },
    { TBK_TOOL, T_MOSAIC,  0,          6, L"马赛克  <M>",                      false },
    { TBK_TOOL, T_STEP,    0,         15, L"步骤序号，单击落点  <N>",       false },
    { TBK_ACT,  T_NONE,    TBA_UNDO,   8, L"撤销  <Ctrl+Z>",                   true  },
    { TBK_ACT,  T_NONE,    TBA_REDO,   9, L"重做  <Ctrl+Y>",                   false },
    { TBK_ACT,  T_NONE,    TBA_SAVE,  11, L"另存为…  <Ctrl+S>",                 true  },
    { TBK_ACT,  T_NONE,    TBA_PIN,   12, L"贴图到屏幕",                        false },
    { TBK_ACT,  T_NONE,    TBA_CLOSE, 13, L"关闭  <Esc>",                       false },
    { TBK_ACT,  T_NONE,    TBA_COPY,  14, L"复制到剪贴板  <Ctrl+C>",            false },
};

static int ButtonX(int i)
{
    int x = TB_PAD;
    for (int k = 0; k < i && k < TB_COUNT; ++k) {
        if (kBtns[k].sepBefore) x += TB_SEP;
        x += TB_BTN;
    }
    if (i >= 0 && i < TB_COUNT && kBtns[i].sepBefore) x += TB_SEP;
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

// 只刷一个按钮格子：整窗重绘是工具栏闪烁的主因
static void InvalidateButton(HWND h, int i)
{
    if (!h || !IsWindow(h) || i < 0 || i >= TB_COUNT) return;
    RECT r{ ButtonX(i) - 1, TB_PAD - 1, ButtonX(i) + TB_BTN + 1, TB_PAD + TB_BTN + 1 };
    InvalidateRect(h, &r, FALSE);
}
// ---------------- 工具栏图标：GDI+ 扁平线性，统一 1.6px 笔画 + 圆头端点 ----------------
static void IconTri(Gdiplus::Graphics& g, Gdiplus::Brush& br, REAL x, REAL y, double dir, REAL size)
{
    double ux = cos(dir), uy = sin(dir), px = -uy, py = ux;
    Gdiplus::PointF p[3] = {
        Gdiplus::PointF(x, y),
        Gdiplus::PointF((REAL)(x - ux * size + px * size * 0.58), (REAL)(y - uy * size + py * size * 0.58)),
        Gdiplus::PointF((REAL)(x - ux * size - px * size * 0.58), (REAL)(y - uy * size - py * size * 0.58))
    };
    g.FillPolygon(&br, p, 3);
}

static void DrawIcon(HDC hdc, int idx, int cx, int cy, COLORREF col)
{
    const REAL PI = 3.14159265f;

    // 文字图标直接用字体渲染（墨迹居中，笔画不发虚）
    if (idx == 5) {
        RECT nb{ (LONG)cx - 7, (LONG)cy - 7, (LONG)cx + 7, (LONG)cy + 7 };
        DrawTextInkCentered(hdc, L"T", 14, true, nb, col, L"Microsoft YaHei UI");
        return;
    }

    Gdiplus::Graphics g(hdc);
    GdiPlusBegin(g);

    Gdiplus::Color c(255, GetRValue(col), GetGValue(col), GetBValue(col));
    Gdiplus::Pen pen(c, 1.6f);
    pen.SetLineCap(Gdiplus::LineCapRound, Gdiplus::LineCapRound, Gdiplus::DashCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    Gdiplus::SolidBrush br(c);

    const REAL s = 7.0f;
    const REAL L = (REAL)cx - s, T = (REAL)cy - s, R = (REAL)cx + s, B = (REAL)cy + s;

    switch (idx) {
    case 0: {   // 矩形
        Gdiplus::GraphicsPath p;
        RoundPath(p, Gdiplus::RectF(L, T, s * 2, s * 2), 2.4f);
        g.DrawPath(&pen, &p);
        break;
    }
    case 1:     // 椭圆
        g.DrawEllipse(&pen, L, T, s * 2, s * 2);
        break;
    case 2: {   // 箭头：斜杆 + 实心三角头，和画出来的一致
        const double ux = 0.70711, uy = -0.70711, px = 0.70711, py = 0.70711;
        const REAL hd = 6.6f;
        g.DrawLine(&pen, L + 1.2f, B - 1.2f, (REAL)(R - ux * hd), (REAL)(T - uy * hd));
        Gdiplus::PointF tri[3] = {
            Gdiplus::PointF(R, T),
            Gdiplus::PointF((REAL)(R - ux * hd + px * 3.0), (REAL)(T - uy * hd + py * 3.0)),
            Gdiplus::PointF((REAL)(R - ux * hd - px * 3.0), (REAL)(T - uy * hd - py * 3.0))
        };
        g.FillPolygon(&br, tri, 3);
        break;
    }
    case 3:     // 直线
        g.DrawLine(&pen, L, B, R, T);
        break;
    case 4: {   // 画笔：一笔 S 形曲线，和直线/箭头一眼区分
        Gdiplus::GraphicsPath p;
        p.AddBezier(L + 0.6f, B - 0.4f, L + 2.4f, T + 1.0f, R - 2.4f, B - 1.0f, R - 0.6f, T + 0.4f);
        g.DrawPath(&pen, &p);
        break;
    }
    case 6: {   // 马赛克：3×3 实心棋盘（4px 单元，角+心亮，读起来是“块”而不是点点）
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                if ((i + j) % 2 == 0)
                    g.FillRectangle(&br, (REAL)cx - 6 + i * 4, (REAL)cy - 6 + j * 4, 4.0f, 4.0f);
        break;
    }
    case 7: {   // 移动：十字 + 四向箭头
        const REAL gap = 4.0f;
        g.DrawLine(&pen, L + gap, (REAL)cy, R - gap, (REAL)cy);
        g.DrawLine(&pen, (REAL)cx, T + gap, (REAL)cx, B - gap);
        IconTri(g, br, R, (REAL)cy, 0.0, 4.2f);
        IconTri(g, br, L, (REAL)cy, PI, 4.2f);
        IconTri(g, br, (REAL)cx, T, -PI / 2, 4.2f);
        IconTri(g, br, (REAL)cx, B, PI / 2, 4.2f);
        break;
    }
    case 8:     // 撤销
    case 9: {   // 重做：同一套弧线 + 箭头，重做左右镜像
        int st = g.Save();
        if (idx == 9) {
            g.TranslateTransform((REAL)(cx * 2), 0.0f);
            g.ScaleTransform(-1.0f, 1.0f);
        }
        const REAL r = 6.2f, oy = 1.6f;
        Gdiplus::GraphicsPath p;
        p.AddArc((REAL)cx - r, (REAL)cy - r + oy, r * 2, r * 2, 180.0f, 205.0f);
        g.DrawPath(&pen, &p);
        Gdiplus::PointF head[3] = {
            Gdiplus::PointF((REAL)cx - r, (REAL)cy + oy + 3.6f),
            Gdiplus::PointF((REAL)cx - r - 3.4f, (REAL)cy + oy - 2.2f),
            Gdiplus::PointF((REAL)cx - r + 3.4f, (REAL)cy + oy - 2.2f)
        };
        g.FillPolygon(&br, head, 3);
        g.Restore(st);
        break;
    }
    case 10: {  // 复制：两张纸（后页只画上边与左边）
        {
            Gdiplus::GraphicsPath p;
            p.AddLine(L, B - 9.0f, L, T + 1.0f);
            p.AddLine(L, T + 1.0f, R - 9.0f, T + 1.0f);
            pen.SetLineJoin(Gdiplus::LineJoinRound);
            g.DrawPath(&pen, &p);
        }
        {
            Gdiplus::GraphicsPath p;
            RoundPath(p, Gdiplus::RectF(L + 4.6f, T + 4.6f, s * 2 - 4.6f, s * 2 - 4.6f), 2.0f);
            g.DrawPath(&pen, &p);
        }
        break;
    }
    case 11: {  // 另存为：软盘（右上角切角 + 上滑盖 + 下标签，Word / 资源管理器同款）
        const REAL x0 = (REAL)cx - 6, y0 = (REAL)cy - 6;
        const REAL x1 = (REAL)cx + 6, y1 = (REAL)cy + 6;
        Gdiplus::GraphicsPath outer;
        outer.AddLine(x0 + 2.0f, y0, x1 - 3.2f, y0);
        outer.AddLine(x1 - 3.2f, y0, x1, y0 + 3.2f);      // 切角
        outer.AddLine(x1, y0 + 3.2f, x1, y1 - 1.0f);
        outer.AddLine(x1, y1 - 1.0f, x1 - 1.0f, y1);
        outer.AddLine(x1 - 1.0f, y1, x0 + 2.0f, y1);
        outer.AddLine(x0 + 2.0f, y1, x0, y1 - 2.0f);
        outer.AddLine(x0, y1 - 2.0f, x0, y0 + 2.0f);
        outer.AddLine(x0, y0 + 2.0f, x0 + 2.0f, y0);
        outer.CloseFigure();
        g.DrawPath(&pen, &outer);
        // 上方金属滑盖
        g.FillRectangle(&br, (REAL)cx - 2.6f, y0 + 1.2f, 5.2f, 3.2f);
        // 下方标签纸
        Gdiplus::Pen thin(c, 1.4f);
        g.DrawRectangle(&thin, (REAL)cx - 3.4f, (REAL)cy + 1.6f, 6.8f, 3.4f);
        break;
    }
    case 12: {  // 贴图：斜 45° 的图钉（钉帽 + 钉肩 + 钉尖），"把这块图钉到屏幕上"
        int st = g.Save();
        g.TranslateTransform((REAL)cx, (REAL)cy - 0.2f);
        g.RotateTransform(45.0f);                      // 顺时针 45°：帽在右上、针尖在左下
        Gdiplus::GraphicsPath cap;
        RoundPath(cap, Gdiplus::RectF(-3.1f, -5.4f, 6.2f, 5.2f), 1.2f);
        g.FillPath(&br, &cap);                          // 钉帽
        g.FillRectangle(&br, -1.7f, -0.4f, 3.4f, 2.2f); // 钉肩
        Gdiplus::Pen nd(c, 2.0f);                       // 钉尖
        nd.SetLineCap(Gdiplus::LineCapRound, Gdiplus::LineCapRound, Gdiplus::DashCapRound);
        g.DrawLine(&nd, 0.0f, 1.6f, 0.0f, 5.2f);
        g.Restore(st);
        break;
    }
    case 13:    // 关闭
        g.DrawLine(&pen, L + 1.2f, T + 1.2f, R - 1.2f, B - 1.2f);
        g.DrawLine(&pen, R - 1.2f, T + 1.2f, L + 1.2f, B - 1.2f);
        break;
    case 14: {  // 复制：对勾
        Gdiplus::Pen ck(c, 1.9f);
        ck.SetLineCap(Gdiplus::LineCapRound, Gdiplus::LineCapRound, Gdiplus::DashCapRound);
        ck.SetLineJoin(Gdiplus::LineJoinRound);
        Gdiplus::GraphicsPath p;
        p.AddLine(L + 0.6f, (REAL)cy + 0.4f, (REAL)cx - 1.4f, B - 0.6f);
        p.AddLine((REAL)cx - 1.4f, B - 0.6f, R - 0.4f, T + 0.8f);
        g.DrawPath(&ck, &p);
        break;
    }
    case 15: {  // 步骤序号：圆圈 + 手画数字 1（12px 的字在圆里必然发虚，直接用笔画）
        g.DrawEllipse(&pen, L, T, s * 2, s * 2);
        Gdiplus::Pen one(c, 1.7f);
        one.SetLineCap(Gdiplus::LineCapRound, Gdiplus::LineCapRound, Gdiplus::DashCapRound);
        g.DrawLine(&one, (REAL)cx, (REAL)cy - 3.4f, (REAL)cx, (REAL)cy + 3.6f);
        g.DrawLine(&one, (REAL)cx - 2.0f, (REAL)cy - 1.6f, (REAL)cx, (REAL)cy - 3.4f);
        break;
    }
    default:
        break;
    }
}
static void PaintToolbar(HDC hdc, const RECT& rc)
{
    EnsureGdiPlus();

    {
        Gdiplus::Graphics g(hdc);
        GdiPlusBegin(g);
        Gdiplus::SolidBrush bg(ToC(Th().barBg));
        // 整块先填满：圆角外侧的像素也有人画，不会再是黑的
        g.FillRectangle(&bg, (REAL)0, (REAL)0, (REAL)rc.right, (REAL)rc.bottom);
        Gdiplus::RectF r((REAL)rc.left + 0.5f, (REAL)rc.top + 0.5f,
                         (REAL)rc.right - rc.left - 1.0f, (REAL)rc.bottom - rc.top - 1.0f);
        Gdiplus::GraphicsPath p;
        RoundPath(p, r, 9.0f);
        g.FillPath(&bg, &p);
        Gdiplus::Pen pen(ToC(Th().barBorder), 1.0f);
        g.DrawPath(&pen, &p);
    }

    // 分组竖线：工具 / 撤销重做 / 导出动作 三段之间各一条短竖线
    {
        Gdiplus::Graphics g(hdc);
        GdiPlusBegin(g);
        Gdiplus::Pen sep(ToC(Th().divider), 1.0f);
        for (int i = 1; i < TB_COUNT; ++i) {
            if (!kBtns[i].sepBefore) continue;
            REAL x = (REAL)(ButtonX(i) - TB_SEP / 2) + 0.5f;
            g.DrawLine(&sep, x, (REAL)TB_PAD + 8.0f, x, (REAL)(TB_PAD + TB_BTN - 8));
        }
    }

    for (int i = 0; i < TB_COUNT; ++i) {
        const TbBtnDef& b = kBtns[i];
        int bx = ButtonX(i);
        bool active  = (b.kind == TBK_TOOL && g_tool == b.tool);
        bool enabled = true;
        if (b.kind == TBK_ACT) {
            if (b.action == TBA_UNDO)      enabled = !g_shapes.empty();
            else if (b.action == TBA_REDO) enabled = !g_redo.empty();
        }

        if (active || g_hoverBtn == i) {
            Gdiplus::Graphics g(hdc);
            GdiPlusBegin(g);
            Gdiplus::RectF r((REAL)bx + 2, (REAL)TB_PAD + 2,
                             (REAL)TB_BTN - 4, (REAL)TB_BTN - 4);
            Gdiplus::GraphicsPath p;
            RoundPath(p, r, 6.0f);
            Gdiplus::SolidBrush pb(active ? ToC(Th().pillSel) : ToC(Th().pillHover));
            g.FillPath(&pb, &p);
        }

        DrawIcon(hdc, b.icon, bx + TB_BTN / 2, TB_PAD + TB_BTN / 2,
                 enabled ? Th().iconFg : Th().iconDim);
    }
}
// ---------------- 悬浮提示 ----------------
static const wchar_t* kTipClass = L"SSTipWnd";
static HWND g_tipWnd = nullptr;
static wchar_t g_tipText[128] = L"";

static int g_tipBtn = -1;          // 气泡当前指向的按钮

// 提示气泡：浅底 + 深字 + 细边框，深色/浅色工具栏上都看得清
static void PaintTip(HWND hwnd, HDC hdc)
{
    RECT rc;
    GetClientRect(hwnd, &rc);

    HBRUSH bg  = CreateSolidBrush(Th().tipBg);
    HPEN   pen = CreatePen(PS_SOLID, 1, Th().tipBorder);
    HGDIOBJ op = SelectObject(hdc, pen);
    HGDIOBJ ob = SelectObject(hdc, bg);
    RoundRect(hdc, 0, 0, rc.right, rc.bottom, 5, 5);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(bg);
    DeleteObject(pen);

    if (!g_tipText[0]) return;

    HFONT f = g_fontTip ? g_fontTip : (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    HGDIOBJ of = SelectObject(hdc, f);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, Th().tipFg);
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
    if (msg == WM_CREATE || msg == WM_SIZE) {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        if (rc.right > 2 && rc.bottom > 2) {
            HRGN rgn = CreateRoundRectRgn(0, 0, rc.right + 1, rc.bottom + 1, 5, 5);
            if (rgn) SetWindowRgn(hwnd, rgn, TRUE);
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void HideTip()
{
    g_tipText[0] = 0;
    g_tipBtn = -1;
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
    g_tipBtn = btn;
    ShowTipAt(kBtns[btn].tip, r, false);
}

static void ToolbarAction(int i)
{
    if (i < 0 || i >= TB_COUNT) return;
    const TbBtnDef& b = kBtns[i];

    if (b.kind == TBK_TOOL) {
        SetTool(b.tool);
        if (g_activeOverlay && IsWindow(g_activeOverlay)) SetFocus(g_activeOverlay);
        return;
    }

    switch (b.action) {
    case TBA_UNDO:
        UndoShape();
        RefreshOverlays();
        break;
    case TBA_REDO:
        RedoShape();
        RefreshOverlays();
        break;
    case TBA_COPY: {
        double t0 = NowMs();
        bool ok = CopySelectionToClipboard();
        LogF("clipboard %s in %.1f ms", ok ? "ok" : "FAILED", NowMs() - t0);
        PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"after copy");
        break;
    }
    case TBA_SAVE: {
        bool ok = SaveWithDialog(g_activeOverlay);
        LogF("save %s", ok ? "ok" : "cancel/fail");
        if (ok) PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"after save");
        break;
    }
    case TBA_PIN: {
        bool ok = PinSelection();
        LogF("pin %s", ok ? "ok" : "FAILED");
        if (ok) PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"after pin");
        break;
    }
    case TBA_CLOSE:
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
        RECT rc{};
        GetClientRect(hwnd, &rc);
        int w = rc.right - rc.left, h = rc.bottom - rc.top;
        PaintBuffered(hdc, w, h, [&](HDC mem) { PaintToolbar(mem, rc); });
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;

    case WM_SIZE: {
        ApplyRoundRegion(hwnd, 9);      // 工具栏圆角半径 9
        return 0;
    }
    case WM_CREATE:
        ApplyRoundRegion(hwnd, 9);
        return 0;

    case WM_MOUSEMOVE: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        int b = ButtonAt(x, y);
        if (b != g_hoverBtn) {
            int old = g_hoverBtn;
            g_hoverBtn = b;
            InvalidateButton(hwnd, old);      // 只刷离开/进入的两个格子
            InvalidateButton(hwnd, b);
            if (b < 0) {
                KillTimer(hwnd, TIP_TIMER);
                HideTip();
            } else if (g_tipBtn >= 0) {
                ShowTip(b);                   // 气泡已经在：换文案换位置，不隐藏重开
            } else {
                KillTimer(hwnd, TIP_TIMER);
                SetTimer(hwnd, TIP_TIMER, kTipDelay, nullptr);   // 悬停 0.16s 就出提示
            }
        }
        if (!g_tracking) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            g_tracking = true;
        }
        return 0;
    }
    case WM_MOUSELEAVE: {
        g_tracking = false;
        int oldHover = g_hoverBtn;
        g_hoverBtn = -1;
        InvalidateButton(hwnd, oldHover);
        KillTimer(hwnd, TIP_TIMER);
        HideTip();
        return 0;
    }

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
    if (g_sizeTyping && t != T_TEXT) g_sizeTyping = false;   // 换到别的工具就退出字号输入
    g_tool = t;
    if (g_toolbar) InvalidateRect(g_toolbar, nullptr, FALSE);
    if (g_colorbar && IsWindow(g_colorbar)) InvalidateRect(g_colorbar, nullptr, FALSE);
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
    if (!g_hasSel) {
        HideToolbar();
        return;
    }

    // 从零拉新选区时不追光标：工具栏在松手后才出来，拖的时候不抢画面
    if (g_dragMode == 1 && !(g_toolbar && IsWindowVisible(g_toolbar))) return;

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

    // 工具栏常显：拖动选区 / 缩放 / 整体移动时跟着选区走（不再原地不动），
    // 位置没变就不重设窗口、不重绘，避免多余的重画
    RECT cur{};
    bool shown = IsWindowVisible(g_toolbar) != FALSE && GetWindowRect(g_toolbar, &cur) != FALSE;
    bool moved = !shown || cur.left != x || cur.top != y ||
                 cur.right - cur.left != w || cur.bottom - cur.top != h;
    if (moved) {
        SetWindowPos(g_toolbar, HWND_TOP, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        InvalidateRect(g_toolbar, nullptr, FALSE);
    }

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
            HidePicker();
        } else {
            int cw = CbarWidth(), ch = CbarHeight();
            int cx = x;
            int cy = y + h + 3;
            if (cy + ch > mr.bottom) cy = y - 3 - ch;
            if (cy < mr.top) cy = std::min<LONG>(mr.bottom - ch, y + h + 3);
            if (cx + cw > mr.right) cx = mr.right - cw - 8;
            if (cx < mr.left) cx = mr.left + 8;

            RECT cc{};
            bool cshown = IsWindowVisible(g_colorbar) != FALSE && GetWindowRect(g_colorbar, &cc) != FALSE;
            bool cmoved = !cshown || cc.left != cx || cc.top != cy ||
                          cc.right - cc.left != cw || cc.bottom - cc.top != ch;
            if (cmoved) {
                SetWindowPos(g_colorbar, HWND_TOP, cx, cy, cw, ch, SWP_NOACTIVATE | SWP_SHOWWINDOW);
                InvalidateRect(g_colorbar, nullptr, FALSE);
            }

            // 字号数字是自绘的，这里不用再摆原生输入框；换工具时顺手退出输入态
            if (g_sizeTyping && g_tool != T_TEXT) g_sizeTyping = false;
        }
    }
}
void OpenOverlay()
{
    if (g_overlayOpen) return;

    EnsureClasses();
    QueryPerformanceCounter(&g_tHotkey);

    // UIA 工作线程按需拉起：CoCreate + 首次跨进程调用约 100ms，
    // 放在抓屏之前，和抓屏并行，用户感觉不到
    UiaStart();

    if (!CaptureAllMonitors()) return;
    g_capMs = MsSince(g_tHotkey);

    BuildDimCache();          // 压暗副本只算一次，之后整屏贴图

    g_shapes.clear();
    g_redo.clear();
    g_pendingActive = false;
    ResetShapeMemo();           // 冻结画面换了，马赛克缓存必须作废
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

    g_cands.clear();
    g_level = 0;
    g_hoverRoot = nullptr;

    for (auto h : g_overlays) ShowWindow(h, SW_SHOWNOACTIVATE);
    if (active) SetTimer(active, HOVER_TIMER, 40, nullptr);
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
        if (IsWindow(h)) {
            KillTimer(h, HOVER_TIMER);
            ShowWindow(h, SW_HIDE);   // 复用：只隐藏
        }
    }

    UiaStop();
    g_cands.clear();
    g_level = 0;
    g_hoverRoot = nullptr;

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
    LogShapeMemoStats();

    FreeMonitors();
    // 抓屏与 UIA 释放后把常驻页交回系统：托盘程序不该留一笔“高水位”工作集
    SetProcessWorkingSetSizeEx(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1, 0);
    LogF("close (%s)", why);
    LogMem("after close");
}

