// 颜色 / 线宽面板、字号输入、字体下拉
#include "ui_internal.h"
#include <windowsx.h>
#include <algorithm>
#include <cstdio>
#include <cmath>

using Gdiplus::REAL;

static const COLORREF kPalette[6] = {
    RGB(255, 82, 82), RGB(255, 196, 0), RGB(64, 196, 120),
    RGB(47, 111, 237), RGB(255, 255, 255), RGB(24, 24, 26)
};
static const int kWidths[5] = { 1, 3, 5, 7, 9 };

static const int CB_SW = 20, CB_GAP = 5, CB_PAD = 7;
static const int CB_H1 = 30, CB_H2 = 64;
static const wchar_t* kFaceLabel[5] = { L"雅黑", L"宋体", L"楷体", L"等宽", L"黑体" };
static const int FONT_W = 110;
static const int SPIN_EDIT = 36, SPIN_BTNW = 16;

bool g_cbarOpen = true;

wchar_t g_sizeBuf[8] = L"";
bool g_sizeTyping = false;
bool g_sizeFresh = false;
bool g_sizeGuard = false;

static RECT g_cbHoverRect{};
static bool g_cbTracking = false;

int CbarHeight() { return (g_tool == T_TEXT || g_tool == T_ARROW) ? CB_H2 : CB_H1; }

static int WidthX(int j)  { return CB_PAD + j * (CB_SW + CB_GAP); }
static int SwatchBase()   { return (g_tool == T_TEXT) ? CB_PAD : WidthX(5) + 8; }
static int SwatchX(int i) { return SwatchBase() + i * (CB_SW + CB_GAP); }
static int BgNoneX()      { return SwatchX(6) + CB_SW + 14; }
static int BgColorX()     { return BgNoneX() + CB_SW + CB_GAP; }
static int FontX()        { return CB_PAD; }
static int SpinX()        { return CB_PAD + FONT_W + 8; }
static int ArrowStyleX(int i) { return CB_PAD + i * (CB_SW + CB_GAP); }
static const int ARROW_STYLES = 4;

int CbarWidth()
{
    if (g_tool == T_MOSAIC) return SwatchX(2) + CB_SW + CB_PAD;
    if (g_tool == T_STEP) return WidthX(5) + CB_SW + CB_PAD;  // 只出 5 档尺寸，不出颜色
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
        // 先填充整块：region 设置失败时四角仍为面板色，不出现黑角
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
        else DrawCell(hdc, rb, g_textBg, true);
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
            else { p[0] = Gdiplus::PointF((REAL)cx - 3.6f, (REAL)cy - 1.8f);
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
        else swprintf_s(numBuf, L"%d", g_fontH);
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

void ApplyFontSize()
{
    if (g_edit) {
        g_editFont = g_fontH;
        SendMessageW(g_edit, WM_SETFONT, (WPARAM)TextFont(g_fontH, g_fontFace), TRUE);
        InvalidateRect(g_edit, nullptr, TRUE);
        SetFocus(g_edit);
    }
    if (g_colorbar) InvalidateRect(g_colorbar, nullptr, FALSE);
}

// 输入态修改数字：合法值立即应用到当前文字（等同 EN_CHANGE）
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
bool SizeTypingKey(wchar_t ch)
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

static const wchar_t* kFontClass = L"SSFontWnd";
static HWND g_fontWnd = nullptr;
static int g_fontHover = -1;
static bool g_fontTracking = false;
static const int FL_ROW = 28, FL_W = 132;

bool FontListVisible() { return g_fontWnd && IsWindowVisible(g_fontWnd); }
HWND FontListHwnd() { return g_fontWnd; }

void HideFontList()
{
    g_fontHover = -1;
    if (g_fontWnd && IsWindow(g_fontWnd)) ShowWindow(g_fontWnd, SW_HIDE);
}

LRESULT CALLBACK FontProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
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

void ShowFontList()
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
        y = cb.top + CB_H1 + 2 - h - 2;  // 放不下就翻到按钮上方
    SetWindowPos(g_fontWnd, HWND_TOPMOST, x, y, FL_W, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(g_fontWnd, nullptr, FALSE);
    EnforcePanelZOrder();  // 字体列表也要压在工具条/色板上面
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
                    if (g_mosaicStyle == 0) swprintf_s(txt, cap, L"马赛克格 %dpx", 4 + kWidths[j]);
                    else if (g_mosaicStyle == 1) swprintf_s(txt, cap, L"模糊半径 %dpx", 3 * kWidths[j] + 3);
                    else swprintf_s(txt, cap, L"毛玻璃强度 %d 档", j + 1);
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

LRESULT CALLBACK ColorbarProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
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
        ApplyRoundRegion(hwnd, 8);  // 颜色面板圆角半径 8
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
            if (wp >= 32) return 0;  // 其它字符一律吞掉，别响系统提示音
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
        HideTip();  // 点到别处就退出字号输入态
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
                if (PickerVisible() && g_pickTarget == 0) HidePicker();  // 再点只收取色器，面板保留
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
                if (PickerVisible() && g_pickTarget == 1) HidePicker();  // 再点只收取色器，面板保留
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
                g_sizeFresh = true;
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

void RegisterPanelClasses(HINSTANCE inst)
{
    WNDCLASSEXW cb{ sizeof(cb) };
    cb.lpfnWndProc = ColorbarProc;
    cb.hInstance = inst;
    cb.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cb.lpszClassName = kColorbarClass;
    RegisterClassExW(&cb);

    WNDCLASSEXW fl{ sizeof(fl) };
    fl.lpfnWndProc = FontProc;
    fl.hInstance = inst;
    fl.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    fl.lpszClassName = kFontClass;
    RegisterClassExW(&fl);
}
