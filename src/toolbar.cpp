// 工具栏：按钮表、图标绘制、悬停提示
#include "ui_internal.h"

#include <windowsx.h>
#include <cmath>

using Gdiplus::REAL;

static const int TB_BTN = 28;
static const int TB_PAD = 6;
static const int TB_SEP = 15;  // 分组间距，中间画一条 1px 短竖线
static const int TB_H = 36;
static const int TB_COUNT = 16;

enum { TBK_TOOL = 0, TBK_ACT };
enum { TBA_UNDO = 0, TBA_REDO, TBA_COPY, TBA_SAVE, TBA_PIN, TBA_GIF, TBA_CLOSE };
// TBA_REC 保留给旧的视频录制流程，工具条上不再出现（GIF 与录屏已解耦）

struct TbBtnDef {
    int kind;  // TBK_TOOL / TBK_ACT
    ToolType tool;  // kind == TBK_TOOL 时有效
    int action;  // kind == TBK_ACT 时有效
    int icon;  // DrawIcon 图标下标
    const wchar_t* tip;
    bool sepBefore;  // 前面留一段分组空隙
};

// 顺序、分组、图标、提示都在这张表里：
// 0 移动选区 | 1-8 工具 | 9-10 撤销重做 | 11-13 另存为、贴图、录制 | 14-15 关闭、复制
static const TbBtnDef kBtns[TB_COUNT] = {
    { TBK_TOOL, T_MOVE, 0, 7, L"移动选区（连同标注一起拖动）  <V>", false },
    { TBK_TOOL, T_RECT, 0, 0, L"矩形  <R>", true },
    { TBK_TOOL, T_ELLIPSE, 0, 1, L"椭圆  <O>", false },
    { TBK_TOOL, T_ARROW, 0, 2, L"箭头  <A>", false },
    { TBK_TOOL, T_LINE, 0, 3, L"直线  <L>", false },
    { TBK_TOOL, T_PEN, 0, 4, L"画笔  <P>", false },
    { TBK_TOOL, T_TEXT, 0, 5, L"文字，拖动拉出文本框  <T>", false },
    { TBK_TOOL, T_MOSAIC, 0, 6, L"马赛克  <M>", false },
    { TBK_TOOL, T_STEP, 0, 15, L"步骤序号，单击落点  <N>", false },
    { TBK_ACT, T_NONE, TBA_UNDO, 8, L"撤销  <Ctrl+Z>", true },
    { TBK_ACT, T_NONE, TBA_REDO, 9, L"重做  <Ctrl+Y>", false },
    { TBK_ACT, T_NONE, TBA_SAVE, 11, L"另存为…  <Ctrl+S>", true },
    { TBK_ACT, T_NONE, TBA_PIN, 12, L"贴图到屏幕", false },
    { TBK_ACT, T_NONE, TBA_GIF, 22, L"录制 GIF 动图…  <G>", false },
    { TBK_ACT, T_NONE, TBA_CLOSE, 13, L"关闭  <Esc>", false },
    { TBK_ACT, T_NONE, TBA_COPY, 14, L"复制到剪贴板  <Ctrl+C>", false },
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

int ToolbarWidth()
{
    if (g_recMode) return RecBarWidth();
    return ButtonX(TB_COUNT) + TB_PAD;
}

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

void DrawTbIcon(HDC hdc, int idx, int cx, int cy, COLORREF col)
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
        outer.AddLine(x1 - 3.2f, y0, x1, y0 + 3.2f);  // 切角
        outer.AddLine(x1, y0 + 3.2f, x1, y1 - 1.0f);
        outer.AddLine(x1, y1 - 1.0f, x1 - 1.0f, y1);
        outer.AddLine(x1 - 1.0f, y1, x0 + 2.0f, y1);
        outer.AddLine(x0 + 2.0f, y1, x0, y1 - 2.0f);
        outer.AddLine(x0, y1 - 2.0f, x0, y0 + 2.0f);
        outer.AddLine(x0, y0 + 2.0f, x0 + 2.0f, y0);
        outer.CloseFigure();
        g.DrawPath(&pen, &outer);  // 上方金属滑盖
        g.FillRectangle(&br, (REAL)cx - 2.6f, y0 + 1.2f, 5.2f, 3.2f);  // 下方标签纸
        Gdiplus::Pen thin(c, 1.4f);
        g.DrawRectangle(&thin, (REAL)cx - 3.4f, (REAL)cy + 1.6f, 6.8f, 3.4f);
        break;
    }
    case 12: {  // 贴图：斜 45° 的图钉（钉帽 + 钉肩 + 钉尖），"把这块图钉到屏幕上"
        int st = g.Save();
        g.TranslateTransform((REAL)cx, (REAL)cy - 0.2f);
        g.RotateTransform(45.0f);  // 顺时针 45°：帽在右上、针尖在左下
        Gdiplus::GraphicsPath cap;
        RoundPath(cap, Gdiplus::RectF(-3.1f, -5.4f, 6.2f, 5.2f), 1.2f);
        g.FillPath(&br, &cap);  // 钉帽
        g.FillRectangle(&br, -1.7f, -0.4f, 3.4f, 2.2f); // 钉肩
        Gdiplus::Pen nd(c, 2.0f);  // 钉尖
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
    case 16: {  // 录制：实心红点 + 外圈，工具条上唯一带颜色的按钮
        Gdiplus::SolidBrush red(Gdiplus::Color(255, 230, 0, 18));
        g.FillEllipse(&red, (REAL)cx - 5.0f, (REAL)cy - 5.0f, 10.0f, 10.0f);
        Gdiplus::Pen ring(Gdiplus::Color(255, 230, 0, 18), 1.4f);
        g.DrawEllipse(&ring, (REAL)cx - 7.2f, (REAL)cy - 7.2f, 14.4f, 14.4f);
        break;
    }
    case 17: {  // 实心圆：GIF 操作条的「开始」（录屏语义）
        g.FillEllipse(&br, (REAL)cx - 5.2f, (REAL)cy - 5.2f, 10.4f, 10.4f);
        break;
    }
    case 18: {  // 实心方：业界通用的「停止录制」
        Gdiplus::GraphicsPath p;
        RoundPath(p, Gdiplus::RectF((REAL)cx - 4.6f, (REAL)cy - 4.6f, 9.2f, 9.2f), 1.6f);
        g.FillPath(&br, &p);
        break;
    }
    case 19: {  // 重新录制：环形箭头（↻），顺时针一圈带箭头
        Gdiplus::GraphicsPath p;
        p.AddArc((REAL)cx - 6.2f, (REAL)cy - 6.2f, 12.4f, 12.4f, -40.0f, 290.0f);
        g.DrawPath(&pen, &p);
        // 箭头落在弧的起点（右上），朝切线方向
        Gdiplus::PointF head[3] = {
            Gdiplus::PointF((REAL)cx + 6.2f, (REAL)cy - 2.6f),
            Gdiplus::PointF((REAL)cx + 2.4f, (REAL)cy - 4.2f),
            Gdiplus::PointF((REAL)cx + 5.0f, (REAL)cy - 7.0f)
        };
        g.FillPolygon(&br, head, 3);
        break;
    }
    case 20: {  // 播放：实心三角
        Gdiplus::PointF tri[3] = {
            Gdiplus::PointF((REAL)cx - 3.6f, (REAL)cy - 5.4f),
            Gdiplus::PointF((REAL)cx + 5.6f, (REAL)cy),
            Gdiplus::PointF((REAL)cx - 3.6f, (REAL)cy + 5.4f)
        };
        g.FillPolygon(&br, tri, 3);
        break;
    }
    case 21: {  // 暂停：两条竖条
        Gdiplus::GraphicsPath a, b;
        RoundPath(a, Gdiplus::RectF((REAL)cx - 4.6f, (REAL)cy - 5.2f, 3.2f, 10.4f), 1.0f);
        RoundPath(b, Gdiplus::RectF((REAL)cx + 1.4f, (REAL)cy - 5.2f, 3.2f, 10.4f), 1.0f);
        g.FillPath(&br, &a);
        g.FillPath(&br, &b);
        break;
    }
    case 22: {  // GIF：红色小标签 + 白字 GIF（工具条上认得出的动图标识）
        Gdiplus::GraphicsPath p;
        RoundPath(p, Gdiplus::RectF((REAL)cx - 9.6f, (REAL)cy - 6.2f, 19.2f, 12.4f), 3.0f);
        Gdiplus::SolidBrush red(Gdiplus::Color(255, 230, 0, 18));
        g.FillPath(&red, &p);
        RECT nb{ (LONG)cx - 10, (LONG)cy - 7, (LONG)cx + 10, (LONG)cy + 7 };
        DrawTextInkCentered(hdc, L"GIF", 9, true, nb, RGB(255, 255, 255), L"Segoe UI");
        break;
    }
    default:
        break;
    }
}

static void PaintToolbar(HDC hdc, const RECT& rc)
{
    EnsureGdiPlus();

    if (g_recMode) {  // 录制模式：同一块窗口换成参数条
        RecBarPaint(hdc, rc);
        return;
    }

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
        bool active = (b.kind == TBK_TOOL && !g_gifMode && g_tool == b.tool) ||
                      (g_gifMode && b.kind == TBK_ACT && b.action == TBA_GIF);
        bool enabled = true;
        if (g_gifMode) {
            // GIF 模式：标注类按钮整体让位，只留 × 取消 / √ 完成 / 贴图 / 另存
            int ph = GifPhaseId();
            bool hasGif = (ph == 3 || ph == 4);
            if (b.kind == TBK_TOOL) enabled = false;
            else {
                switch (b.action) {
                case TBA_SAVE:
                case TBA_PIN:   enabled = hasGif; break;
                case TBA_COPY:  enabled = hasGif; break;   // ✓ = 完成（进剪贴板）
                case TBA_CLOSE: enabled = true; break;     // × = 取消 / 退出
                case TBA_GIF:   enabled = true; break;
                default:        enabled = false; break;
                }
            }
        } else if (b.kind == TBK_ACT) {
            if (b.action == TBA_UNDO) enabled = !g_shapes.empty();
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

        DrawTbIcon(hdc, b.icon, bx + TB_BTN / 2, TB_PAD + TB_BTN / 2,
                 enabled ? Th().iconFg : Th().iconDim);
    }
}
static const wchar_t* kTipClass = L"SSTipWnd";
static HWND g_tipWnd = nullptr;
static wchar_t g_tipText[128] = L"";

static int g_tipBtn = -1;  // 气泡当前指向的按钮

// 提示气泡：浅底 + 深字 + 细边框，深色/浅色工具栏上都看得清
static void PaintTip(HWND hwnd, HDC hdc)
{
    RECT rc;
    GetClientRect(hwnd, &rc);

    HBRUSH bg = CreateSolidBrush(Th().tipBg);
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

LRESULT CALLBACK TipProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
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

void HideTip()
{
    g_tipText[0] = 0;
    g_tipBtn = -1;
    if (g_tipWnd && IsWindow(g_tipWnd)) ShowWindow(g_tipWnd, SW_HIDE);
}

void ShowTipAt(const wchar_t* text, RECT anchor, bool below)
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
    // 气泡的 owner 是工具条：一显示就把工具条那一串窗口拽到最前，
    // 取色器/字体列表就被压到工具条下面去了。这里先把弹层码回上面，再把气泡单独提到最顶。
    EnforcePanelZOrder();
    SetWindowPos(g_tipWnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

static void ShowTip(int btn)
{
    if (btn < 0 || btn >= TB_COUNT || !g_toolbar) return;
    RECT tb{};
    GetWindowRect(g_toolbar, &tb);
    RECT r{ tb.left + ButtonX(btn), tb.top + TB_PAD,
            tb.left + ButtonX(btn) + TB_BTN, tb.top + TB_PAD + TB_BTN };
    g_tipBtn = btn;

    const wchar_t* text = kBtns[btn].tip;
    if (g_gifMode && kBtns[btn].kind == TBK_ACT) {
        // GIF 模式下同一批按钮换了含义，提示跟着换
        switch (kBtns[btn].action) {
        case TBA_GIF:   text = L"退出 GIF 模式（Esc）"; break;
        case TBA_CLOSE: text = L"取消，回到截图（Esc）"; break;
        case TBA_COPY:  text = GifPhaseId() >= 3 ? L"完成，GIF 复制到剪贴板（Enter）"
                                                 : L"先录一段才能完成"; break;
        case TBA_PIN:   text = L"贴到屏幕上循环播放"; break;
        case TBA_SAVE:  text = L"另存为 GIF…  <Ctrl+S>"; break;
        default:        text = L"GIF 模式下不可用"; break;
        }
    } else if (g_gifMode && kBtns[btn].kind == TBK_TOOL) {
        text = L"GIF 模式下不可用";
    }
    ShowTipAt(text, r, false);
}

static void ToolbarAction(int i)
{
    if (i < 0 || i >= TB_COUNT) return;
    const TbBtnDef& b = kBtns[i];

    // GIF 模式：× √ 贴图 另存 复用工具条自己的按钮，其余按钮不响应
    if (g_gifMode) {
        if (b.kind == TBK_ACT) {
            switch (b.action) {
            case TBA_SAVE: GifSaveAs(); break;
            case TBA_PIN:  GifPin(); break;
            case TBA_COPY: GifFinish(); break;
            case TBA_CLOSE: GifCancel(); break;
            case TBA_GIF:  GifLeaveMode(); break;
            default: break;
            }
        }
        if (g_toolbar) InvalidateRect(g_toolbar, nullptr, FALSE);
        if (g_activeOverlay && IsWindow(g_activeOverlay)) SetFocus(g_activeOverlay);
        return;
    }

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
        bool ok = SaveInteractive(g_activeOverlay);
        LogF("save %s", ok ? "ok" : "cancel/fail");
        if (ok) PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"after save");
        break;
    }
    case TBA_PIN: {
        // 先把工具条连同色板/取色器一起收掉再出贴图：贴图取的是冻结底图，不受影响，
        // 但这样"色板在贴图后还挂着"就不可能发生了
        HideToolbar();
        bool ok = PinSelection();
        LogF("pin %s", ok ? "ok" : "FAILED");
        if (ok) PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"after pin");
        break;
    }
    case TBA_GIF:
        GifEnterMode();
        return;
    case TBA_CLOSE:
        PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"close button");
        break;
    default:
        break;
    }
    if (g_toolbar) InvalidateRect(g_toolbar, nullptr, FALSE);
    if (g_activeOverlay && IsWindow(g_activeOverlay)) SetFocus(g_activeOverlay);
}
LRESULT CALLBACK ToolbarProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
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
        ApplyRoundRegion(hwnd, 9);  // 工具栏圆角半径 9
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
            InvalidateButton(hwnd, old);  // 只刷离开/进入的两个格子
            InvalidateButton(hwnd, b);
            if (b < 0) {
                KillTimer(hwnd, TIP_TIMER);
                HideTip();
            } else if (g_tipBtn >= 0) {
                ShowTip(b);  // 气泡已经在：换文案换位置，不隐藏重开
            } else {
                KillTimer(hwnd, TIP_TIMER);
                SetTimer(hwnd, TIP_TIMER, kTipDelay, nullptr);  // 悬停 0.16s 就出提示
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
        if (g_edit) CommitText();  // 换工具 / 保存 / 复制前先把文字落下去
        if (g_recMode) {
            int a = RecBarHit(x, y);
            if (a > 0) RecBarAction(a);
            if (g_activeOverlay && IsWindow(g_activeOverlay)) SetFocus(g_activeOverlay);
            return 0;
        }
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

int ToolbarHeight()
{
    if (g_recMode) return RecBarHeight();
    return TB_H;
}

void RegisterToolbarClasses(HINSTANCE inst)
{
    WNDCLASSEXW tw{ sizeof(tw) };
    tw.lpfnWndProc = ToolbarProc;
    tw.hInstance = inst;
    tw.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    tw.lpszClassName = kToolbarClass;
    RegisterClassExW(&tw);

    WNDCLASSEXW tp{ sizeof(tp) };
    tp.lpfnWndProc = TipProc;
    tp.hInstance = inst;
    tp.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    tp.lpszClassName = kTipClass;
    RegisterClassExW(&tp);
}
