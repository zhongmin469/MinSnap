// GIF 录制（独立功能）：F2 选区 → 工具条「GIF」→ 浮动操作条 → 直接写 GIF89a
// 与视频录制完全解耦：不写 MP4、不做二次转码、不弹独立预览窗。
#include "ui_internal.h"
#include "rec_internal.h"
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commdlg.h>
#include <algorithm>
#include <cstdio>

bool g_gifMode = false;
bool g_gifPendingSel = false;
RECT g_gifSelRect{};

namespace { bool g_bgBaked = false; }  // 覆盖层底图是带压暗抓的，退出 GIF 时要重抓

namespace {

const UINT GTMR_CD = 0x71;    // 倒计时
const UINT GTMR_CAP = 0x72;   // 抓帧节拍
const UINT GTMR_ANIM = 0x73;  // 预览换帧
const UINT GTMR_TIP = 0x74;   // 悬停提示延时
const int GHK_ESC = 0x7A;     // 录制期间临时占用的 Esc（覆盖层已退场，否则收不到键盘）

enum GifPhase { GP_IDLE = 0, GP_COUNT, GP_REC, GP_READY, GP_DONE };
enum { GBI_REC = 1, GBI_PAUSE, GBI_PLAY, GBI_REREC, GBI_FPS, GBI_INFO };

// 参数行与颜色 / 线宽面板同一形态：同一高度、同一套配色与圆角
const int GB_H = 30;
const int GB_BTN = 26;
const int GB_PAD = 4;
const int GB_GAP = 5;
const int kMaxGifMb = 50;

HWND g_wnd = nullptr;   // 隐藏消息窗
HWND g_bar = nullptr;   // 浮动操作条
HWND g_recBorder = nullptr;  // 录制期取景框（画在选区外侧）
GifPhase g_phase = GP_IDLE;

RECT g_backupSel{};     // 录制期间的选区备份
int g_rw = 0, g_rh = 0, g_outW = 0, g_outH = 0;
HBITMAP g_dib = nullptr;
HDC g_mem = nullptr;
void* g_bits = nullptr;
std::vector<BYTE> g_scaled;
GifEncoder g_enc;
std::wstring g_gifPath;
bool g_committed = false;   // 已经进了剪贴板/贴图/另存：删临时文件要谨慎

int g_frames = 0;
int g_fpsTarget = 15;
long long g_t0 = 0, g_lastFrame = 0;
int g_lastDelayCs = 7;
int g_totalCs = 0;   // 各帧延迟之和 = GIF 实际时长
int g_cdLeft = 0;
bool g_autoStopped = false;
bool g_paused = false;        // 录制中暂停：不抓帧，时间轴也不走
long long g_pauseStart = 0;

GifMovie g_movie;
bool g_movieOpen = false;
HBITMAP g_pvBmp = nullptr;
HDC g_pvDc = nullptr;
void* g_pvBits = nullptr;
int g_pvW = 0, g_pvH = 0;
bool g_playing = true;

HFONT g_f14 = nullptr, g_f14b = nullptr, g_f12 = nullptr, g_f13 = nullptr;

void EnsureWindows();
void RecBorderShow();
void RecBorderPrepare();
void RecBorderHide();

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
    g_f13 = MkFont(13, FW_NORMAL);
}

void FillRound(HDC dc, RECT r, int rad, COLORREF c)
{
    Gdiplus::Graphics g(dc);
    GdiPlusBegin(g);
    Gdiplus::GraphicsPath p;
    RoundPath(p, Gdiplus::RectF((Gdiplus::REAL)r.left, (Gdiplus::REAL)r.top,
                                (Gdiplus::REAL)(r.right - r.left),
                                (Gdiplus::REAL)(r.bottom - r.top)), (float)rad);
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

void TextIn(HDC dc, const std::wstring& s, RECT r, COLORREF c, HFONT f, UINT flags)
{
    HGDIOBJ old = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, c);
    DrawTextW(dc, s.c_str(), (int)s.size(), &r, flags);
    SelectObject(dc, old);
}

int TextW(const std::wstring& s, HFONT f)
{
    if (s.empty()) return 0;
    HDC dc = GetDC(nullptr);
    HGDIOBJ o = SelectObject(dc, f);
    SIZE sz{};
    GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &sz);
    SelectObject(dc, o);
    ReleaseDC(nullptr, dc);
    return sz.cx;
}

std::wstring TempGifPath()
{
    wchar_t tmp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp);
    std::wstring dir = std::wstring(tmp) + L"MinSnap";
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    wchar_t name[64];
    swprintf_s(name, L"gif_%llu.gif", (unsigned long long)GetTickCount64());
    return dir + L"\\" + name;
}

// 临时 GIF 会被剪贴板引用（CF_HDROP），不能删；但也不能越攒越多，
// 这里把两天以前的收掉，用户早就不需要了
void SweepOldTemps()
{
    wchar_t tmp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp);
    std::wstring dir = std::wstring(tmp) + L"MinSnap";
    std::wstring pat = dir + L"\\gif_*.gif";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(pat.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER u{ now.dwLowDateTime, now.dwHighDateTime };
    const ULONGLONG limit = 2ULL * 24 * 60 * 60 * 10000000ULL;
    do {
        ULARGE_INTEGER t{ fd.ftLastWriteTime.dwLowDateTime, fd.ftLastWriteTime.dwHighDateTime };
        if (u.QuadPart > t.QuadPart && u.QuadPart - t.QuadPart > limit) {
            std::wstring p = dir + L"\\" + fd.cFileName;
            DeleteFileW(p.c_str());
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

std::wstring SizeText(long long bytes)
{
    wchar_t b[48];
    if (bytes < 1024) swprintf_s(b, L"%lld B", bytes);
    else if (bytes < 1024 * 1024) swprintf_s(b, L"%.0f KB", bytes / 1024.0);
    else swprintf_s(b, L"%.1f MB", bytes / 1048576.0);
    return b;
}

std::wstring TimeText(int cs)
{
    // cs 是百分之一秒：3.16 秒 -> "00:03.1"
    wchar_t b[32];
    if (cs < 0) cs = 0;
    swprintf_s(b, L"%02d:%02d.%d", cs / 6000, (cs / 100) % 60, (cs % 100) / 10);
    return b;
}

// ---------------- 参数行（工具条下面一行） ----------------

enum { GRK_BTN = 0, GRK_CHIP, GRK_TEXT };

struct GBarItem {
    int id = 0;
    int x = 0, w = 0;
    int kind = GRK_BTN;
    int icon = -1;
    bool enabled = true;
    std::wstring label;
    const wchar_t* tip = nullptr;
};

GBarItem g_items[10];
int g_itemN = 0;
int g_barW = 0;
int g_barHover = -1;
bool g_barTrack = false;

void AddItem(int id, int kind, int icon, const std::wstring& label, const wchar_t* tip,
             bool enabled)
{
    if (g_itemN >= 10) return;
    int w = GB_BTN;
    if (kind == GRK_CHIP) w = TextW(label, g_f13) + 16;
    else if (kind == GRK_TEXT) w = TextW(label, g_f12) + 6;

    GBarItem& it = g_items[g_itemN++];
    it.id = id;
    it.x = g_barW;
    it.w = w;
    it.kind = kind;
    it.icon = icon;
    it.enabled = enabled;
    it.label = label;
    it.tip = tip;
    g_barW = it.x + w + GB_GAP;
}

void BarBuild()
{
    EnsureFonts();
    g_itemN = 0;
    g_barW = GB_PAD;
    wchar_t b[64], c[64];

    switch (g_phase) {
    case GP_IDLE: {
        swprintf_s(b, L"%.0f fps", (double)g_fpsTarget);
        AddItem(GBI_REC, GRK_BTN, 17, L"", L"开始录制（Enter）", true);
        AddItem(GBI_FPS, GRK_CHIP, -1, b, L"点击切换 GIF 帧率：10 / 15 / 20 / 25 fps", true);
        break;
    }
    case GP_COUNT: {
        swprintf_s(b, L"%d 秒后开始", g_cdLeft);
        AddItem(GBI_REC, GRK_BTN, 17, L"", nullptr, false);
        AddItem(GBI_INFO, GRK_TEXT, -1, b, nullptr, false);
        break;
    }
    case GP_REC: {
        long long ref = g_paused ? g_pauseStart : (long long)NowMs();
        double sec = (ref - (double)g_t0) / 1000.0;
        double fps = sec > 0.15 ? g_frames / sec : (double)g_fpsTarget;
        swprintf_s(b, L"%.1f fps", fps);
        swprintf_s(c, L"%s · %d 帧", TimeText((int)(sec * 100)).c_str(), g_frames);
        AddItem(GBI_REC, GRK_BTN, 18, L"", L"结束录制，保留这一段（Enter / F2）", true);
        AddItem(GBI_PAUSE, GRK_BTN, g_paused ? 20 : 21, L"",
                g_paused ? L"继续录制（Space）" : L"暂停录制（Space）", true);
        AddItem(GBI_FPS, GRK_CHIP, -1, b, L"实际采集帧率", false);
        AddItem(GBI_INFO, GRK_TEXT, -1, c, nullptr, false);
        break;
    }
    case GP_READY:
    case GP_DONE: {
        double realFps = g_totalCs > 0 ? g_frames * 100.0 / g_totalCs : g_fpsTarget;
        swprintf_s(b, L"%.0f fps · %s · %.1f 秒", realFps,
                   SizeText(g_enc.Bytes()).c_str(), g_totalCs / 100.0);
        AddItem(GBI_PLAY, GRK_BTN, g_playing ? 21 : 20, L"",
                g_playing ? L"暂停预览（Space）" : L"播放预览（Space）", true);
        AddItem(GBI_FPS, GRK_CHIP, -1, b, L"实际帧率 · 体积 · 时长", false);
        AddItem(GBI_REREC, GRK_BTN, 19, L"", L"重新录制，丢掉这一段（R）", true);
        if (g_phase == GP_DONE)
            AddItem(GBI_INFO, GRK_TEXT, -1, L"已复制", nullptr, false);
        break;
    }
    }
}

RECT ItemRect(const GBarItem& it)
{
    if (it.kind == GRK_BTN) {
        int top = (GB_H - GB_BTN) / 2;
        return RECT{ it.x, top, it.x + it.w, top + GB_BTN };
    }
    return RECT{ it.x, 4, it.x + it.w, GB_H - 4 };
}

void PaintBar(HDC hdc, const RECT& rc)
{
    // 底色 / 圆角 / 描边与颜色面板完全一致，看起来就是工具条派生出来的一行
    {
        Gdiplus::Graphics g(hdc);
        GdiPlusBegin(g);
        Gdiplus::SolidBrush bg(ToC(Th().panelBg));
        g.FillRectangle(&bg, 0.0f, 0.0f, (Gdiplus::REAL)rc.right, (Gdiplus::REAL)rc.bottom);
        Gdiplus::RectF r(0.5f, 0.5f, (Gdiplus::REAL)rc.right - 1.0f, (Gdiplus::REAL)rc.bottom - 1.0f);
        Gdiplus::GraphicsPath p;
        RoundPath(p, r, 8.0f);
        g.FillPath(&bg, &p);
        Gdiplus::Pen pen(ToC(Th().panelBorder), 1.0f);
        g.DrawPath(&pen, &p);
    }

    for (int i = 0; i < g_itemN; ++i) {
        const GBarItem& it = g_items[i];
        RECT r = ItemRect(it);
        bool hover = (g_barHover == i && it.enabled);

        if (it.kind == GRK_BTN) {
            if (hover) {
                Gdiplus::Graphics g(hdc);
                GdiPlusBegin(g);
                Gdiplus::GraphicsPath p;
                RoundPath(p, Gdiplus::RectF((Gdiplus::REAL)r.left, (Gdiplus::REAL)r.top,
                                            (Gdiplus::REAL)(r.right - r.left),
                                            (Gdiplus::REAL)(r.bottom - r.top)), 6.0f);
                Gdiplus::SolidBrush pb(ToC(Th().pillHover));
                g.FillPath(&pb, &p);
            }
            DrawTbIcon(hdc, it.icon, (r.left + r.right) / 2, (r.top + r.bottom) / 2,
                       it.enabled ? Th().iconFg : Th().iconDim);
        } else if (it.kind == GRK_CHIP) {
            FillRound(hdc, r, 5, Th().fieldBg);
            StrokeRound(hdc, r, 5, hover ? Th().textDim : Th().fieldBorder);
            TextIn(hdc, it.label, r, it.enabled ? Th().text : Th().textDim, g_f13,
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        } else {
            TextIn(hdc, it.label, r, Th().textDim, g_f12,
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
    }
}

int HitBar(int x, int y)
{
    for (int i = 0; i < g_itemN; ++i) {
        RECT r = ItemRect(g_items[i]);
        if (PtInRect(&r, POINT{ x, y })) return i;
    }
    return -1;
}

void BarPlace();

void BarRelayout()
{
    BarBuild();
    if (!g_bar || !IsWindow(g_bar)) return;
    int w = g_barW - GB_GAP + GB_PAD, h = GB_H;
    BarPlace();
    SetWindowPos(g_bar, HWND_TOPMOST, 0, 0, w, h, SWP_NOMOVE | SWP_NOACTIVATE);
    InvalidateRect(g_bar, nullptr, FALSE);
}

void BarPlace()
{
    if (!g_bar || !IsWindow(g_bar)) return;
    int w = g_barW - GB_GAP + GB_PAD;
    int h = GB_H;

    // 有工具条时就跟在工具条正下方、左边缘对齐（与颜色面板同一套位置规则）；
    // 录制中覆盖层和工具条都退场了，参数行改贴选区下方，始终在抓取区域之外
    RECT tr{};
    bool hasTb = g_toolbar && IsWindow(g_toolbar) && IsWindowVisible(g_toolbar) &&
                 GetWindowRect(g_toolbar, &tr);
    int x, y;
    RECT anchor;
    if (hasTb) {
        x = tr.left;
        y = tr.bottom + 3;
        anchor = tr;
    } else {
        x = (g_sel.left + g_sel.right) / 2 - w / 2;
        y = g_sel.bottom + 12;
        anchor = g_sel;
    }

    HMONITOR hm = MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof(mi) };
    if (GetMonitorInfoW(hm, &mi)) {
        if (y + h > mi.rcMonitor.bottom) {
            y = hasTb ? tr.top - 3 - h : g_sel.top - 12 - h;
        }
        if (y < mi.rcMonitor.top) y = mi.rcMonitor.bottom - h - 8;
        if (x < mi.rcMonitor.left + 4) x = mi.rcMonitor.left + 4;
        if (x + w > mi.rcMonitor.right - 4) x = mi.rcMonitor.right - w - 4;
    }
    // 覆盖层是 topmost 的全屏窗口，单纯改 z 序压不住它（同层 topmost 之间讲先来后到，
    // 覆盖层每帧还会被前台激活顶回去）。工具条那套做法最稳：把参数行挂成覆盖层的
    // 拥有窗口（owner），拥有窗口天然画在 owner 之上
    if (g_overlayOpen && g_activeOverlay && IsWindow(g_activeOverlay)) {
        if (GetWindow(g_bar, GW_OWNER) != g_activeOverlay)
            SetWindowLongPtrW(g_bar, GWLP_HWNDPARENT, (LONG_PTR)g_activeOverlay);
    } else if (GetWindow(g_bar, GW_OWNER)) {
        SetWindowLongPtrW(g_bar, GWLP_HWNDPARENT, 0);  // 录制中脱离覆盖层，独立存在
    }

    // 位置没变就不要重复 SetWindowPos：拖选区时这个函数每帧都会被调，
    // 白挪一次窗口既费时又会让参数行自己抖一下
    RECT cur{};
    if (IsWindowVisible(g_bar) && GetWindowRect(g_bar, &cur) &&
        cur.left == x && cur.top == y && cur.right - cur.left == w && cur.bottom - cur.top == h)
        return;

    SetWindowPos(g_bar, HWND_TOPMOST, x, y, w, h,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOZORDER);
}

// ---------------- 录制引擎 ----------------

void ShowBar(bool show)
{
    EnsureWindows();
    if (!g_bar) return;
    if (show) {
        BarRelayout();
        ShowWindow(g_bar, SW_SHOWNOACTIVATE);
        BarPlace();
    } else {
        ShowWindow(g_bar, SW_HIDE);
    }
}

void FreeCapture()
{
    if (g_mem) { DeleteDC(g_mem); g_mem = nullptr; }
    if (g_dib) { DeleteObject(g_dib); g_dib = nullptr; g_bits = nullptr; }
    g_rw = g_rh = 0;
    g_scaled.clear();
}

void CaptureFrame()
{
    if (!g_mem) return;
    HDC screen = GetDC(nullptr);
    if (screen) {
        BitBlt(g_mem, 0, 0, g_rw, g_rh, screen, g_sel.left, g_sel.top, SRCCOPY | CAPTUREBLT);
        ReleaseDC(nullptr, screen);
    }
    if (g_cfg.recCursor) {
        CURSORINFO ci{ sizeof(ci) };
        if (GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING)) {
            ICONINFO ii{};
            if (GetIconInfo(ci.hCursor, &ii)) {
                int x = ci.ptScreenPos.x - g_sel.left - (int)ii.xHotspot;
                int y = ci.ptScreenPos.y - g_sel.top - (int)ii.yHotspot;
                DrawIconEx(g_mem, x, y, ci.hCursor, 0, 0, 0, nullptr, DI_NORMAL);
                if (ii.hbmMask) DeleteObject(ii.hbmMask);
                if (ii.hbmColor) DeleteObject(ii.hbmColor);
            }
        }
    }
}

bool PrepareCapture()
{
    g_rw = (g_sel.right - g_sel.left) & ~1;
    g_rh = (g_sel.bottom - g_sel.top) & ~1;
    if (g_rw < 16 || g_rh < 16) {
        LogF("gif: region too small %dx%d", g_rw, g_rh);
        return false;
    }

    g_outW = g_rw;
    if (g_cfg.recScale == 0) g_outW = std::min(1280, g_rw);
    else if (g_cfg.recScale > 0 && g_cfg.recScale < 100) g_outW = g_rw * g_cfg.recScale / 100;
    g_outW &= ~1;
    if (g_outW < 16) g_outW = g_rw & ~1;
    g_outH = (int)((long long)g_rh * g_outW / g_rw) & ~1;
    if (g_outH < 16) g_outH = g_rh & ~1;

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = g_rw;
    bi.bmiHeader.biHeight = -g_rh;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    g_dib = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &g_bits, nullptr, 0);
    if (!g_dib) return false;
    g_mem = CreateCompatibleDC(nullptr);
    SelectObject(g_mem, g_dib);

    if (g_outW != g_rw || g_outH != g_rh) g_scaled.assign((size_t)g_outW * g_outH * 4, 0);
    return true;
}

void StopCapture(bool keep);

void UpdateBarNow()
{
    if (!g_bar || !IsWindow(g_bar) || !IsWindowVisible(g_bar)) return;
    BarBuild();
    // 宽度会随时长 / 帧率文字变化，跟着重排一次
    int w = g_barW - GB_GAP + GB_PAD;
    RECT cur{};
    GetWindowRect(g_bar, &cur);
    if (cur.right - cur.left != w) {
        SetWindowPos(g_bar, nullptr, 0, 0, w, GB_H, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        BarPlace();
    }
    InvalidateRect(g_bar, nullptr, FALSE);
}

void OnCapTick()
{
    if (g_phase != GP_REC) return;

    long long now = (long long)NowMs();
    int interval = 1000 / (g_fpsTarget > 0 ? g_fpsTarget : 15);
    if (now - g_lastFrame < interval) return;

    int delayCs = (g_frames == 0) ? (100 / (g_fpsTarget > 0 ? g_fpsTarget : 15))
                                  : (int)((now - g_lastFrame + 5) / 10);
    if (delayCs < 2) delayCs = 2;
    g_lastFrame = now;

    CaptureFrame();
    const BYTE* src = (const BYTE*)g_bits;
    int stride = g_rw * 4;
    if (!g_scaled.empty()) {
        ScaleBgra((const BYTE*)g_bits, g_rw, g_rh, g_scaled.data(), g_outW, g_outH);
        src = g_scaled.data();
        stride = g_outW * 4;
    }
    if (!src || !g_enc.AddFrame(src, stride, delayCs)) {
        LogF("gif: encode failed at frame %d, stop", g_frames);
        StopCapture(true);
        return;
    }
    ++g_frames;
    g_lastDelayCs = delayCs;
    g_totalCs += delayCs;

    double sec = (NowMs() - (double)g_t0) / 1000.0;
    if (sec > g_cfg.recMaxSec) {
        g_autoStopped = true;
        LogF("gif: reach max duration %.0fs, auto stop", sec);
        StopCapture(true);
        return;
    }
    if (g_enc.Bytes() > (long long)kMaxGifMb * 1024 * 1024) {
        g_autoStopped = true;
        LogF("gif: reach max size %dMB, auto stop", kMaxGifMb);
        StopCapture(true);
        return;
    }
    UpdateBarNow();
}

// ---------------- 预览播放 ----------------

void CloseMovie()
{
    if (g_wnd) KillTimer(g_wnd, GTMR_ANIM);
    g_movie.Close();
    g_movieOpen = false;
    if (g_pvDc) { DeleteDC(g_pvDc); g_pvDc = nullptr; }
    if (g_pvBmp) { DeleteObject(g_pvBmp); g_pvBmp = nullptr; g_pvBits = nullptr; }
    g_pvW = g_pvH = 0;
}

bool CopyMovieFrame()
{
    if (!g_movieOpen || !g_pvBits) return false;
    const BYTE* p = g_movie.Pixels();
    if (!p) return false;
    memcpy(g_pvBits, p, (size_t)g_pvW * g_pvH * 4);
    return true;
}

void ArmAnimTimer()
{
    if (!g_wnd) return;
    int d = g_movieOpen ? g_movie.DelayMs() : 80;
    if (d < 20) d = 20;
    SetTimer(g_wnd, GTMR_ANIM, (UINT)d, nullptr);
}

bool OpenMovie()
{
    CloseMovie();
    if (!g_movie.Open(g_gifPath.c_str())) {
        LogF("gif: open preview FAILED");
        return false;
    }
    g_pvW = g_movie.Width();
    g_pvH = g_movie.Height();
    if (g_pvW <= 0 || g_pvH <= 0) return false;

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = g_pvW;
    bi.bmiHeader.biHeight = -g_pvH;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    g_pvBmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &g_pvBits, nullptr, 0);
    if (!g_pvBmp) return false;
    g_pvDc = CreateCompatibleDC(nullptr);
    SelectObject(g_pvDc, g_pvBmp);

    g_movieOpen = true;
    g_playing = true;
    g_movie.Next();   // Open() 只建解码器不解帧：这里先合成第 0 帧，否则首帧是黑块
    CopyMovieFrame();
    ArmAnimTimer();
    LogF("gif: preview %dx%d frames=%d delay=%dms", g_pvW, g_pvH, g_movie.FrameCount(),
         g_movie.DelayMs());
    return true;
}

}  // namespace

// 给覆盖层用：选区移动/缩放、工具条挪位之后，把参数行重新摆到工具条正下方。
// BarPlace 在匿名命名空间里，外面看不见，这里开个口子
void GifBarPlace()
{
    if (!g_gifMode) return;
    if (!g_bar || !IsWindow(g_bar) || !IsWindowVisible(g_bar)) return;
    BarPlace();
}

// 覆盖层把选区让出来给预览帧：x/y/w/h 是屏幕坐标
void GifPreviewPaint(HDC hdc, int x, int y, int w, int h)
{
    if (!g_pvDc || w <= 0 || h <= 0) return;
    SetStretchBltMode(hdc, HALFTONE);
    SetBrushOrgEx(hdc, 0, 0, nullptr);
    StretchBlt(hdc, x, y, w, h, g_pvDc, 0, 0, g_pvW, g_pvH, SRCCOPY);
}

// 预览帧是否已经可用：覆盖层画选区前先问一句，没有帧就走 BlitLit（铺抓屏内容），
// 否则选区里会留下一块没画过的空洞（表现为一帧黑块）。
bool GifPreviewReady()
{
    return g_movieOpen && g_pvDc && g_pvW > 0 && g_pvH > 0;
}

namespace {

void CopyGifToClipboard(const std::wstring& path)
{
    size_t cch = path.size() + 1;
    SIZE_T bytes = sizeof(DROPFILES) + (cch + 2) * sizeof(wchar_t);
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!hg) return;
    DROPFILES* df = (DROPFILES*)GlobalLock(hg);
    if (!df) { GlobalFree(hg); return; }
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    wchar_t* p = (wchar_t*)((BYTE*)df + sizeof(DROPFILES));
    memcpy(p, path.c_str(), path.size() * sizeof(wchar_t));
    p[path.size()] = 0;
    p[path.size() + 1] = 0;
    GlobalUnlock(hg);
    if (!OpenClipboard(g_bar)) { GlobalFree(hg); return; }
    EmptyClipboard();
    if (!SetClipboardData(CF_HDROP, hg)) { CloseClipboard(); GlobalFree(hg); return; }
    CloseClipboard();
}

void AskSaveAs()
{
    if (g_gifPath.empty()) return;

    wchar_t file[MAX_PATH];
    std::wstring base = ExpandNameTemplate(g_cfg.nameTemplate) + L".gif";
    wcsncpy_s(file, base.c_str(), _TRUNCATE);

    std::wstring dir = g_cfg.saveDir.empty() ? DefaultSaveDir() : g_cfg.saveDir;
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);

    OPENFILENAMEW of{ sizeof(of) };
    of.hwndOwner = g_toolbar ? g_toolbar : g_activeOverlay;
    of.lpstrFilter = L"GIF 动图\0*.gif\0所有文件\0*.*\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.lpstrInitialDir = dir.c_str();
    of.lpstrDefExt = L"gif";
    of.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&of)) return;

    if (!CopyFileW(g_gifPath.c_str(), file, FALSE)) {
        LogF("gif: save as FAILED %ls", file);
        MessageBoxW(g_bar, L"保存失败，目标文件可能被占用。", L"MinSnap", MB_ICONWARNING);
        return;
    }
    LogF("gif: saved as %ls", file);
    g_committed = true;
}

void DiscardTemp()
{
    if (!g_gifPath.empty() && !g_committed) DeleteFileW(g_gifPath.c_str());
    g_gifPath.clear();
}

}  // namespace

// ---------------- 状态机 ----------------

namespace {

void BackToOverlay(bool preDim = true);   // 重新打开覆盖层（带选区）

void StartCapture()
{
    RecCountdownHide();
    KillTimer(g_wnd, GTMR_CD);

    if (!PrepareCapture()) {
        LogF("gif: prepare capture FAILED");
        g_phase = GP_IDLE;
        BackToOverlay();
        return;
    }

    g_gifPath = TempGifPath();
    g_fpsTarget = g_cfg.recFps > 0 ? g_cfg.recFps : 15;
    if (!g_enc.Open(g_gifPath.c_str(), g_outW, g_outH, g_cfg.recLoop)) {
        LogF("gif: open file FAILED");
        FreeCapture();
        g_phase = GP_IDLE;
        BackToOverlay();
        return;
    }

    g_frames = 0;
    g_totalCs = 0;
    g_autoStopped = false;
    g_paused = false;
    g_pauseStart = 0;
    g_t0 = (long long)NowMs();
    g_lastFrame = g_t0 - (1000 / g_fpsTarget);
    g_phase = GP_REC;

    ShowBar(true);
    SetTimer(g_wnd, GTMR_CAP, 8, nullptr);
    RegisterHotKey(g_wnd, GHK_ESC, 0, VK_ESCAPE);  // 录制中按 Esc = 丢弃
    LogF("gif: start %dx%d -> %dx%d @%dfps", g_rw, g_rh, g_outW, g_outH, g_fpsTarget);
}

void StopCapture(bool keep)
{
    KillTimer(g_wnd, GTMR_CAP);
    KillTimer(g_wnd, GTMR_CD);
    RecCountdownHide();
    UnregisterHotKey(g_wnd, GHK_ESC);
    g_paused = false;
    g_pauseStart = 0;

    if (g_phase == GP_REC) {
        g_enc.Close();
        LogF("gif: stop frames=%d bytes=%lld", g_frames,
             (long long)g_enc.Bytes());
    }
    FreeCapture();

    if (!keep) {
        DiscardTemp();
        g_phase = GP_IDLE;
        BackToOverlay(true);
        return;
    }

    if (g_frames < 2) {
        LogF("gif: too few frames (%d), discard", g_frames);
        DiscardTemp();
        g_phase = GP_IDLE;
        BackToOverlay(true);
        return;
    }

    g_phase = GP_READY;
    // 先把首帧解出来再回覆盖层：回去的第一次绘制就已经有画面，
    // 不会出现"选区里先是空的、下一帧才出图"的黑块。
    OpenMovie();
    BackToOverlay(true);
    ShowBar(true);
}

// preDim=true：遮罩先不撤，屏幕上亮度全程不变（遮罩已 WDA_EXCLUDEFROMCAPTURE，抓屏拿到的是真实桌面，
//              所以"遮罩还在"只影响观感，不会把压暗录进冻结画面）。
// preDim=false：先撤遮罩再抓屏。留给"必须看到遮罩撤掉之后画面"的场景。
void BackToOverlay(bool preDim)
{
    RECT s = g_sel;
    // 操作条先藏起来，否则会被抓进覆盖层的冻结画面里，露出一块亮色
    if (g_bar) ShowWindow(g_bar, SW_HIDE);
    if (!preDim) RecBorderHide();
    double tHide = NowMs();
    g_gifPendingSel = true;
    g_gifSelRect = s;
    // 遮罩对抓屏隐身了，抓到的永远是干净桌面：不能再告诉覆盖层"底图自带压暗"，
    // 否则关闭时会多做一次去压暗，屏幕整体被提亮 1.78 倍。
    g_capPreDimmed = false;
    OpenOverlay();
    g_bgBaked = g_overlayOpen;
    if (preDim) RecBorderHide();
    LogF("gif: back to overlay %.1fms", NowMs() - tHide);
    g_gifPendingSel = false;
    if (!g_overlayOpen) return;

    g_hasSel = true;
    g_gifMode = true;
    UpdateToolbar();   // 回到截图那套工具条（× √ 贴图 另存 都在原位）
    RefreshOverlays();
    if (g_bar) {
        BarRelayout();
        ShowWindow(g_bar, SW_SHOWNOACTIVATE);
        BarPlace();
    }
}

}  // namespace

void GifEnterMode()
{
    if (!g_overlayOpen || !g_hasSel) return;
    if (g_gifMode) return;
    if (RecBusy()) return;

    EnsureWindows();
    SweepOldTemps();
    g_gifMode = true;
    g_phase = GP_IDLE;
    g_paused = false;
    g_fpsTarget = g_cfg.recFps > 0 ? g_cfg.recFps : 15;
    g_committed = false;
    g_frames = 0;

    // 只留"移动选区"：录制前还能调框，但不会画出标注
    SetTool(T_MOVE);
    UpdateToolbar();   // 工具条常驻：× 取消、√ 完成、贴图、另存 都复用
    if (g_toolbar) InvalidateRect(g_toolbar, nullptr, FALSE);
    RefreshOverlays();
    ShowBar(true);
    LogF("gif: enter mode %ldx%ld", g_sel.right - g_sel.left, g_sel.bottom - g_sel.top);
}

void GifLeaveMode()
{
    if (!g_gifMode) return;
    KillTimer(g_wnd, GTMR_CD);
    KillTimer(g_wnd, GTMR_CAP);
    UnregisterHotKey(g_wnd, GHK_ESC);
    RecCountdownHide();
    RecBorderHide();
    g_enc.Close();
    FreeCapture();
    CloseMovie();
    DiscardTemp();

    g_gifMode = false;
    g_phase = GP_IDLE;
    ShowBar(false);
    // 底图是带压暗抓的（见 BackToOverlay），回到截图模式前必须换回正常亮度，
    // 否则用户接着标注、截图，出来的图会整体发暗。
    // 这里不再"藏起来重新抓一张"（那会让整屏亮 20ms 左右，看起来闪一下），
    // 改成把压暗就地反算回去：屏幕亮度全程不变。
    if (g_overlayOpen && g_bgBaked) {
        g_bgBaked = false;
        if (!OverlayUndimBaked()) OverlayRecaptureBg();   // 兜底：算不出来才退回重新抓屏
    }
    if (g_overlayOpen) {
        UpdateToolbar();
        RefreshOverlays();
    }
    LogF("gif: leave mode");
}

bool GifBusy()
{
    return g_phase == GP_COUNT || g_phase == GP_REC;
}

int GifPhaseId() { return (int)g_phase; }

void GifStart()
{
    if (!g_gifMode) return;

    if (g_phase == GP_REC) { StopCapture(true); return; }
    if (g_phase != GP_IDLE) return;

    if (g_sel.right - g_sel.left < 16 || g_sel.bottom - g_sel.top < 16) return;

    g_backupSel = g_sel;
    g_phase = GP_COUNT;
    g_cdLeft = g_cfg.recCountdown > 0 ? g_cfg.recCountdown : 0;

    // 覆盖层必须先退场，否则会把自己录进去。
    // 顺序很讲究：先把遮罩位图备好 → 遮罩先上屏 → 再收覆盖层。
    // 反过来的话，覆盖层一收，桌面会亮一帧，用户看到的就是"闪一下"；
    // 让遮罩先盖住，最多只是同一帧里两层次暗叠加（下一帧就恢复）。
    RecBorderPrepare();
    RecBorderShow();
    double tPrep = NowMs();
    g_gifMode = false;
    CloseOverlay("gif record start");
    g_gifMode = true;
    LogF("gif: switch close=%.1fms", NowMs() - tPrep);
    RegisterHotKey(g_wnd, GHK_ESC, 0, VK_ESCAPE);  // 倒计时 / 录制中 Esc = 取消

    if (g_cdLeft <= 0) {
        StartCapture();
        return;
    }
    RecCountdownShow(g_sel, g_cdLeft);
    ShowBar(true);
    BarRelayout();
    SetTimer(g_wnd, GTMR_CD, 1000, nullptr);
    LogF("gif: countdown %d", g_cdLeft);
}

void GifStop()
{
    if (g_phase == GP_COUNT) {
        KillTimer(g_wnd, GTMR_CD);
        RecCountdownHide();
        UnregisterHotKey(g_wnd, GHK_ESC);
        g_phase = GP_IDLE;
        BackToOverlay();
        ShowBar(true);
        return;
    }
    if (g_phase == GP_REC) StopCapture(true);
}

void GifRerecord()
{
    if (g_phase != GP_READY && g_phase != GP_DONE) return;
    CloseMovie();
    DiscardTemp();
    g_committed = false;
    g_frames = 0;
    g_totalCs = 0;
    g_phase = GP_IDLE;
    RefreshOverlays();
    ShowBar(true);
    LogF("gif: rerecord");
}

void GifFinish()
{
    if (g_phase != GP_READY && g_phase != GP_DONE) return;
    if (g_gifPath.empty()) return;

    CopyGifToClipboard(g_gifPath.c_str());
    g_committed = true;   // 剪贴板指向这个文件，别再删了
    g_phase = GP_DONE;
    LogF("gif: finish, copied to clipboard %ls", g_gifPath.c_str());
    ShowBar(true);
    RefreshOverlays();
}

// 录制中点一下：暂停 / 继续（时间轴一起停，恢复后整体平移，时长不含暂停）
void GifTogglePause()
{
    if (g_phase != GP_REC) return;
    if (!g_paused) {
        g_paused = true;
        g_pauseStart = (long long)NowMs();
        KillTimer(g_wnd, GTMR_CAP);
        LogF("gif: pause at %d frames", g_frames);
    } else {
        long long d = (long long)NowMs() - g_pauseStart;
        g_t0 += d;
        g_lastFrame += d;
        g_paused = false;
        g_pauseStart = 0;
        SetTimer(g_wnd, GTMR_CAP, 8, nullptr);
        LogF("gif: resume after %lld ms", d);
    }
    ShowBar(true);
}

// × 取消：录制中丢弃、倒计时中收回、其余状态整个退出 GIF 模式
void GifCancel()
{
    if (!g_gifMode) return;
    if (g_phase == GP_REC) StopCapture(false);
    else if (g_phase == GP_COUNT) GifStop();
    else GifLeaveMode();
}

void GifSaveAs()
{
    if (g_phase != GP_READY && g_phase != GP_DONE) return;
    AskSaveAs();
}

void GifCopy()
{
    if (g_gifPath.empty()) return;
    CopyGifToClipboard(g_gifPath.c_str());
    g_committed = true;
    LogF("gif: copy again");
}

void GifPin()
{
    if (g_gifPath.empty()) return;
    // 贴图位置取选区左上角，跟截图贴图走同一条路：贴图和选区的地面重合，视觉上不跳
    POINT at{ g_sel.left, g_sel.top };
    if (!PinGifFile(g_gifPath.c_str(), at, g_hasSel)) {
        MessageBoxW(g_toolbar, L"贴图失败，文件可能已被移动。", L"MinSnap", MB_ICONWARNING);
        return;
    }
    g_committed = true;
    LogF("gif: pinned at (%ld,%ld)", at.x, at.y);
    PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"after gif pin");
}

void GifTogglePlay()
{
    if (!g_movieOpen) return;
    g_playing = !g_playing;
    ShowBar(true);
    LogF("gif: preview %s", g_playing ? "play" : "pause");
}

void GifOverlayClick()
{
    if (!g_gifMode) return;
    if (g_phase == GP_READY || g_phase == GP_DONE) GifTogglePlay();
}

void GifOnOverlayClosed()
{
    // 覆盖层要销毁时先摘掉 owner 关系，否则 owned 窗口会被一起销毁
    if (g_bar && IsWindow(g_bar) && GetWindow(g_bar, GW_OWNER))
        SetWindowLongPtrW(g_bar, GWLP_HWNDPARENT, 0);
    if (!g_gifMode) return;
    KillTimer(g_wnd, GTMR_CD);
    KillTimer(g_wnd, GTMR_CAP);
    UnregisterHotKey(g_wnd, GHK_ESC);
    RecCountdownHide();
    g_enc.Close();
    FreeCapture();
    CloseMovie();
    ShowBar(false);
    g_gifMode = false;
    g_phase = GP_IDLE;
    g_bgBaked = false;   // 覆盖层都要销毁了，底图状态跟着作废
}

void GifShutdown()
{
    KillTimer(g_wnd, GTMR_CD);
    KillTimer(g_wnd, GTMR_CAP);
    KillTimer(g_wnd, GTMR_ANIM);
    UnregisterHotKey(g_wnd, GHK_ESC);
    g_enc.Close();
    FreeCapture();
    CloseMovie();
    DiscardTemp();
    if (g_bar && IsWindow(g_bar)) DestroyWindow(g_bar);
    g_bar = nullptr;
    if (g_recBorder && IsWindow(g_recBorder)) DestroyWindow(g_recBorder);
    g_recBorder = nullptr;
    if (g_wnd && IsWindow(g_wnd)) DestroyWindow(g_wnd);
    g_wnd = nullptr;
}

// ---------------- 操作条窗口 ----------------

namespace {

void BarAction(int id)
{
    switch (id) {
    case GBI_REC:
        GifStart();
        break;
    case GBI_PAUSE:
        GifTogglePause();
        break;
    case GBI_FPS: {
        if (g_phase != GP_IDLE) break;
        static const int kFps[4] = { 10, 15, 20, 25 };
        int cur = 1;
        for (int i = 0; i < 4; ++i) if (kFps[i] == g_cfg.recFps) cur = i;
        g_cfg.recFps = kFps[(cur + 1) % 4];
        g_fpsTarget = g_cfg.recFps;
        SaveSettings();
        BarRelayout();
        break;
    }
    case GBI_REREC:
        GifRerecord();
        break;
    case GBI_PLAY:
        GifTogglePlay();
        break;
    default:
        break;
    }
}

void ShowItemTip(int i)
{
    if (i < 0 || i >= g_itemN) return;
    const GBarItem& it = g_items[i];
    if (!it.tip || !it.tip[0] || !it.enabled) return;
    RECT wr{};
    GetWindowRect(g_bar, &wr);
    RECT r = ItemRect(it);
    r.left += wr.left;
    r.right += wr.left;
    r.top += wr.top;
    r.bottom += wr.top;
    ShowTipAt(it.tip, r, true);
}

LRESULT CALLBACK BarProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        PaintBuffered(hdc, rc.right, rc.bottom, [&](HDC mem) { PaintBar(mem, rc); });
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_CREATE:
    case WM_SIZE:
        ApplyRoundRegion(hwnd, 8);   // 与颜色面板同一半径
        return 0;

    case WM_MOUSEMOVE: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        int i = HitBar(x, y);
        if (i != g_barHover) {
            g_barHover = i;
            InvalidateRect(hwnd, nullptr, FALSE);
            KillTimer(hwnd, GTMR_TIP);
            HideTip();
            if (i >= 0 && g_items[i].enabled && g_items[i].tip) SetTimer(hwnd, GTMR_TIP, kTipDelay, nullptr);
        }
        if (!g_barTrack) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            g_barTrack = true;
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_barTrack = false;
        g_barHover = -1;
        KillTimer(hwnd, GTMR_TIP);
        HideTip();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_TIMER:
        if (wp == GTMR_TIP) {
            KillTimer(hwnd, GTMR_TIP);
            ShowItemTip(g_barHover);
        }
        return 0;

    case WM_LBUTTONDOWN: {
        KillTimer(hwnd, GTMR_TIP);
        HideTip();
        int i = HitBar(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (i >= 0 && g_items[i].enabled) BarAction(g_items[i].id);
        if (g_activeOverlay && IsWindow(g_activeOverlay)) SetFocus(g_activeOverlay);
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

LRESULT CALLBACK GifWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_HOTKEY:
        if (wp == GHK_ESC) { GifCancel(); return 0; }  // 录制中 Esc = 丢弃这段
        return 0;
    case WM_TIMER:
        if (wp == GTMR_CD) {
            --g_cdLeft;
            if (g_cdLeft > 0) {
                RecCountdownShow(g_sel, g_cdLeft);
                UpdateBarNow();
            } else {
                StartCapture();
            }
            return 0;
        }
        if (wp == GTMR_CAP) { OnCapTick(); return 0; }
        if (wp == GTMR_ANIM) {
            if (g_playing && g_movieOpen) {
                if (g_movie.Next()) {
                    CopyMovieFrame();
                    if (g_overlayOpen && g_hasSel) InvalidateVirt(g_sel);
                }
            }
            ArmAnimTimer();
            return 0;
        }
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------- 录制遮罩 ----------------
// 录制期间覆盖层已经退场，但用户仍然要看到「正在录哪一块」，而且视觉上要和截图一致：
// 选区外压暗 + 选区外沿亮边。所以另开一层「带洞的遮罩」：
//   · 整块显示器铺 112/255 的黑（与截图 kDimKeep 同一口径）
//   · 选区那块 alpha 归零（完全抠空）
//   · 选区外沿 3px 描边（1px 深色 + 2px 白），全部落在选区外侧
// 全部用 UpdateLayeredWindow 逐像素 alpha，窗口点击穿透，既不挡操作也不会被录进 GIF。
const int RB_T = 3;
const int RB_ALPHA = 112;
RECT g_maskMon{};   // 遮罩覆盖的显示器（Prepare 时算好，Show 时只搬窗口）

LRESULT CALLBACK RecBorderProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void RecBorderShow()
{
    if (!g_recBorder) return;
    // 让遮罩对"抓屏 API"隐身：屏幕上照常看到压暗 + 白边，但 BitBlt/CAPTUREBLT 拿到的是
    // 遮罩底下真实的桌面。否则遮罩的透明洞会被抓成纯黑，压暗区也会被录进 GIF。
    // （WDA_EXCLUDEFROMCAPTURE = 0x11，Win10 2004+）
    SetWindowDisplayAffinity(g_recBorder, 0x00000011);
    SetWindowPos(g_recBorder, HWND_TOPMOST, g_maskMon.left, g_maskMon.top,
                 g_maskMon.right - g_maskMon.left, g_maskMon.bottom - g_maskMon.top,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);

    // 参数行也是 topmost，遮罩刚置顶会盖住它，重新抬一次
    if (g_bar && IsWindow(g_bar) && IsWindowVisible(g_bar))
        SetWindowPos(g_bar, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

// 只做"画好位图并塞进图层"，不显示；调用方决定什么时候 Show
void RecBorderPrepare()
{
    EnsureWindows();
    if (!g_recBorder) return;

    HMONITOR hm = MonitorFromRect(&g_sel, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof(mi) };
    if (!GetMonitorInfoW(hm, &mi)) return;
    RECT mon = mi.rcMonitor;
    int w = mon.right - mon.left, h = mon.bottom - mon.top;
    if (w <= 0 || h <= 0 || (long long)w * h > 20000000LL) return;  // 超大桌面不做，宁可不显示

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;   // 顶朝下
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib || !bits) {
        if (dib) DeleteObject(dib);
        return;
    }
    BYTE* px = (BYTE*)bits;

    // 整屏半透明黑（预乘：RGB 0 + A 112）
    for (size_t i = 0, n = (size_t)w * h; i < n; ++i) {
        px[i * 4 + 0] = 0;
        px[i * 4 + 1] = 0;
        px[i * 4 + 2] = 0;
        px[i * 4 + 3] = RB_ALPHA;
    }

    int l = g_sel.left - mon.left, t = g_sel.top - mon.top;
    int r = g_sel.right - mon.left, b = g_sel.bottom - mon.top;
    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (r > w) r = w;
    if (b > h) b = h;
    if (r <= l || b <= t) {
        DeleteObject(dib);
        return;
    }

    // 选区抠空（alpha 0 = 完全透过去）。
    // 注意 ULW_ALPHA 用的是**预乘** alpha：A=0 时 RGB 必须也是 0，否则屏幕上会加成"内容画两遍"（发白）。
    // 抓屏那边靠 WDA_EXCLUDEFROMCAPTURE 把整块遮罩排除掉，不靠这里的 RGB 兜底。
    for (int y = t; y < b; ++y) memset(px + ((size_t)y * w + l) * 4, 0, (size_t)(r - l) * 4);

    auto putPx = [&](int x, int y, BYTE v, BYTE a) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        BYTE* q = px + ((size_t)y * w + x) * 4;
        q[0] = v;
        q[1] = v;
        q[2] = v;
        q[3] = a;
    };
    for (int d = 1; d <= RB_T; ++d) {
        BYTE v = (d == RB_T) ? 20 : 255;   // 最外圈压深，里两圈白
        int y0 = t - d, y1 = b + d - 1, x0 = l - d, x1 = r + d - 1;
        for (int x = x0; x <= x1; ++x) {
            putPx(x, y0, v, 255);
            putPx(x, y1, v, 255);
        }
        for (int y = y0; y <= y1; ++y) {
            putPx(x0, y, v, 255);
            putPx(x1, y, v, 255);
        }
    }

    HDC sdc = GetDC(nullptr);
    HDC mdc = CreateCompatibleDC(sdc);
    HGDIOBJ oldBmp = SelectObject(mdc, dib);

    POINT dst{ mon.left, mon.top };
    POINT src{ 0, 0 };
    SIZE sz{ w, h };
    BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(g_recBorder, sdc, &dst, &sz, mdc, &src, 0, &bf, ULW_ALPHA);

    SelectObject(mdc, oldBmp);
    DeleteDC(mdc);
    ReleaseDC(nullptr, sdc);
    DeleteObject(dib);

    g_maskMon = mon;
}

void RecBorderHide()
{
    if (g_recBorder) ShowWindow(g_recBorder, SW_HIDE);
}

void EnsureWindows()
{
    if (!g_wnd) {
        static bool cls = false;
        if (!cls) {
            WNDCLASSEXW wc{ sizeof(wc) };
            wc.lpfnWndProc = GifWndProc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"SSGifWnd";
            RegisterClassExW(&wc);
            cls = true;
        }
        g_wnd = CreateWindowExW(0, L"SSGifWnd", L"", 0, 0, 0, 0, 0,
                                HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    }
    if (!g_bar) {
        static bool cls2 = false;
        if (!cls2) {
            WNDCLASSEXW wc{ sizeof(wc) };
            wc.lpfnWndProc = BarProc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.lpszClassName = L"SSGifRowWnd";
            RegisterClassExW(&wc);
            cls2 = true;
        }
        g_bar = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                L"SSGifRowWnd", L"", WS_POPUP, 0, 0, 160, GB_H,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    }
    if (!g_recBorder) {
        static bool cls3 = false;
        if (!cls3) {
            WNDCLASSEXW wc{ sizeof(wc) };
            wc.lpfnWndProc = RecBorderProc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"SSGifRecWnd";
            RegisterClassExW(&wc);
            cls3 = true;
        }
        g_recBorder = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
                                          WS_EX_LAYERED | WS_EX_TRANSPARENT,
                                      L"SSGifRecWnd", L"", WS_POPUP, 0, 0, 10, 10,
                                      nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    }
}

}  // namespace

void GifEnsureWindows() { EnsureWindows(); }