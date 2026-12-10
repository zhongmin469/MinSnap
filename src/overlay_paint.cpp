// 覆盖层绘制：压暗底、选区框、放大镜、脏矩形刷新
#include "ui_internal.h"
#include <algorithm>
#include <cmath>

using std::min;
using std::max;
using Gdiplus::REAL;
// 旧实现每帧对整屏做 4 次 GdiAlphaBlend（1×1 拉伸），鼠标移动即整屏重算，表现为闪烁。
// 改成抓屏后一次性生成压暗副本，绘制时整屏只贴一次，再按选区把原图贴回去。
static const int kDimKeep = 143;  // 112/255 的黑：保留 56% 亮度

void BuildDimCache()
{
    // 1×1 黑画刷与 DC 是常量，session 内只建一次
    static HDC blackDC = nullptr;
    static HBITMAP oneBlack = nullptr;
    if (!blackDC) {
        blackDC = CreateCompatibleDC(nullptr);
        oneBlack = CreateBitmap(1, 1, 1, 32, nullptr);  // 全 0 = 黑
        SelectObject(blackDC, oneBlack);
    }
    BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255 - kDimKeep, 0 };

    for (auto& m : g_mons) {
        if (!m.dc) continue;
        // DIB 复用（显示器布局不变时只重画内容），避免每次热键都重新分配 8 MB
        if (!m.dimBmp) {
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = m.w;
            bi.bmiHeader.biHeight = -m.h;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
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

        BitBlt(m.dimDc, 0, 0, m.w, m.h, m.dc, 0, 0, SRCCOPY);  // 用 GDI 的加速混合铺一层 112/255 的黑，比逐像素循环快得多
        GdiAlphaBlend(m.dimDc, 0, 0, m.w, m.h, blackDC, 0, 0, 1, 1, bf);  // 贴到窗口时 alpha 不参与拼接（GDI BitBlt），不必再整形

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

// 选区四角/四边的小方块（拖拽把手）。选区本身不描边：亮暗对比已经分得清边界，
// 再加一条 1px 白线就像给图套了个框，和"纸片"的观感冲突
static void DrawHandles(HDC hdc, RECT r)
{
    const int h = 4;
    int cx[8] = { r.left, (r.left + r.right) / 2, r.right, r.right,
                  r.right, (r.left + r.right) / 2, r.left, r.left };
    int cy[8] = { r.top, r.top, r.top, (r.top + r.bottom) / 2,
                  r.bottom, r.bottom, r.bottom, (r.top + r.bottom) / 2 };
    HGDIOBJ ob = SelectObject(hdc, GetStockObject(WHITE_BRUSH));
    HGDIOBJ op = SelectObject(hdc, GetStockObject(NULL_PEN));
    for (int i = 0; i < 8; ++i)
        Rectangle(hdc, cx[i] - h, cy[i] - h, cx[i] + h + 1, cy[i] + h + 1);
    SelectObject(hdc, op);
    SelectObject(hdc, ob);
}

static void DrawFrame(HDC hdc, RECT r, bool handles)
{
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
    HGDIOBJ oldPen = SelectObject(hdc, pen);
    HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    Rectangle(hdc, r.left, r.top, r.right, r.bottom);
    SelectObject(hdc, oldBrush);

    if (handles) DrawHandles(hdc, r);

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

// 16×16 源像素、每像素 5px → 80px 见方；带像素网格并高亮光标所在那一个像素
static const int MAG_CELL = 5;
static const int MAG_SRC = 16;
static const int MAG_BOX = MAG_CELL * MAG_SRC;
static const int MAG_GAP = 18;

struct MagInfo {
    bool shown = false;
    RECT box{};
    RECT label{};
    RECT all{};  // box + label 的并集（虚拟坐标），用于局部刷新
};

static void MagText(POINT cursor, wchar_t* txt, int cch)
{
    bool ok = false;
    COLORREF c = SamplePixel(cursor, &ok);
    if (ok) swprintf_s(txt, cch, L"#%02X%02X%02X   %d, %d", GetRValue(c), GetGValue(c), GetBValue(c), cursor.x, cursor.y);
    else swprintf_s(txt, cch, L"%d, %d", cursor.x, cursor.y);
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
    g.box = RECT{ bx, by, bx + MAG_BOX, by + MAG_BOX };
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
    int sy = (int)std::max<LONG>(0, std::min<LONG>(lp.y - MAG_SRC / 2, m.h - MAG_SRC));  // 邻居像素块状放大，保持原始锐利度
    SetStretchBltMode(hdc, COLORONCOLOR);
    StretchBlt(hdc, bx, by, MAG_BOX, MAG_BOX, m.dc, sx, sy, MAG_SRC, MAG_SRC, SRCCOPY);
    // 像素网格：半透明黑细线。以前用不透明深灰画，浅色底上一整片就是"黑白棋盘格"，
    // 看着像没画出内容；半透明之后白底上只是一层很淡的格线，深色底上也不刺眼。
    {
        Gdiplus::Graphics g(hdc);
        GdiPlusBegin(g);
        Gdiplus::Pen pen(Gdiplus::Color(34, 0, 0, 0), 1.0f);
        for (int i = 1; i < MAG_SRC; ++i) {
            REAL x = (REAL)(bx + i * MAG_CELL) + 0.5f;
            g.DrawLine(&pen, x, (REAL)by, x, (REAL)(by + MAG_BOX));
            REAL y = (REAL)(by + i * MAG_CELL) + 0.5f;
            g.DrawLine(&pen, (REAL)bx, y, (REAL)(bx + MAG_BOX), y);
        }
    }
    // 光标所在那一个像素：白底 + 红框，一眼能看出是哪一格
    int cx0 = bx + (MAG_SRC / 2) * MAG_CELL;
    int cy0 = by + (MAG_SRC / 2) * MAG_CELL;
    HPEN white = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
    HGDIOBJ op = SelectObject(hdc, white);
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
    DeleteObject(red);  // 外框
    // 外框：半透明黑描边，深底浅底都看得见（纯白 1px 线在白底上等于没画）
    {
        Gdiplus::Graphics g(hdc);
        GdiPlusBegin(g);
        Gdiplus::RectF rr((REAL)bx + 0.5f, (REAL)by + 0.5f, (REAL)MAG_BOX - 1.0f, (REAL)MAG_BOX - 1.0f);
        Gdiplus::Pen pen(Gdiplus::Color(90, 0, 0, 0), 1.0f);
        g.DrawRectangle(&pen, rr);
    }

    wchar_t txt[64];
    MagText(cursor, txt, 64);
    DrawLabelBox(hdc, mi.label.left, mi.label.top, txt, g_fontLabel);
}

static bool ShouldShowMag()
{
    if (g_magSuppress) return false;
    if (g_edit) return false;  // 正在输入文字时不挡视线
    // 正在吸附窗口/控件时，80px 的放大镜恰好压在“W × H 按钮 名称”标签上，
    // 而且这时用户看的是整块区域，不需要像素级取样，藏起来更干净。
    if (!g_hasSel && g_haveHover) return false;
    if (!g_hasSel) return true;  // 工具激活时也要显示：用户要靠它判断像素位置（缩放/绘制/移动都放行）
    return true;
}

void InvalidateVirt(RECT v)
{
    for (int i = 0; i < (int)g_mons.size() && i < (int)g_overlays.size(); ++i) {
        RECT in;
        if (!IntersectRect(&in, &v, &g_mons[i].rect)) continue;
        // 宽或高为 0 的矩形对 InvalidateRect 同样无效，补到 1 像素保证一定能重绘
        if (in.right <= in.left) in.right = in.left + 1;
        if (in.bottom <= in.top) in.bottom = in.top + 1;
        RECT lc{ in.left - g_mons[i].rect.left, in.top - g_mons[i].rect.top,
                 in.right - g_mons[i].rect.left, in.bottom - g_mons[i].rect.top };
        HWND h = g_overlays[i];
        if (IsWindow(h)) InvalidateRect(h, &lc, FALSE);
    }
}

// 光标移动时只刷新“放大镜旧位置 + 新位置”，不再整屏重绘
void RefreshCursorVisual()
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
    g_magAll = g.all;
    g_magValid = true;
}

// 屏幕坐标的「旧 + 新」并集（带外扩），用于拖动时只刷变化的那几块。
// 不能用 Win32 的 UnionRect：Shift 把箭头/直线约束成完全水平或垂直时，矩形的高或宽为 0，
// 这种「空矩形」会被 UnionRect 判定为无效直接失败，结果脏区退化到未初始化值（实测变成原点处的
// 24x24），拖动时屏幕根本不被重绘 → 表现为箭头断断续续、旧箭头残影。
void InvalidateUnion(const RECT& a, const RECT& b, int margin)
{
    RECT u;
    u.left = a.left < b.left ? a.left : b.left;
    u.top = a.top < b.top ? a.top : b.top;
    u.right = a.right > b.right ? a.right : b.right;
    u.bottom = a.bottom > b.bottom ? a.bottom : b.bottom;
    if (u.right <= u.left) u.right = u.left + 1;
    if (u.bottom <= u.top) u.bottom = u.top + 1;
    InflateRect(&u, margin, margin);
    InvalidateVirt(u);
}

// 平移选区专用：真正变样的只有「移出」和「移入」的那几条窄带。
// 两个框重合的部分前后像素完全一样（底图不动、选区只是平移，也没有描边），
// 按 40px 余量刷并集会白刷整块 760x540 —— 拖起来就有顿挫感。
void InvalidateMoveUnion(const RECT& was, const RECT& now)
{
    RECT u;
    u.left = was.left < now.left ? was.left : now.left;
    u.top = was.top < now.top ? was.top : now.top;
    u.right = was.right > now.right ? was.right : now.right;
    u.bottom = was.bottom > now.bottom ? was.bottom : now.bottom;

    RECT i{};
    if (!IntersectRect(&i, &was, &now) || i.right <= i.left || i.bottom <= i.top) {
        InflateRect(&u, 6, 6);
        InvalidateVirt(u);
        return;
    }

    const int m = 6;   // 控制点外溢 1px、吸附线宽，留 6 足够
    InflateRect(&u, m, m);
    RECT band;
    // 上 / 下
    band = RECT{ u.left, u.top, u.right, i.top + m };
    if (band.bottom > band.top) InvalidateVirt(band);
    band = RECT{ u.left, i.bottom - m, u.right, u.bottom };
    if (band.bottom > band.top) InvalidateVirt(band);
    // 左 / 右
    band = RECT{ u.left, i.top - m, i.left + m, i.bottom + m };
    if (band.right > band.left) InvalidateVirt(band);
    band = RECT{ i.right - m, i.top - m, u.right, i.bottom + m };
    if (band.right > band.left) InvalidateVirt(band);

    // 尺寸标签画在选区左上角外面（top-30），不在上面那几条带里，新旧两处都要刷
    const RECT labWas{ was.left - 6, was.top - 38, was.left + 260, was.top + 8 };
    const RECT labNow{ now.left - 6, now.top - 38, now.left + 260, now.top + 8 };
    InvalidateVirt(labWas);
    InvalidateVirt(labNow);
}

void DrawOverlay(HDC hdc, int idx, const RECT* dirty)
{
    const MonitorGrab& m = g_mons[idx];  // 脏矩形：只在 ps.rcPaint 范围内重铺底色 + 裁掉区外图元。
    // 拖动标注时每帧从「整屏 8 MB 重铺」降到「几个几十像素的小方块」。
    RECT clip{ 0, 0, m.w, m.h };
    if (dirty && !IntersectRect(&clip, &clip, dirty)) return;
    int savedDc = SaveDC(hdc);
    IntersectClipRect(hdc, clip.left, clip.top, clip.right, clip.bottom);
    // 底：压暗副本（一次 BitBlt，取代原来的逐帧多次 AlphaBlend）
    // 关闭覆盖层的收尾阶段（g_closingPaint）直接铺真实桌面：此时覆盖层马上就要隐藏，
    // 屏幕上任何一帧都该是"最终样子"，否则合成器抓到中间帧就是一次亮度闪跳。
    HDC base = (g_closingPaint || !m.dimDc) ? m.dc : m.dimDc;
    BitBlt(hdc, clip.left, clip.top, clip.right - clip.left, clip.bottom - clip.top,
           base, clip.left, clip.top, SRCCOPY);

    POINT cursor{};
    GetCursorPos(&cursor);
    bool cursorHere = (MonitorIndexAt(cursor) == idx);

    if (!g_hasSel) {
        if (g_closingPaint) { RestoreDC(hdc, savedDc); return; }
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
    if (g_gifMode && (GifPhaseId() == 3 || GifPhaseId() == 4) && GifPreviewReady()) {
        // 已录完：选区里直接放 GIF 的当前帧，点击就能播放 / 暂停
        GifPreviewPaint(hdc, lsClipped.left, lsClipped.top,
                        lsClipped.right - lsClipped.left, lsClipped.bottom - lsClipped.top);
    } else {
        BlitLit(hdc, m, lsClipped.left, lsClipped.top,
                lsClipped.right - lsClipped.left, lsClipped.bottom - lsClipped.top);
    }
    // 关闭收尾：选区内容已铺好，框线/标签/控制点/放大镜一律不画，屏幕就是最终画面
    if (g_closingPaint) { RestoreDC(hdc, savedDc); return; }

    // 标注裁剪在选区内（录制模式下标注整体隐藏，但 g_shapes 不销毁，按 G 回来原样恢复）
    int saved = SaveDC(hdc);
    IntersectClipRect(hdc, lsClipped.left, lsClipped.top, lsClipped.right, lsClipped.bottom);
    if (!g_recMode && !g_gifMode) DrawShapes(hdc, POINT{ m.rect.left, m.rect.top });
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

    // GIF 模式下的选区与普通截图完全一致：白框 + 四角控制点，不做红色取景框
    // 例外：录完的预览态不再画那圈 1px 白线（GIF 本身就是一张"贴在屏上的纸"，
    // 靠亮/暗对比就分得清边界，再描一圈反而像贴了个白相框；控制点也一并去掉——
    // 这个阶段选区已经不能改，点一下只是播放/暂停）
    bool gifPreview = g_gifMode && (GifPhaseId() == 3 || GifPhaseId() == 4);
    if (!gifPreview && g_dragMode == 0 && !g_recMode) DrawHandles(hdc, ls);
    if (g_recMode) {
        // 录制 / GIF 模式：框线换成红色，和标注模式一眼区分
        HPEN rp = CreatePen(PS_SOLID, 2, RGB(230, 0, 18));
        HGDIOBJ op = SelectObject(hdc, rp);
        HGDIOBJ ob = SelectObject(hdc, GetStockObject(NULL_BRUSH));
        Rectangle(hdc, ls.left, ls.top, ls.right, ls.bottom);
        SelectObject(hdc, ob);
        SelectObject(hdc, op);
        DeleteObject(rp);

        // 四角短括号，模仿录屏软件的取景框
        HPEN wp = CreatePen(PS_SOLID, 3, RGB(255, 255, 255));
        HGDIOBJ op2 = SelectObject(hdc, wp);
        int k = 18;
        MoveToEx(hdc, ls.left, ls.top + k, nullptr); LineTo(hdc, ls.left, ls.top);
        MoveToEx(hdc, ls.left, ls.top, nullptr); LineTo(hdc, ls.left + k, ls.top);
        MoveToEx(hdc, ls.right - k, ls.top, nullptr); LineTo(hdc, ls.right, ls.top);
        MoveToEx(hdc, ls.right, ls.top, nullptr); LineTo(hdc, ls.right, ls.top + k);
        MoveToEx(hdc, ls.right, ls.bottom - k, nullptr); LineTo(hdc, ls.right, ls.bottom);
        MoveToEx(hdc, ls.right, ls.bottom, nullptr); LineTo(hdc, ls.right - k, ls.bottom);
        MoveToEx(hdc, ls.left + k, ls.bottom, nullptr); LineTo(hdc, ls.left, ls.bottom);
        MoveToEx(hdc, ls.left, ls.bottom, nullptr); LineTo(hdc, ls.left, ls.bottom - k);
        SelectObject(hdc, op2);
        DeleteObject(wp);
    }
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
        if (g_recMode)
            swprintf_s(txt, L"%d × %d · 录制这块区域", g_sel.right - g_sel.left, g_sel.bottom - g_sel.top);
        else
            swprintf_s(txt, L"%d × %d", g_sel.right - g_sel.left, g_sel.bottom - g_sel.top);
        int x = ls.left, y = ls.top - 30;
        if (y < 4) y = ls.top + 6;
        DrawLabelBox(hdc, x, y, txt, g_fontLabel);
    }

    if (cursorHere && !g_recMode && !g_gifMode && ShouldShowMag()) DrawMagnifier(hdc, idx, cursor, MagnifierGeom(idx, cursor));
    RestoreDC(hdc, savedDc);
}

