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
static HFONT g_fontText  = nullptr;
static HFONT g_fontIcon  = nullptr;

static HDC     g_dimDC  = nullptr;
static HBITMAP g_dimBmp = nullptr;

static int   g_dragMode = 0;          // 0 none 1 新建 2 移动 3 缩放 4 绘制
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
static POINT   g_textAnchor{};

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
static void EnsureDim()
{
    if (g_dimBmp) return;
    g_dimDC = CreateCompatibleDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = 1;
    bi.bmiHeader.biHeight      = -1;
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    g_dimBmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bits) ((DWORD*)bits)[0] = 0;
    if (g_dimBmp) SelectObject(g_dimDC, g_dimBmp);
}

static void DimRect(HDC hdc, RECT r)
{
    if (r.right <= r.left || r.bottom <= r.top) return;
    BLENDFUNCTION bf{ AC_SRC_OVER, 0, 112, 0 };
    GdiAlphaBlend(hdc, r.left, r.top, r.right - r.left, r.bottom - r.top, g_dimDC, 0, 0, 1, 1, bf);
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
static void DrawMagnifier(HDC hdc, int idx, POINT cursor)
{
    const MonitorGrab& m = g_mons[idx];
    const int BOX = 120;
    const int SRC = 15;
    const int zoom = 3;

    POINT lp{ cursor.x - m.rect.left, cursor.y - m.rect.top };
    int bx = lp.x + 24;
    int by = lp.y - BOX - 24;
    if (by < 8) by = lp.y + 24;
    if (bx + BOX > m.w - 8) bx = lp.x - BOX - 24;
    if (bx < 8) bx = 8;

    int sx = (int)std::max<LONG>(0, std::min<LONG>(lp.x - SRC / 2, m.w - SRC));
    int sy = (int)std::max<LONG>(0, std::min<LONG>(lp.y - SRC / 2, m.h - SRC));

    SetStretchBltMode(hdc, COLORONCOLOR);
    StretchBlt(hdc, bx, by, BOX, BOX, m.dc, sx, sy, SRC, SRC, SRCCOPY);

    HPEN pen = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
    HGDIOBJ oldPen = SelectObject(hdc, pen);
    HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    Rectangle(hdc, bx, by, bx + BOX, by + BOX);
    SelectObject(hdc, oldBrush);
    SelectObject(hdc, oldPen);
    DeleteObject(pen);

    // 中心十字
    HPEN cross = CreatePen(PS_SOLID, 1, RGB(255, 120, 120));
    SelectObject(hdc, cross);
    MoveToEx(hdc, bx + BOX / 2 - 5, by + BOX / 2, nullptr);
    LineTo(hdc, bx + BOX / 2 + 5, by + BOX / 2);
    MoveToEx(hdc, bx + BOX / 2, by + BOX / 2 - 5, nullptr);
    LineTo(hdc, bx + BOX / 2, by + BOX / 2 + 5);
    SelectObject(hdc, oldPen);
    DeleteObject(cross);

    bool ok = false;
    COLORREF c = SamplePixel(cursor, &ok);
    wchar_t txt[64];
    if (ok) swprintf_s(txt, L"#%02X%02X%02X   %d,%d", GetRValue(c), GetGValue(c), GetBValue(c), cursor.x, cursor.y);
    else    swprintf_s(txt, L"%d,%d", cursor.x, cursor.y);

    int lw = 0;
    if (g_fontLabel) {
        HGDIOBJ of = SelectObject(hdc, g_fontLabel);
        SIZE sz{};
        GetTextExtentPoint32W(hdc, txt, (int)wcslen(txt), &sz);
        lw = sz.cx + 14;
        SelectObject(hdc, of);
    }
    DrawLabelBox(hdc, bx + BOX - (lw > BOX ? BOX : lw), by + BOX + 6, txt, g_fontLabel);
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
    if (have) r = ClampRect(r);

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
static const int kWidths[3] = { 2, 4, 6 };

static const int CB_SW = 22, CB_GAP = 6, CB_PAD = 8, CB_H = 34;

static int CbarWidth()
{
    return CB_PAD * 2 + (6 * (CB_SW + CB_GAP) - CB_GAP) + 10 + (3 * (CB_SW + CB_GAP) - CB_GAP);
}

static int SwatchX(int i) { return CB_PAD + i * (CB_SW + CB_GAP); }
static int WidthX(int j)  { return CB_PAD + (6 * (CB_SW + CB_GAP) - CB_GAP) + 10 + j * (CB_SW + CB_GAP); }

static void PaintColorbar(HWND hwnd, HDC hdc)
{
    RECT rc;
    GetClientRect(hwnd, &rc);

    HBRUSH bg = CreateSolidBrush(RGB(43, 45, 49));
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(64, 66, 72));
    HGDIOBJ op = SelectObject(hdc, pen);
    HGDIOBJ ob = SelectObject(hdc, bg);
    RoundRect(hdc, 0, 0, rc.right, rc.bottom, 10, 10);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(bg);
    DeleteObject(pen);

    int cy = CB_H / 2;
    for (int i = 0; i < 6; ++i) {
        RECT r{ SwatchX(i), cy - CB_SW / 2, SwatchX(i) + CB_SW, cy + CB_SW / 2 };
        HBRUSH b = CreateSolidBrush(kPalette[i]);
        HPEN p = CreatePen(PS_SOLID, (g_color == kPalette[i]) ? 2 : 1,
                           (g_color == kPalette[i]) ? RGB(255, 255, 255) : RGB(80, 82, 88));
        HGDIOBJ op2 = SelectObject(hdc, p);
        HGDIOBJ ob2 = SelectObject(hdc, b);
        RoundRect(hdc, r.left, r.top, r.right, r.bottom, 4, 4);
        SelectObject(hdc, ob2);
        SelectObject(hdc, op2);
        DeleteObject(b);
        DeleteObject(p);
    }

    for (int j = 0; j < 3; ++j) {
        RECT r{ WidthX(j), 4, WidthX(j) + CB_SW, CB_H - 4 };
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

    case WM_LBUTTONDOWN: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);

        if (y < 2 || y > CB_H - 2) return 0;
        for (int i = 0; i < 6; ++i) {
            if (x >= SwatchX(i) && x < SwatchX(i) + CB_SW) {
                g_color = kPalette[i];
                LogF("color -> %06X", (unsigned)g_color);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }
        for (int j = 0; j < 3; ++j) {
            if (x >= WidthX(j) && x < WidthX(j) + CB_SW) {
                g_width = kWidths[j];
                LogF("width -> %d", g_width);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }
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
// ---------------- 覆盖层绘制 ----------------
static void DrawOverlay(HWND hwnd, HDC hdc, int idx)
{
    const MonitorGrab& m = g_mons[idx];
    BitBlt(hdc, 0, 0, m.w, m.h, m.dc, 0, 0, SRCCOPY);

    EnsureDim();
    POINT cursor{};
    GetCursorPos(&cursor);
    bool cursorHere = (MonitorIndexAt(cursor) == idx);

    RECT full{ 0, 0, m.w, m.h };

    if (!g_hasSel) {
        if (g_haveHover) {
            RECT hs{ g_hoverRect.left - m.rect.left, g_hoverRect.top - m.rect.top,
                     g_hoverRect.right - m.rect.left, g_hoverRect.bottom - m.rect.top };
            RECT hc{ std::max<LONG>(0, hs.left), std::max<LONG>(0, hs.top),
                     std::min<LONG>(m.w, hs.right), std::min<LONG>(m.h, hs.bottom) };

            DimRect(hdc, RECT{ 0, 0, m.w, hc.top });
            DimRect(hdc, RECT{ 0, hc.bottom, m.w, m.h });
            DimRect(hdc, RECT{ 0, hc.top, hc.left, hc.bottom });
            DimRect(hdc, RECT{ hc.right, hc.top, m.w, hc.bottom });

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
        } else {
            DimRect(hdc, full);

            if (idx == 0) {
                const wchar_t* hint = L"拖拽选择区域    悬停单击选窗口    Enter 复制    Ctrl+S 保存    Esc 取消";
                int tw = 0;
                HGDIOBJ of = SelectObject(hdc, g_fontLabel);
                SIZE sz{};
                GetTextExtentPoint32W(hdc, hint, (int)wcslen(hint), &sz);
                tw = sz.cx + 14;
                SelectObject(hdc, of);
                DrawLabelBox(hdc, (m.w - tw) / 2, 48, hint, g_fontLabel);
            }
        }
        if (cursorHere) DrawMagnifier(hdc, idx, cursor);
        return;
    }

    RECT ls{ g_sel.left - m.rect.left, g_sel.top - m.rect.top,
             g_sel.right - m.rect.left, g_sel.bottom - m.rect.top };
    RECT lsClipped{ std::max<LONG>(0, ls.left), std::max<LONG>(0, ls.top),
                    std::min<LONG>(m.w, ls.right), std::min<LONG>(m.h, ls.bottom) };

    DimRect(hdc, RECT{ 0, 0, m.w, std::max<LONG>(0, lsClipped.top) });
    DimRect(hdc, RECT{ 0, lsClipped.bottom, m.w, m.h });
    DimRect(hdc, RECT{ 0, lsClipped.top, lsClipped.left, lsClipped.bottom });
    DimRect(hdc, RECT{ lsClipped.right, lsClipped.top, m.w, lsClipped.bottom });

    // 标注裁剪在选区内
    int saved = SaveDC(hdc);
    IntersectClipRect(hdc, lsClipped.left, lsClipped.top, lsClipped.right, lsClipped.bottom);
    DrawShapes(hdc, POINT{ m.rect.left, m.rect.top });
    RestoreDC(hdc, saved);

    DrawFrame(hdc, ls, g_dragMode == 0);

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

    if (cursorHere && g_dragMode != 4 && g_tool == T_NONE) DrawMagnifier(hdc, idx, cursor);
}

// ---------------- 命中测试 ----------------
static int HitHandle(RECT r, POINT p)
{
    const int t = 6;
    int cx[8] = { r.left, (r.left + r.right) / 2, r.right, r.right,
                  r.right, (r.left + r.right) / 2, r.left, r.left };
    int cy[8] = { r.top, r.top, r.top, (r.top + r.bottom) / 2,
                  r.bottom, r.bottom, r.bottom, (r.top + r.bottom) / 2 };
    for (int i = 0; i < 8; ++i) {
        if (abs(p.x - cx[i]) <= t && abs(p.y - cy[i]) <= t) return i;
    }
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

// ---------------- 文字输入 ----------------
static void CommitText()
{
    if (!g_edit) return;
    HWND h = g_edit;
    g_edit = nullptr;

    wchar_t buf[512]{};
    GetWindowTextW(h, buf, 512);
    DestroyWindow(h);

    if (buf[0]) {
        Shape s;
        s.type  = T_TEXT;
        s.color = g_color;
        s.a     = g_textAnchor;
        s.text  = buf;
        g_shapes.push_back(s);
        g_redo.clear();
    }
    RefreshOverlays();
    UpdateToolbar();
}

static void CancelText()
{
    if (!g_edit) return;
    HWND h = g_edit;
    g_edit = nullptr;
    DestroyWindow(h);
    RefreshOverlays();
}

static LRESULT CALLBACK EditProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_KEYDOWN) {
        if (w == VK_RETURN) { CommitText(); return 0; }
        if (w == VK_ESCAPE) { CancelText(); return 0; }
    }
    if (m == WM_KILLFOCUS) CommitText();
    return CallWindowProcW(g_editProc, h, m, w, l);
}

static void StartTextEdit(HWND owner, POINT vp)
{
    CommitText();
    int idx = (int)GetWindowLongPtrW(owner, GWLP_USERDATA);
    if (idx < 0 || idx >= (int)g_mons.size()) return;
    const MonitorGrab& m = g_mons[idx];

    g_textAnchor = vp;
    int lx = vp.x - m.rect.left;
    int ly = vp.y - m.rect.top;
    int w = std::min(260, m.w - lx - 4);
    if (w < 80) w = 80;

    g_edit = CreateWindowExW(0, L"EDIT", L"",
                             WS_CHILD | WS_VISIBLE | ES_LEFT | ES_AUTOHSCROLL,
                             lx, ly, w, 26, owner, (HMENU)1,
                             GetModuleHandleW(nullptr), nullptr);
    if (!g_edit) return;

    SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_fontText, TRUE);
    g_editProc = (WNDPROC)SetWindowLongPtrW(g_edit, GWLP_WNDPROC, (LONG_PTR)EditProc);
    SetFocus(g_edit);
}

// ---------------- 覆盖层窗口过程 ----------------
static LRESULT CALLBACK OverlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    int idx = (int)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (idx < 0 || idx >= (int)g_mons.size()) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (idx >= 0 && idx < (int)g_mons.size()) DrawOverlay(hwnd, hdc, idx);
        EndPaint(hwnd, &ps);

        if (g_firstPaint) {
            g_firstPaint = false;
            DwmFlush();
            LogF("hotkey->visible %.1f ms (capture %.1f ms)", MsSince(g_tHotkey), g_capMs);
        }
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_SETCURSOR:
        if (g_tool != T_NONE && g_hasSel) SetCursor(LoadCursorW(nullptr, IDC_CROSS));
        else SetCursor(LoadCursorW(nullptr, IDC_CROSS));
        return TRUE;

    case WM_LBUTTONDOWN: {

        CommitText();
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
        } else if (g_tool != T_NONE) {
            if (PtInRect(&g_sel, p)) {
                if (g_tool == T_TEXT) {
                    ReleaseCapture();
                    g_dragMode = 0;
                    StartTextEdit(hwnd, p);
                } else {
                    g_dragMode = 4;
                    g_pending.type  = g_tool;
                    g_pending.a     = p;
                    g_pending.b     = p;
                    g_pending.color = g_color;
                    g_pending.width = g_width;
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
            g_pending.b = q;
            RefreshOverlays();
        } else {
            if (!g_hasSel) UpdateHover();
            RefreshOverlays();      // 刷新放大镜 / 悬停高亮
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

        if (wp == VK_ESCAPE) {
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
            bool ok = SaveSelectionAs();
            LogF("save %s", ok ? "ok" : "cancel/fail");
            PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"after save");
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
        SetTextColor(hdc, RGB(255, 255, 255));
        SetBkColor(hdc, RGB(30, 32, 36));
        static HBRUSH br = CreateSolidBrush(RGB(30, 32, 36));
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
static const int TB_BTN   = 34;
static const int TB_PAD   = 8;
static const int TB_SEP   = 10;
static const int TB_H     = 46;
static const int TB_COUNT = 13;

static int ButtonX(int i)
{
    int x = TB_PAD;
    for (int k = 0; k < i; ++k) {
        if (k == 7 || k == 9) x += TB_SEP;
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

static void DrawIcon(HDC hdc, int idx, int cx, int cy, COLORREF col)
{
    HPEN pen = CreatePen(PS_SOLID, 2, col);
    HGDIOBJ op = SelectObject(hdc, pen);
    HGDIOBJ ob = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    const int s = 7;

    switch (idx) {
    case 0:     // 矩形
        Rectangle(hdc, cx - s, cy - s, cx + s, cy + s);
        break;
    case 1:     // 椭圆
        Ellipse(hdc, cx - s, cy - s, cx + s, cy + s);
        break;
    case 2: {   // 箭头
        MoveToEx(hdc, cx - s, cy + s, nullptr);
        LineTo(hdc, cx + s - 1, cy - s + 1);
        MoveToEx(hdc, cx + s - 1, cy - s + 1, nullptr);
        LineTo(hdc, cx + s - 7, cy - s + 1);
        MoveToEx(hdc, cx + s - 1, cy - s + 1, nullptr);
        LineTo(hdc, cx + s - 1, cy - s + 7);
        break;
    }
    case 3:     // 直线
        MoveToEx(hdc, cx - s, cy + s, nullptr);
        LineTo(hdc, cx + s, cy - s);
        break;
    case 4: {   // 画笔
        POINT pts[5] = { {cx - s, cy + s}, {cx - 3, cy - 2}, {cx, cy + 2}, {cx + 3, cy - 4}, {cx + s, cy - s} };
        Polyline(hdc, pts, 5);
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
    case 6: {   // 马赛克
        HBRUSH br = CreateSolidBrush(col);
        HGDIOBJ ob2 = SelectObject(hdc, br);
        HGDIOBJ op2 = SelectObject(hdc, GetStockObject(NULL_PEN));
        for (int i = 0; i < 2; ++i)
            for (int j = 0; j < 2; ++j)
                Rectangle(hdc, cx - s + i * 8, cy - s + j * 8, cx - s + i * 8 + 5, cy - s + j * 8 + 5);
        SelectObject(hdc, op2);
        SelectObject(hdc, ob2);
        DeleteObject(br);
        break;
    }
    case 7:     // 撤销
    case 8: {   // 重做
        Arc(hdc, cx - s, cy - s, cx + s, cy + s,
            cx + s, cy - s, cx - s, cy - s);
        if (idx == 7) {
            MoveToEx(hdc, cx - s, cy - s, nullptr);
            LineTo(hdc, cx - s + 4, cy - s + 1);
        } else {
            MoveToEx(hdc, cx + s, cy - s, nullptr);
            LineTo(hdc, cx + s - 4, cy - s + 1);
        }
        break;
    }
    case 9:     // 复制
        Rectangle(hdc, cx - s, cy - s + 3, cx + s - 3, cy + s);
        MoveToEx(hdc, cx - s + 3, cy - s + 3, nullptr);
        LineTo(hdc, cx - s + 3, cy - s);
        LineTo(hdc, cx + s, cy - s);
        LineTo(hdc, cx + s, cy + s - 3);
        break;
    case 10:    // 保存
        Rectangle(hdc, cx - s, cy - s, cx + s, cy + s);
        Rectangle(hdc, cx - 3, cy - s, cx + 3, cy - 2);
        break;
    case 11: {  // 贴图（图钉）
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
    case 12:    // 关闭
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

    HBRUSH bg = CreateSolidBrush(RGB(43, 45, 49));
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(64, 66, 72));
    HGDIOBJ op = SelectObject(hdc, pen);
    HGDIOBJ ob = SelectObject(hdc, bg);
    RoundRect(hdc, 0, 0, rc.right, rc.bottom, 10, 10);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(bg);
    DeleteObject(pen);

    for (int i = 0; i < TB_COUNT; ++i) {
        int bx = ButtonX(i);
        bool active = (i < 7 && (int)g_tool == i + 1);
        bool enabled = true;
        if (i == 7) enabled = !g_shapes.empty();
        if (i == 8) enabled = !g_redo.empty();

        if (active || g_hoverBtn == i) {
            HBRUSH b = CreateSolidBrush(active ? RGB(47, 111, 237) : RGB(60, 62, 68));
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

static void ToolbarAction(int i)
{
    if (i < 0) return;

    if (i < 7) {
        SetTool((ToolType)(i + 1));
        if (g_activeOverlay && IsWindow(g_activeOverlay)) SetFocus(g_activeOverlay);
        return;
    }

    switch (i) {
    case 7:
        UndoShape();
        RefreshOverlays();
        break;
    case 8:
        RedoShape();
        RefreshOverlays();
        break;
    case 9: {
        double t0 = NowMs();
        bool ok = CopySelectionToClipboard();
        LogF("clipboard %s in %.1f ms", ok ? "ok" : "FAILED", NowMs() - t0);
        PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"after copy");
        break;
    }
    case 10: {
        bool ok = SaveSelectionAs();
        LogF("save %s", ok ? "ok" : "cancel/fail");
        if (ok) PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"after save");
        break;
    }
    case 11: {
        bool ok = PinSelection();
        LogF("pin %s", ok ? "ok" : "FAILED");
        if (ok) PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"after pin");
        break;
    }
    case 12:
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
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_LBUTTONDOWN: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);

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

    g_fontLabel = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    g_fontText  = CreateFontW(-20, 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE,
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
    g_tool = t;
    if (g_toolbar) InvalidateRect(g_toolbar, nullptr, FALSE);
    if (g_hasSel) UpdateToolbar();
    RefreshOverlays();
}

void HideToolbar()
{
    if (g_toolbar && IsWindow(g_toolbar)) ShowWindow(g_toolbar, SW_HIDE);
    if (g_colorbar && IsWindow(g_colorbar)) ShowWindow(g_colorbar, SW_HIDE);
    g_hoverBtn = -1;
}

void UpdateToolbar()
{
    if (!g_hasSel || g_dragMode != 0) {
        HideToolbar();
        return;
    }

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

    // 工具激活时，工具栏下方浮出颜色 / 线宽面板
    if (!g_colorbar) {
        g_colorbar = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                     L"SSCbarWnd", L"", WS_POPUP, 0, 0, CbarWidth(), CB_H,
                                     g_activeOverlay, nullptr, GetModuleHandleW(nullptr), nullptr);
    }
    if (g_colorbar) {
        if (g_tool == T_NONE) {
            ShowWindow(g_colorbar, SW_HIDE);
        } else {
            int cw = CbarWidth(), ch = CB_H;
            int cx = x;
            int cy = y + h + 6;
            if (cy + ch > mr.bottom) cy = y - 6 - ch;
            if (cy < mr.top) cy = std::min<LONG>(mr.bottom - ch, y + h + 6);
            if (cx + cw > mr.right) cx = mr.right - cw - 8;
            if (cx < mr.left) cx = mr.left + 8;

            SetWindowPos(g_colorbar, HWND_TOP, cx, cy, cw, ch, SWP_NOACTIVATE | SWP_SHOWWINDOW);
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

    g_shapes.clear();
    g_redo.clear();
    g_pendingActive = false;
    g_hasSel   = false;
    g_tool     = T_NONE;
    g_dragMode = 0;
    g_dragHandle = -1;
    g_haveHover = false;
    g_hoverRect = RECT{ 0, 0, 0, 0 };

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

    FreeMonitors();
    LogF("close (%s)", why);
    LogMem("after close");
}

