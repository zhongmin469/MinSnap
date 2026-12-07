// 界面基础：主题配色、GDI+ 小工具、字体与时间
#include "ui_internal.h"

bool g_lightTheme = false;

const wchar_t* kOverlayClass = L"SSOverlayWnd";
const wchar_t* kToolbarClass = L"SSToolbarWnd";
const wchar_t* kColorbarClass = L"SSCbarWnd";

HFONT g_fontLabel = nullptr;
HFONT g_fontIcon = nullptr;
HFONT g_fontTip = nullptr;

static UiTheme MakeDarkTheme()
{
    UiTheme t = {};
    t.barBg = RGB(35, 37, 41);
    t.barBorder = RGB(66, 69, 76);
    t.iconFg = RGB(238, 238, 240);
    t.iconDim = RGB(104, 108, 116);
    t.pillSel = RGB(47, 111, 237);
    t.pillHover = RGB(56, 59, 66);
    t.panelBg = RGB(35, 37, 41);
    t.panelBorder= RGB(66, 69, 76);
    t.divider = RGB(66, 69, 76);
    t.fieldBg = RGB(33, 35, 39);
    t.fieldBorder= RGB(70, 72, 78);
    t.hoverBg = RGB(58, 61, 68);
    t.text = RGB(238, 238, 240);
    t.textDim = RGB(140, 144, 152);
    t.tri = RGB(206, 209, 216);
    t.streak = RGB(240, 240, 240);
    t.labelBg = RGB(35, 37, 41);
    t.labelBorder= RGB(72, 75, 82);
    t.labelFg = RGB(250, 250, 252);
    t.tipBg = RGB(253, 253, 250);
    t.tipBorder = RGB(178, 178, 180);
    t.tipFg = RGB(28, 28, 30);
    return t;
}

static UiTheme MakeLightTheme()
{
    UiTheme t = {};
    t.barBg = RGB(252, 252, 253);
    t.barBorder = RGB(203, 206, 212);
    t.iconFg = RGB(56, 60, 68);
    t.iconDim = RGB(166, 170, 179);
    t.pillSel = RGB(47, 111, 237);
    t.pillHover = RGB(232, 234, 240);
    t.panelBg = RGB(252, 252, 253);
    t.panelBorder= RGB(203, 206, 212);
    t.divider = RGB(214, 216, 221);
    t.fieldBg = RGB(244, 245, 248);
    t.fieldBorder= RGB(205, 207, 213);
    t.hoverBg = RGB(233, 235, 240);
    t.text = RGB(56, 60, 68);
    t.textDim = RGB(126, 131, 140);
    t.tri = RGB(118, 122, 130);
    t.streak = RGB(94, 98, 106);
    t.labelBg = RGB(250, 250, 252);
    t.labelBorder= RGB(178, 181, 188);
    t.labelFg = RGB(38, 42, 50);
    t.tipBg = RGB(253, 253, 250);
    t.tipBorder = RGB(178, 178, 180);
    t.tipFg = RGB(28, 28, 30);
    return t;
}

const UiTheme& Th()
{
    static const UiTheme dark = MakeDarkTheme();
    static const UiTheme light = MakeLightTheme();
    return g_lightTheme ? light : dark;
}

Gdiplus::Color ToC(COLORREF c)
{
    return Gdiplus::Color(255, GetRValue(c), GetGValue(c), GetBValue(c));
}

void RoundPath(Gdiplus::GraphicsPath& p, Gdiplus::RectF rc, float r)
{
    float d = r * 2;
    p.AddArc(rc.X, rc.Y, d, d, 180, 90);
    p.AddArc(rc.X + rc.Width - d, rc.Y, d, d, 270, 90);
    p.AddArc(rc.X + rc.Width - d, rc.Y + rc.Height - d, d, d, 0, 90);
    p.AddArc(rc.X, rc.Y + rc.Height - d, d, d, 90, 90);
    p.CloseFigure();
}

void GdiPlusBegin(Gdiplus::Graphics& g)
{
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    g.SetCompositingQuality(Gdiplus::CompositingQualityHighQuality);
}

// 圆角窗口只画路径内部，四个角的像素没人碰，浅色主题下会露黑角。
// 给窗口也设一个同样半径的 region，角上直接透出桌面。
void ApplyRoundRegion(HWND hwnd, int radius)
{
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return;
    if (rc.right <= 2 || rc.bottom <= 2) return;
    HRGN rgn = CreateRoundRectRgn(0, 0, rc.right + 1, rc.bottom + 1, radius * 2, radius * 2);
    if (!rgn) return;
    SetWindowRgn(hwnd, rgn, TRUE);  // 成功后 region 归系统管
}

void CreateUiFonts()
{
    if (g_fontLabel) return;
    g_fontLabel = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    g_fontTip = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    g_fontIcon = CreateFontW(-19, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
}

RECT NormalizeRect(POINT a, POINT b)
{
    RECT r{};
    r.left = a.x < b.x ? a.x : b.x;
    r.top = a.y < b.y ? a.y : b.y;
    r.right = a.x > b.x ? a.x : b.x;
    r.bottom = a.y > b.y ? a.y : b.y;
    return r;
}

RECT ClampRect(RECT r)
{
    r.left = std::max(r.left, g_vrect.left);
    r.top = std::max(r.top, g_vrect.top);
    r.right = std::min(r.right, g_vrect.right);
    r.bottom = std::min(r.bottom, g_vrect.bottom);
    return r;
}

POINT ClampPoint(POINT p)
{
    p.x = std::max(g_vrect.left, std::min(p.x, g_vrect.right - 1));
    p.y = std::max(g_vrect.top, std::min(p.y, g_vrect.bottom - 1));
    return p;
}

static LARGE_INTEGER PerfFreq()
{
    static LARGE_INTEGER f = {};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    return f;
}

double NowMs()
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart * 1000.0 / (double)PerfFreq().QuadPart;
}

double MsSince(LARGE_INTEGER t0)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (t.QuadPart - t0.QuadPart) * 1000.0 / (double)PerfFreq().QuadPart;
}
