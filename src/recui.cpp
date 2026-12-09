// 录制界面：工具条上的录制参数条、倒计时、录制控制条、录完的预览窗
#include "ui_internal.h"
#include "rec_internal.h"
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <algorithm>
#include <cstdio>

namespace {

const COLORREF REC_RED = RGB(230, 0, 18);
const COLORREF REC_RED_DIM = RGB(150, 12, 24);

HFONT g_f14 = nullptr, g_f14b = nullptr, g_f12 = nullptr, g_fBig = nullptr, g_f18 = nullptr;

HFONT MkFont(int px, int weight)
{
    return CreateFontW(-px, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
}

void EnsureFonts()
{
    if (g_f14) return;
    g_f14 = MkFont(14, FW_NORMAL);
    g_f14b = MkFont(14, FW_SEMIBOLD);
    g_f12 = MkFont(12, FW_NORMAL);
    g_fBig = MkFont(64, FW_BOLD);
    g_f18 = MkFont(18, FW_SEMIBOLD);
}

void FillRound(HDC dc, RECT r, int rad, COLORREF c)
{
    Gdiplus::Graphics g(dc);
    GdiPlusBegin(g);
    Gdiplus::GraphicsPath p;
    RoundPath(p, Gdiplus::RectF((Gdiplus::REAL)r.left, (Gdiplus::REAL)r.top,
                                (Gdiplus::REAL)(r.right - r.left), (Gdiplus::REAL)(r.bottom - r.top)), (float)rad);
    Gdiplus::SolidBrush b(ToC(c));
    g.FillPath(&b, &p);
}

void StrokeRound(HDC dc, RECT r, int rad, COLORREF c)
{
    Gdiplus::Graphics g(dc);
    GdiPlusBegin(g);
    Gdiplus::GraphicsPath p;
    RoundPath(p, Gdiplus::RectF((Gdiplus::REAL)r.left + 0.5f, (Gdiplus::REAL)r.top + 0.5f,
                                (Gdiplus::REAL)(r.right - r.left) - 1.0f,
                                (Gdiplus::REAL)(r.bottom - r.top) - 1.0f), (float)rad);
    Gdiplus::Pen pen(ToC(c), 1.0f);
    g.DrawPath(&pen, &p);
}

void TextIn(HDC dc, const wchar_t* s, RECT r, COLORREF c, HFONT f, UINT flags)
{
    HGDIOBJ old = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, c);
    DrawTextW(dc, s, -1, &r, flags);
    SelectObject(dc, old);
}

bool CopyFileToClipboard(HWND owner, const std::wstring& path)
{
    size_t cch = path.size() + 1;
    SIZE_T bytes = sizeof(DROPFILES) + (cch + 2) * sizeof(wchar_t);
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!hg) return false;
    DROPFILES* df = (DROPFILES*)GlobalLock(hg);
    if (!df) { GlobalFree(hg); return false; }
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    wchar_t* p = (wchar_t*)((BYTE*)df + sizeof(DROPFILES));
    memcpy(p, path.c_str(), path.size() * sizeof(wchar_t));
    p[path.size()] = 0;
    p[path.size() + 1] = 0;
    GlobalUnlock(hg);

    if (!OpenClipboard(owner)) { GlobalFree(hg); return false; }
    EmptyClipboard();
    if (!SetClipboardData(CF_HDROP, hg)) { CloseClipboard(); GlobalFree(hg); return false; }
    CloseClipboard();
    return true;
}

void RevealInExplorer(const std::wstring& path)
{
    std::wstring arg = L"/select,\"" + path + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", arg.c_str(), nullptr, SW_SHOWNORMAL);
}

}  // namespace

// ============================ 录制参数条（画在工具条窗口里） ============================

namespace {
const int RB_H = 44;
const int RB_PAD = 6;
struct RbItem { int id; int x; int w; };
// 1 开始 / 2 帧率 / 3 宽度 / 4 倒计时 / 5 回截图
const RbItem kRb[5] = {
    { 1, RB_PAD, 128 },
    { 2, RB_PAD + 128 + 8, 78 },
    { 3, RB_PAD + 128 + 8 + 78 + 8, 88 },
    { 4, RB_PAD + 128 + 8 + 78 + 8 + 88 + 8, 66 },
    { 5, RB_PAD + 128 + 8 + 78 + 8 + 88 + 8 + 66 + 14, 96 },
};
}  // namespace

int RecBarWidth() { return kRb[4].x + kRb[4].w + RB_PAD; }

int RecBarHeight() { return RB_H; }

static const wchar_t* ScaleLabel(wchar_t* buf, int scale)
{
    if (scale == 0) return L"最大 1280";
    swprintf_s(buf, 16, L"%d%%", scale);
    return buf;
}

void RecBarPaint(HDC hdc, const RECT& rc)
{
    EnsureFonts();

    {
        Gdiplus::Graphics g(hdc);
        GdiPlusBegin(g);
        Gdiplus::SolidBrush bg(ToC(Th().barBg));
        g.FillRectangle(&bg, (Gdiplus::REAL)0, (Gdiplus::REAL)0, (Gdiplus::REAL)rc.right, (Gdiplus::REAL)rc.bottom);
        Gdiplus::RectF r(0.5f, 0.5f, (Gdiplus::REAL)rc.right - 1.0f, (Gdiplus::REAL)rc.bottom - 1.0f);
        Gdiplus::GraphicsPath p;
        RoundPath(p, r, 10.0f);
        g.FillPath(&bg, &p);
        Gdiplus::Pen pen(ToC(Th().barBorder), 1.0f);
        g.DrawPath(&pen, &p);
    }

    const int top = (RB_H - 28) / 2;

    // 开始录制：整条里唯一的实心红
    RECT rStart{ kRb[0].x, top, kRb[0].x + kRb[0].w, top + 28 };
    FillRound(hdc, rStart, 7, REC_RED);
    {
        RECT dot{ rStart.left + 12, top + 11, rStart.left + 18, top + 17 };
        HBRUSH b = CreateSolidBrush(RGB(255, 255, 255));
        HGDIOBJ ob = SelectObject(hdc, b);
        HGDIOBJ op = SelectObject(hdc, GetStockObject(NULL_PEN));
        Ellipse(hdc, dot.left, dot.top, dot.right, dot.bottom);
        SelectObject(hdc, ob);
        SelectObject(hdc, op);
        DeleteObject(b);
    }
    {
        RECT t{ rStart.left + 24, rStart.top, rStart.right - 34, rStart.bottom };
        TextIn(hdc, L"开始录制", t, RGB(255, 255, 255), g_f14b, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        RECT k{ rStart.right - 34, rStart.top, rStart.right - 8, rStart.bottom };
        TextIn(hdc, L"⏎", k, RGB(255, 220, 220), g_f12, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    }

    wchar_t b1[32], b2[32], b3[32];
    swprintf_s(b1, L"%d fps", g_cfg.recFps);
    ScaleLabel(b2, g_cfg.recScale);
    swprintf_s(b3, L"%d s", g_cfg.recCountdown);

    const wchar_t* labels[3] = { b1, b2, b3 };
    int idx = 1;
    for (int i = 0; i < 3; ++i) {
        int id = idx + i;
        RECT r{ kRb[id].x, top, kRb[id].x + kRb[id].w, top + 28 };
        FillRound(hdc, r, 6, Th().fieldBg);
        StrokeRound(hdc, r, 6, Th().fieldBorder);
        TextIn(hdc, labels[i], r, Th().text, g_f14, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    RECT rBack{ kRb[4].x, top, kRb[4].x + kRb[4].w, top + 28 };
    FillRound(hdc, rBack, 6, Th().fieldBg);
    StrokeRound(hdc, rBack, 6, Th().fieldBorder);
    {
        RECT t{ rBack.left, rBack.top, rBack.right - 22, rBack.bottom };
        TextIn(hdc, L"回截图", t, Th().text, g_f14, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        RECT k{ rBack.right - 24, rBack.top, rBack.right - 8, rBack.bottom };
        TextIn(hdc, L"G", k, Th().textDim, g_f12, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    }
}

int RecBarHit(int x, int y)
{
    if (y < 0 || y > RB_H) return -1;
    for (const auto& it : kRb) {
        if (x >= it.x && x < it.x + it.w) return it.id;
    }
    return -1;
}

void RecBarAction(int id)
{
    switch (id) {
    case 1:
        RecStartCountdown();
        break;
    case 2: {
        static const int kFps[4] = { 10, 15, 20, 25 };
        int cur = 1;
        for (int i = 0; i < 4; ++i) if (kFps[i] == g_cfg.recFps) cur = i;
        g_cfg.recFps = kFps[(cur + 1) % 4];
        SaveSettings();
        break;
    }
    case 3: {
        static const int kSc[4] = { 100, 75, 50, 0 };
        int cur = 0;
        for (int i = 0; i < 4; ++i) if (kSc[i] == g_cfg.recScale) cur = i;
        g_cfg.recScale = kSc[(cur + 1) % 4];
        SaveSettings();
        break;
    }
    case 4: {
        static const int kCd[3] = { 0, 3, 5 };
        int cur = 1;
        for (int i = 0; i < 3; ++i) if (kCd[i] == g_cfg.recCountdown) cur = i;
        g_cfg.recCountdown = kCd[(cur + 1) % 3];
        SaveSettings();
        break;
    }
    case 5:
        RecLeaveMode();
        break;
    default:
        break;
    }
    if (g_toolbar) InvalidateRect(g_toolbar, nullptr, FALSE);
}

// ============================ 倒计时 ============================

namespace {
HWND g_cd = nullptr;
int g_cdN = 3;
RECT g_cdSel{};
}

void RecCountdownShow(RECT sel, int n)
{
    EnsureFonts();
    g_cdN = n;
    g_cdSel = sel;

    if (!g_cd || !IsWindow(g_cd)) {
        static bool cls = false;
        if (!cls) {
            WNDCLASSEXW wc{ sizeof(wc) };
            wc.lpfnWndProc = [](HWND h, UINT m, WPARAM w, LPARAM l) -> LRESULT {
                if (m == WM_PAINT) {
                    PAINTSTRUCT ps;
                    HDC dc = BeginPaint(h, &ps);
                    RECT rc;
                    GetClientRect(h, &rc);
                    PaintBuffered(dc, rc.right, rc.bottom, [&](HDC mem) {
                        FillRound(mem, RECT{ 0, 0, rc.right, rc.bottom }, 16, RGB(24, 26, 30));
                        StrokeRound(mem, RECT{ 0, 0, rc.right - 1, rc.bottom - 1 }, 16, RGB(70, 73, 80));
                        wchar_t b[8];
                        swprintf_s(b, L"%d", g_cdN);
                        RECT nr{ 0, 18, rc.right, 118 };
                        TextIn(mem, b, nr, RGB(255, 255, 255), g_fBig,
                               DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                        RECT tr{ 0, rc.bottom - 42, rc.right, rc.bottom - 22 };
                        TextIn(mem, L"即将开始录制", tr, RGB(200, 203, 210), g_f12,
                               DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                        RECT er{ 0, rc.bottom - 22, rc.right, rc.bottom - 6 };
                        TextIn(mem, L"F2 取消", er, RGB(130, 134, 142), g_f12,
                               DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                    });
                    EndPaint(h, &ps);
                    return 0;
                }
                if (m == WM_ERASEBKGND) return 1;
                if (m == WM_NCHITTEST && false) return HTTRANSPARENT;
                return DefWindowProcW(h, m, w, l);
            };
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"SSRecCdWnd";
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            RegisterClassExW(&wc);
            cls = true;
        }
        g_cd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                               L"SSRecCdWnd", L"", WS_POPUP, 0, 0, 180, 160,
                               nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    }
    if (!g_cd) return;

    int cx = (sel.left + sel.right) / 2, cy = (sel.top + sel.bottom) / 2;
    SetWindowPos(g_cd, HWND_TOPMOST, cx - 90, cy - 80, 180, 160, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(g_cd, nullptr, FALSE);
}

void RecCountdownHide()
{
    if (g_cd && IsWindow(g_cd)) ShowWindow(g_cd, SW_HIDE);
}

// ============================ 录制控制条 ============================

namespace {
HWND g_ctl = nullptr;
int g_ctlElapsedCs = 0, g_ctlFrames = 0;
double g_ctlMb = 0;
bool g_ctlPaused = false;
bool g_ctlDragging = false;
POINT g_ctlDragFrom{};
RECT g_ctlDragRect{};
int g_ctlHover = -1;

const int CTL_W = 430, CTL_H = 44;
// 0 暂停 / 1 停止 / 2 取消
RECT CtlBtnRect(int i, int w, int h)
{
    int y = 8;
    if (i == 0) return RECT{ 148, y, 148 + 58, y + 28 };
    if (i == 1) return RECT{ 212, y, 212 + 58, y + 28 };
    return RECT{ w - 38, y, w - 10, y + 28 };
}
}  // namespace

static void PaintCtl(HWND hwnd, HDC hdc)
{
    EnsureFonts();
    RECT rc;
    GetClientRect(hwnd, &rc);
    int w = rc.right, h = rc.bottom;

    FillRound(hdc, RECT{ 0, 0, w, h }, 10, RGB(28, 30, 34));
    StrokeRound(hdc, RECT{ 0, 0, w - 1, h - 1 }, 10, RGB(72, 75, 82));

    // 红点 + 计时
    HBRUSH b = CreateSolidBrush(g_ctlPaused ? RGB(150, 150, 150) : REC_RED);
    HGDIOBJ ob = SelectObject(hdc, b);
    HGDIOBJ op = SelectObject(hdc, GetStockObject(NULL_PEN));
    Ellipse(hdc, 12, h / 2 - 4, 20, h / 2 + 4);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(b);

    wchar_t t[32];
    int cs = g_ctlElapsedCs;
    swprintf_s(t, L"%02d:%02d.%d", cs / 600, (cs / 10) % 60, cs % 10);
    RECT tr{ 28, 0, 140, h };
    TextIn(hdc, t, tr, RGB(240, 240, 244), g_f14b, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // 暂停 / 继续
    RECT r0 = CtlBtnRect(0, w, h);
    FillRound(hdc, r0, 6, RGB(48, 51, 58));
    {
        RECT t0{ r0.left, r0.top, r0.right, r0.bottom };
        TextIn(hdc, g_ctlPaused ? L"继续" : L"暂停", t0, RGB(235, 235, 240), g_f14,
               DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // 停止
    RECT r1 = CtlBtnRect(1, w, h);
    FillRound(hdc, r1, 6, REC_RED_DIM);
    {
        RECT t1{ r1.left, r1.top, r1.right, r1.bottom };
        TextIn(hdc, L"停止", t1, RGB(255, 255, 255), g_f14b, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // 取消
    RECT r2 = CtlBtnRect(2, w, h);
    {
        RECT t2{ r2.left, r2.top, r2.right, r2.bottom };
        TextIn(hdc, L"✕", t2, RGB(170, 174, 182), g_f14, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // 帧数 / 体积
    wchar_t info[64];
    swprintf_s(info, L"%d 帧 · %.1f MB", g_ctlFrames, g_ctlMb);
    RECT ir{ 278, 0, w - 42, h };
    TextIn(hdc, info, ir, RGB(150, 154, 162), g_f12, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
}

static LRESULT CALLBACK CtlProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        PaintBuffered(dc, rc.right, rc.bottom, [&](HDC mem) { PaintCtl(hwnd, mem); });
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_LBUTTONDOWN: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        for (int i = 0; i < 3; ++i) {
            RECT r = CtlBtnRect(i, CTL_W, CTL_H);
            if (PtInRect(&r, POINT{ x, y })) {
                if (i == 0) RecTogglePause();
                else if (i == 1) RecStop(true);
                else {
                    if (MessageBoxW(hwnd, L"放弃这次录制？文件将被删除。", L"MinSnap 录制",
                                    MB_ICONWARNING | MB_YESNO) == IDYES) RecStop(false);
                }
                return 0;
            }
        }
        g_ctlDragging = true;
        SetCapture(hwnd);
        g_ctlDragFrom = POINT{ x, y };
        GetWindowRect(hwnd, &g_ctlDragRect);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (g_ctlDragging && GetCapture() == hwnd) {
            POINT p;
            GetCursorPos(&p);
            SetWindowPos(hwnd, HWND_TOPMOST,
                         g_ctlDragRect.left + p.x - (g_ctlDragRect.left + g_ctlDragFrom.x),
                         g_ctlDragRect.top + p.y - (g_ctlDragRect.top + g_ctlDragFrom.y),
                         0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        }
        return 0;
    case WM_LBUTTONUP:
        if (g_ctlDragging) { g_ctlDragging = false; ReleaseCapture(); }
        return 0;
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        return TRUE;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void RecCtlShow(RECT sel)
{
    EnsureFonts();
    if (!g_ctl || !IsWindow(g_ctl)) {
        static bool cls = false;
        if (!cls) {
            WNDCLASSEXW wc{ sizeof(wc) };
            wc.lpfnWndProc = CtlProc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.lpszClassName = L"SSRecCtlWnd";
            RegisterClassExW(&wc);
            cls = true;
        }
        g_ctl = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                L"SSRecCtlWnd", L"", WS_POPUP, 0, 0, CTL_W, CTL_H,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!g_ctl) return;
        ApplyRoundRegion(g_ctl, 10);
    }

    int x = (sel.left + sel.right) / 2 - CTL_W / 2;
    int y = sel.bottom + 12;
    HMONITOR hm = MonitorFromRect(&sel, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof(mi) };
    if (GetMonitorInfoW(hm, &mi)) {
        if (y + CTL_H > mi.rcMonitor.bottom) y = sel.top - 12 - CTL_H;
        if (y < mi.rcMonitor.top) y = mi.rcMonitor.bottom - CTL_H - 8;
        if (x < mi.rcMonitor.left) x = mi.rcMonitor.left + 8;
        if (x + CTL_W > mi.rcMonitor.right) x = mi.rcMonitor.right - CTL_W - 8;
    }

    SetWindowPos(g_ctl, HWND_TOPMOST, x, y, CTL_W, CTL_H, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(g_ctl, nullptr, FALSE);
}

void RecCtlUpdate(int elapsedCs, int frames, double mb, bool paused)
{
    g_ctlElapsedCs = elapsedCs;
    g_ctlFrames = frames;
    if (mb > 0) g_ctlMb = mb;
    g_ctlPaused = paused;
    if (g_ctl && IsWindow(g_ctl)) InvalidateRect(g_ctl, nullptr, FALSE);
}

void RecCtlHide()
{
    if (g_ctl && IsWindow(g_ctl)) ShowWindow(g_ctl, SW_HIDE);
}

// ============================ 预览窗 ============================

namespace {
HWND g_pv = nullptr;
std::wstring g_pvMp4, g_pvGif;
HBITMAP g_pvThumb = nullptr;
int g_pvThumbW = 0, g_pvThumbH = 0;
int g_pvW = 0, g_pvH = 0, g_pvFps = 30;
int g_pvTab = 0;         // 0 视频 1 GIF
int g_pvGifState = 0;    // 0 未生成 1 生成中 2 就绪 3 失败
GifMovie g_pvMovie;
HBITMAP g_pvGifBmp = nullptr;
HDC g_pvGifDc = nullptr;
void* g_pvGifBits = nullptr;
int g_pvGifW = 0, g_pvGifH = 0;
RECT g_pvLastSel{};
bool g_pvClosing = false;

const int PV_W = 780, PV_H = 612;

RECT PvCanvas() { return RECT{ 20, 96, PV_W - 20, 96 + 372 }; }
RECT PvTab(int i)
{
    if (i == 0) return RECT{ 20, 54, 130, 86 };
    return RECT{ 138, 54, 226, 86 };
}
RECT PvFpsChip() { return RECT{ 236, 54, 330, 86 }; }
RECT PvClose() { return RECT{ PV_W - 44, 12, PV_W - 16, 40 }; }

struct PvBtn { int id; int w; const wchar_t* label; };
// 0 贴图 1 打开文件夹 2 复制文件 3 另存为 4 重新录制 5 删除
RECT PvBtnRect(int id)
{
    int y = 528, h = 34;
    switch (id) {
    case 0: return RECT{ 20, y, 20 + 92, y + h };
    case 1: return RECT{ 122, y, 122 + 110, y + h };
    case 2: return RECT{ 242, y, 242 + 92, y + h };
    case 3: return RECT{ 344, y, 344 + 96, y + h };
    case 4: return RECT{ PV_W - 218, y, PV_W - 218 + 96, y + h };
    default: return RECT{ PV_W - 112, y, PV_W - 112 + 92, y + h };
    }
}

std::wstring ActivePath() { return g_pvTab == 0 ? g_pvMp4 : g_pvGif; }

void PvApplyGifFrame()
{
    if (!g_pvGifBits) return;
    const BYTE* src = g_pvMovie.Pixels();
    if (!src) return;
    memcpy(g_pvGifBits, src, (size_t)g_pvGifW * g_pvGifH * 4);
    if (g_pv) InvalidateRect(g_pv, nullptr, FALSE);
}

void PvStartGif()
{
    if (g_pvGifState != 0) return;
    if (g_pvGif.empty()) return;

    int targetW = g_pvW;
    if (g_cfg.recScale == 0) targetW = std::min(1280, g_pvW);
    else if (g_cfg.recScale < 100) targetW = g_pvW * g_cfg.recScale / 100;
    targetW &= ~1;
    if (targetW < 16) targetW = g_pvW & ~1;

    DeleteFileW(g_pvGif.c_str());
    g_pvGifState = 1;
    RecGifGenerate(g_pvMp4, g_pvGif, targetW, g_pvH, g_cfg.recFps, g_pv);
    if (g_pv) InvalidateRect(g_pv, nullptr, FALSE);
}

void PvOpenGif()
{
    if (!g_pvMovie.Open(g_pvGif.c_str())) {
        g_pvGifState = 3;
        return;
    }
    g_pvGifW = g_pvMovie.Width();
    g_pvGifH = g_pvMovie.Height();

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = g_pvGifW;
    bi.bmiHeader.biHeight = -g_pvGifH;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    if (g_pvGifBmp) { DeleteObject(g_pvGifBmp); g_pvGifBmp = nullptr; }
    if (g_pvGifDc) { DeleteDC(g_pvGifDc); g_pvGifDc = nullptr; }
    g_pvGifBmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &g_pvGifBits, nullptr, 0);
    if (!g_pvGifBmp) { g_pvGifState = 3; return; }
    g_pvGifDc = CreateCompatibleDC(nullptr);
    SelectObject(g_pvGifDc, g_pvGifBmp);

    g_pvGifState = 2;
    g_pvMovie.Next();
    PvApplyGifFrame();
    SetTimer(g_pv, 1, (UINT)std::max(20, g_pvMovie.DelayMs()), nullptr);
    InvalidateRect(g_pv, nullptr, FALSE);
}

void PvCloseFiles()
{
    if (g_pvThumb) { DeleteObject(g_pvThumb); g_pvThumb = nullptr; }
    if (g_pvGifBmp) { DeleteObject(g_pvGifBmp); g_pvGifBmp = nullptr; g_pvGifBits = nullptr; }
    if (g_pvGifDc) { DeleteDC(g_pvGifDc); g_pvGifDc = nullptr; }
    g_pvMovie.Close();
}

void PvDestroy()
{
    if (g_pv && IsWindow(g_pv)) DestroyWindow(g_pv);
    g_pv = nullptr;
}

static void PaintPreview(HWND hwnd, HDC hdc)
{
    EnsureFonts();
    RECT rc;
    GetClientRect(hwnd, &rc);
    int w = rc.right, h = rc.bottom;

    FillRound(hdc, RECT{ 0, 0, w, h }, 12, RGB(30, 32, 36));
    StrokeRound(hdc, RECT{ 0, 0, w - 1, h - 1 }, 12, RGB(70, 73, 80));

    // 标题
    {
        RECT t{ 20, 12, 300, 40 };
        TextIn(hdc, L"录制完成", t, RGB(245, 245, 248), g_f18,
               DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }
    {
        RECT chip{ 118, 16, 190, 38 };
        FillRound(hdc, chip, 11, RGB(38, 66, 44));
        RECT t = chip;
        TextIn(hdc, L"已保存", t, RGB(140, 220, 160), g_f12, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    {
        RECT x = PvClose();
        TextIn(hdc, L"✕", x, RGB(170, 174, 182), g_f14, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // 标签页
    const wchar_t* tabName[2] = { L"视频 MP4", L"GIF" };
    for (int i = 0; i < 2; ++i) {
        RECT r = PvTab(i);
        bool on = (g_pvTab == i);
        FillRound(hdc, r, 8, on ? Th().pillSel : Th().fieldBg);
        if (!on) StrokeRound(hdc, r, 8, Th().fieldBorder);
        TextIn(hdc, tabName[i], r, on ? RGB(255, 255, 255) : Th().text, g_f14,
               DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // GIF 帧率（只在 GIF 页可点，改了就重新生成）
    {
        RECT r = PvFpsChip();
        bool gifTab = (g_pvTab == 1);
        FillRound(hdc, r, 8, gifTab ? Th().fieldBg : RGB(40, 42, 47));
        if (gifTab) StrokeRound(hdc, r, 8, Th().fieldBorder);
        wchar_t b[24];
        swprintf_s(b, L"%d fps", g_cfg.recFps);
        TextIn(hdc, b, r, gifTab ? Th().text : Th().textDim, g_f14,
               DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // 画布
    RECT cv = PvCanvas();
    FillRound(hdc, cv, 8, RGB(18, 19, 22));
    RECT inner{ cv.left + 1, cv.top + 1, cv.right - 1, cv.bottom - 1 };

    HBITMAP show = nullptr;
    HDC showDc = nullptr;
    int sw = 0, sh = 0;
    if (g_pvTab == 0) {
        show = g_pvThumb;
        sw = g_pvThumbW;
        sh = g_pvThumbH;
    } else if (g_pvGifState == 2) {
        show = g_pvGifBmp;
        showDc = g_pvGifDc;
        sw = g_pvGifW;
        sh = g_pvGifH;
    }

    if (show && sw > 0 && sh > 0) {
        int maxW = inner.right - inner.left - 24, maxH = inner.bottom - inner.top - 24;
        double k = std::min((double)maxW / sw, (double)maxH / sh);
        int dw = (int)(sw * k), dh = (int)(sh * k);
        int dx = inner.left + (inner.right - inner.left - dw) / 2;
        int dy = inner.top + (inner.bottom - inner.top - dh) / 2;

        HDC mem = showDc;
        bool own = false;
        if (!mem) {
            mem = CreateCompatibleDC(hdc);
            SelectObject(mem, show);
            own = true;
        }
        SetStretchBltMode(hdc, HALFTONE);
        SetBrushOrgEx(hdc, 0, 0, nullptr);
        StretchBlt(hdc, dx, dy, dw, dh, mem, 0, 0, sw, sh, SRCCOPY);
        if (own) DeleteDC(mem);

        HBRUSH b = CreateSolidBrush(RGB(60, 63, 70));
        FrameRect(hdc, &RECT{ dx - 1, dy - 1, dx + dw + 1, dy + dh + 1 }, b);
        DeleteObject(b);
    } else if (g_pvTab == 1) {
        const wchar_t* msg = g_pvGifState == 1 ? L"正在生成 GIF…" :
                             (g_pvGifState == 3 ? L"GIF 生成失败（日志里有原因）" : L"切到 GIF 页会自动生成");
        TextIn(hdc, msg, inner, RGB(150, 154, 162), g_f14, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // 元信息
    {
        double mb = 0;
        HANDLE f = CreateFileW(ActivePath().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER sz{};
            if (GetFileSizeEx(f, &sz)) mb = (double)sz.QuadPart / (1024.0 * 1024.0);
            CloseHandle(f);
        }
        wchar_t line[256];
        int outW = g_pvW, outH = g_pvH;
        int fps = g_pvFps;
        if (g_pvTab == 1 && g_pvGifState == 2) { outW = g_pvGifW; outH = g_pvGifH; fps = g_cfg.recFps; }
        // 小文件按 KB 显示，不然短录制永远是 "0.0 MB"
        wchar_t sizeTxt[32];
        if (mb < 1.0) swprintf_s(sizeTxt, L"%.0f KB", mb * 1024.0);
        else swprintf_s(sizeTxt, L"%.1f MB", mb);
        swprintf_s(line, L"%d × %d · %d fps · %s · %s",
                   outW, outH, fps, sizeTxt, g_pvTab == 0 ? L"视频（原画质）" : L"GIF");
        RECT t{ 20, 480, w - 20, 502 };
        TextIn(hdc, line, t, RGB(226, 228, 234), g_f14, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        RECT t2{ 20, 502, w - 20, 522 };
        TextIn(hdc, ActivePath().c_str(), t2, RGB(130, 134, 142), g_f12,
               DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    // 按钮
    const wchar_t* labels[6] = { L"贴图", L"打开文件夹", L"复制文件", L"另存为…", L"重新录制", L"删除" };
    for (int i = 0; i < 6; ++i) {
        RECT r = PvBtnRect(i);
        bool primary = (i == 0 && g_pvTab == 1 && g_pvGifState == 2);
        bool enabled = !(i == 0 && !primary);
        if (primary) {
            FillRound(hdc, r, 7, Th().pillSel);
            TextIn(hdc, labels[i], r, RGB(255, 255, 255), g_f14b, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else {
            FillRound(hdc, r, 7, Th().fieldBg);
            StrokeRound(hdc, r, 7, Th().fieldBorder);
            TextIn(hdc, labels[i], r, enabled ? Th().text : Th().textDim, g_f14,
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }
}

void PvSaveAs()
{
    std::wstring src = ActivePath();
    bool gif = (g_pvTab == 1);
    if (gif && g_pvGifState != 2) return;
    if (src.empty()) return;

    IFileSaveDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
                               IID_PPV_ARGS(&dlg)))) return;
    COMDLG_FILTERSPEC filter[1];
    filter[0].pszName = gif ? L"GIF 动图" : L"MP4 视频";
    filter[0].pszSpec = gif ? L"*.gif" : L"*.mp4";
    dlg->SetFileTypes(1, filter);
    dlg->SetDefaultExtension(gif ? L"gif" : L"mp4");
    dlg->SetTitle(L"另存为");
    const wchar_t* leaf = wcsrchr(src.c_str(), L'\\');
    dlg->SetFileName(leaf ? leaf + 1 : src.c_str());

    if (SUCCEEDED(dlg->Show(g_pv))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                CopyFileW(src.c_str(), p, FALSE);
                CoTaskMemFree(p);
            }
            item->Release();
        }
    }
    dlg->Release();
}

void PvRerecord()
{
    RECT sel = g_pvLastSel;
    RecGifCancel();      // 若 GIF 还在生成，先叫停，避免它往已被删掉的文件里写
    PvCloseFiles();
    PvDestroy();
    OpenOverlay();
    if (g_overlayOpen && !IsRectEmpty(&sel)) {
        g_sel = sel;
        g_hasSel = true;
        g_recMode = false;
        RecEnterMode();
    }
}

static LRESULT CALLBACK PvProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        PaintBuffered(dc, rc.right, rc.bottom, [&](HDC mem) { PaintPreview(hwnd, mem); });
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;

    case WM_TIMER:
        if (wp == 1) {
            if (g_pvTab == 1 && g_pvGifState == 2) {
                g_pvMovie.Next();
                PvApplyGifFrame();
            }
            KillTimer(hwnd, 1);
            SetTimer(hwnd, 1, (UINT)std::max(20, g_pvMovie.DelayMs()), nullptr);
        }
        return 0;

    case WM_APP + 31: {  // GIF 生成结束
        bool ok = (wp == 1);
        if (ok) PvOpenGif();
        else g_pvGifState = 3;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_LBUTTONDOWN: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        POINT p{ x, y };

        if (PtInRect(&PvClose(), p)) { DestroyWindow(hwnd); return 0; }

        for (int i = 0; i < 2; ++i) {
            RECT r = PvTab(i);
            if (PtInRect(&r, p)) {
                g_pvTab = i;
                if (i == 1 && g_pvGifState == 0) PvStartGif();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }

        if (PtInRect(&PvFpsChip(), p) && g_pvTab == 1) {
            if (g_pvGifState == 1) return 0;   // 生成中，等这一轮结束再改
            static const int kFps[4] = { 10, 15, 20, 25 };
            int cur = 1;
            for (int i = 0; i < 4; ++i) if (kFps[i] == g_cfg.recFps) cur = i;
            g_cfg.recFps = kFps[(cur + 1) % 4];
            SaveSettings();
            // 换帧率就重生成
            g_pvMovie.Close();
            if (g_pvGifBmp) { DeleteObject(g_pvGifBmp); g_pvGifBmp = nullptr; g_pvGifBits = nullptr; }
            if (g_pvGifDc) { DeleteDC(g_pvGifDc); g_pvGifDc = nullptr; }
            KillTimer(hwnd, 1);
            g_pvGifState = 0;
            PvStartGif();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        for (int i = 0; i < 6; ++i) {
            RECT r = PvBtnRect(i);
            if (!PtInRect(&r, p)) continue;
            switch (i) {
            case 0:
                if (g_pvTab == 1 && g_pvGifState == 2) {
                    if (!PinGifFile(g_pvGif.c_str()))
                        MessageBoxW(hwnd, L"贴图失败，文件可能已被移动。", L"MinSnap", MB_ICONWARNING);
                }
                break;
            case 1:
                RevealInExplorer(ActivePath());
                break;
            case 2:
                if (g_pvTab == 1 && g_pvGifState != 2) break;
                CopyFileToClipboard(hwnd, ActivePath());
                break;
            case 3:
                PvSaveAs();
                break;
            case 4:
                PvRerecord();
                return 0;
            case 5:
                if (MessageBoxW(hwnd, L"删除这次录制的视频和 GIF？", L"MinSnap",
                                MB_ICONWARNING | MB_YESNO) == IDYES) {
                    DeleteFileW(g_pvMp4.c_str());
                    if (!g_pvGif.empty()) DeleteFileW(g_pvGif.c_str());
                    DestroyWindow(hwnd);
                }
                return 0;
            default:
                break;
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        return 0;
    }

    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { DestroyWindow(hwnd); return 0; }
        if (wp == VK_SPACE) {
            if (g_pvTab == 1 && g_pvGifState == 2) {
                // 暂停 / 继续：直接停定时器
                static bool paused = false;
                paused = !paused;
                if (paused) KillTimer(hwnd, 1);
                else SetTimer(hwnd, 1, 60, nullptr);
            }
            return 0;
        }
        if (wp == VK_RETURN) {
            if (g_pvTab == 1 && g_pvGifState == 2) PinGifFile(g_pvGif.c_str());
            return 0;
        }
        if (wp == 'R' && (GetKeyState(VK_CONTROL) & 0x8000) == 0) { PvRerecord(); return 0; }
        if (wp == 'C' && (GetKeyState(VK_CONTROL) & 0x8000)) {
            CopyFileToClipboard(hwnd, ActivePath());
            return 0;
        }
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, 1);
        PvCloseFiles();
        g_pv = nullptr;
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

void RecPreviewOpen(const std::wstring& mp4, const std::wstring& gif, HBITMAP thumb, int w, int h, int fps)
{
    EnsureFonts();
    if (!g_pv || !IsWindow(g_pv)) {
        static bool cls = false;
        if (!cls) {
            WNDCLASSEXW wc{ sizeof(wc) };
            wc.lpfnWndProc = PvProc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.lpszClassName = L"SSRecPrevWnd";
            RegisterClassExW(&wc);
            cls = true;
        }
        g_pv = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                               L"SSRecPrevWnd", L"MinSnap 录制", WS_POPUP,
                               0, 0, PV_W, PV_H, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!g_pv) return;
        ApplyRoundRegion(g_pv, 12);
    }

    PvCloseFiles();
    g_pvMp4 = mp4;
    g_pvGif = gif;
    g_pvThumb = thumb;
    g_pvThumbW = w;
    g_pvThumbH = h;
    g_pvW = w;
    g_pvH = h;
    g_pvFps = fps;
    g_pvTab = 0;
    g_pvGifState = 0;
    g_pvLastSel = RecLastRect();

    HMONITOR hm = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{ sizeof(mi) };
    if (GetMonitorInfoW(hm, &mi)) {
        int x = mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - PV_W) / 2;
        int y = mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - PV_H) / 2;
        SetWindowPos(g_pv, HWND_TOPMOST, x, y, PV_W, PV_H, SWP_SHOWWINDOW);
    }
    ShowWindow(g_pv, SW_SHOW);
    SetForegroundWindow(g_pv);
    SetFocus(g_pv);
    InvalidateRect(g_pv, nullptr, FALSE);
}

bool RecPreviewVisible()
{
    return g_pv && IsWindow(g_pv) && IsWindowVisible(g_pv);
}

void RecPreviewClose()
{
    if (g_pv && IsWindow(g_pv)) DestroyWindow(g_pv);
}

