// 贴图：把截好的图钉在屏幕上，可拖动、缩放、调透明度
#include "app.h"
#include "ui_internal.h"
#include "rec_internal.h"
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commdlg.h>
#include <algorithm>
#include <cmath>

static const wchar_t* kPinClass = L"SSPinWnd";
static std::vector<HWND> g_pins;

struct PinData {
    HBITMAP bmp = nullptr;
    HDC dc = nullptr;
    void* bits = nullptr;
    int w = 0;
    int h = 0;
    double scale = 1.0;
    BYTE alpha = 255;
    // GIF：只缓存当前一帧，靠定时器换帧
    GifMovie* movie = nullptr;
    std::wstring gifPath;
    bool paused = false;
    bool pendingShow = false;  // 覆盖层还亮着：先建好不出图，等覆盖层关闭那一瞬同步显示
    bool hover = false;      // 悬停时露出播放/暂停角标
    bool trackLeave = false;
    // 纸片阴影（独立窗口，压在贴图下面）
    HWND shadow = nullptr;
    HDC shDc = nullptr;
    HBITMAP shBmp = nullptr;
    int shW = 0;
    int shH = 0;
    int shX = INT_MIN;
    int shY = INT_MIN;
    double shMul = 0.0;
};

static POINT g_dragFrom{};
static RECT g_dragRect{};
static POINT g_pressScreen{};   // 按下时的屏幕坐标，用来区分「单击播放」和「拖走」
static bool g_clickPending = false;

int PinCount() { return (int)g_pins.size(); }

// 贴图存在期间才安装的滚轮钩子：鼠标悬停在贴图上即可缩放，无需先点一下
static HHOOK g_wheelHook = nullptr;
static void ResizeToScale(HWND hwnd, PinData* p, bool keepCenter);

// ---------------- 纸片阴影 ----------------
// 贴图是 layered 窗口，系统只会给它描一圈 4px 的硬边（CS_DROPSHADOW 实测 142→212→252），
// 要"像一张纸压在屏幕上"，得自己开一个阴影窗口垫在下面：整块用 per-pixel alpha
// 画一张模糊过的黑色轮廓，贴图本身把中间盖住，露出来的就是一圈四周渐隐的投影。
static const wchar_t* kShadowClass = L"SSPinShadowWnd";
static const int SH_M = 18;        // 阴影向外扩的像素（也是阴影窗口的留白）
static const int SH_BLUR = 8;      // 模糊半径（三遍方框模糊近似高斯）
static const int SH_DY = 4;        // 阴影整体下移：光线来自上方
static const double SH_ALPHA = 0.46;

static void ShadowSync(HWND pin, PinData* p, bool force);

// 一维方框模糊（滑动窗口累加，O(w*h)）
static void BoxBlur1D(const std::vector<BYTE>& src, std::vector<BYTE>& dst,
                      int w, int h, int r, bool horiz)
{
    int win = r * 2 + 1;
    if (horiz) {
        for (int y = 0; y < h; ++y) {
            const BYTE* s = &src[(size_t)y * w];
            BYTE* d = &dst[(size_t)y * w];
            int acc = 0;
            for (int x = -r; x <= r; ++x) acc += s[std::min(std::max(x, 0), w - 1)];
            for (int x = 0; x < w; ++x) {
                d[x] = (BYTE)(acc / win);
                acc += s[std::min(x + r + 1, w - 1)] - s[std::max(x - r, 0)];
            }
        }
    } else {
        for (int x = 0; x < w; ++x) {
            int acc = 0;
            for (int y = -r; y <= r; ++y) acc += src[(size_t)std::min(std::max(y, 0), h - 1) * w + x];
            for (int y = 0; y < h; ++y) {
                dst[(size_t)y * w + x] = (BYTE)(acc / win);
                acc += src[(size_t)std::min(y + r + 1, h - 1) * w + x] -
                       src[(size_t)std::max(y - r, 0) * w + x];
            }
        }
    }
}

// 把"贴图那么大"的一块矩形模糊成阴影，写进 32bpp 预乘位图
static void ShadowBuild(void* bits, int w, int h, double mul)
{
    if (!bits || w <= 0 || h <= 0) return;
    std::vector<BYTE> a((size_t)w * h, 0);
    int x0 = SH_M, y0 = SH_M;
    int x1 = std::min(w, w - SH_M), y1 = std::min(h, h - SH_M);
    for (int y = y0; y < y1; ++y)
        memset(&a[(size_t)y * w + x0], 255, (size_t)(x1 - x0));

    std::vector<BYTE> t(a.size());
    for (int i = 0; i < 3; ++i) {
        BoxBlur1D(a, t, w, h, SH_BLUR, true);
        BoxBlur1D(t, a, w, h, SH_BLUR, false);
    }

    BYTE* px = (BYTE*)bits;
    for (size_t i = 0, n = (size_t)w * h; i < n; ++i) {
        int al = (int)(a[i] * SH_ALPHA * mul);
        if (al > 255) al = 255;
        px[i * 4 + 0] = 0;   // 预乘黑：RGB 全是 0，只有 alpha 有用
        px[i * 4 + 1] = 0;
        px[i * 4 + 2] = 0;
        px[i * 4 + 3] = (BYTE)al;
    }
}

static LRESULT CALLBACK PinShadowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_ERASEBKGND) return 1;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void EnsureShadowClass()
{
    static bool done = false;
    if (done) return;
    done = true;
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = PinShadowProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kShadowClass;
    RegisterClassExW(&wc);
}

// 位置、尺寸、透明度都跟着贴图走；尺寸或透明度变了才重画位图
static void ShadowSync(HWND pin, PinData* p, bool force)
{
    if (!p || !p->shadow || !IsWindow(p->shadow)) return;
    if (!IsWindow(pin)) return;

    RECT r;
    GetWindowRect(pin, &r);
    int sw = (r.right - r.left) + SH_M * 2;
    int sh = (r.bottom - r.top) + SH_M * 2;
    if (sw < 8 || sh < 8) return;

    double mul = p->alpha / 255.0;
    if (force || !p->shBmp || sw != p->shW || sh != p->shH || std::abs(mul - p->shMul) > 0.01) {
        if (p->shBmp) { DeleteObject(p->shBmp); p->shBmp = nullptr; }
        if (p->shDc) { DeleteDC(p->shDc); p->shDc = nullptr; }

        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = sw;
        bi.bmiHeader.biHeight = -sh;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        p->shBmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!p->shBmp) return;
        p->shDc = CreateCompatibleDC(nullptr);
        SelectObject(p->shDc, p->shBmp);
        ShadowBuild(bits, sw, sh, mul);
        p->shW = sw;
        p->shH = sh;
        p->shMul = mul;
    }

    POINT dst{ r.left - SH_M, r.top - SH_M + SH_DY };
    if (!force && dst.x == p->shX && dst.y == p->shY && p->shW == sw && p->shH == sh) return;
    POINT src{ 0, 0 };
    SIZE sz{ sw, sh };
    BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(p->shadow, nullptr, &dst, &sz, p->shDc, &src, 0, &bf, ULW_ALPHA);
    p->shX = dst.x;
    p->shY = dst.y;
    // 永远紧贴在贴图下面一层（insertAfter = pin 即插到它后面）
    SetWindowPos(p->shadow, pin, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

static void ShadowCreate(HWND pin, PinData* p, bool showNow = true)
{
    EnsureShadowClass();
    // 注意：不能拿贴图当 owner，否则系统会把"被拥有窗口"强制压在 owner 之上，
// 阴影就会盖到贴图内容边上。owner 留空，靠 SetWindowPos(insertAfter=pin) 自己排。
    p->shadow = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
                                kShadowClass, L"", WS_POPUP, 0, 0, SH_M * 2, SH_M * 2,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!p->shadow) {
        LogF("pin shadow create failed");
        return;
    }
    ShadowSync(pin, p, true);
    if (!showNow) return;   // 跟着贴图一起等覆盖层关掉再露
    ShowWindow(p->shadow, SW_SHOWNOACTIVATE);
    ShadowSync(pin, p, true);   // 显示后再压一次 z 序，确保正好在贴图下面一层
}

static void ZoomPin(HWND hwnd, PinData* p, int delta)
{
    double factor = delta > 0 ? 1.1 : 1.0 / 1.1;
    p->scale = std::max(0.2, std::min(8.0, p->scale * factor));
    ResizeToScale(hwnd, p, true);
}

static LRESULT CALLBACK WheelHookProc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && wp == WM_MOUSEWHEEL) {
        MSLLHOOKSTRUCT* ms = (MSLLHOOKSTRUCT*)lp;
        POINT pt = ms->pt;
        for (auto h : g_pins) {
            RECT r;
            if (!IsWindow(h) || !GetWindowRect(h, &r)) continue;
            if (!PtInRect(&r, pt)) continue;
            PinData* p = (PinData*)GetWindowLongPtrW(h, GWLP_USERDATA);
            if (p) {
                ZoomPin(h, p, GET_WHEEL_DELTA_WPARAM(ms->mouseData));
                return 1;  // 吞掉，避免同时滚动下层窗口
            }
        }
    }
    return CallNextHookEx(g_wheelHook, code, wp, lp);
}

static void UpdateHook()
{
    if (!g_pins.empty() && !g_wheelHook) {
        g_wheelHook = SetWindowsHookExW(WH_MOUSE_LL, WheelHookProc, GetModuleHandleW(nullptr), 0);
        LogF("wheel hook installed: %p", g_wheelHook);
    } else if (g_pins.empty() && g_wheelHook) {
        UnhookWindowsHookEx(g_wheelHook);
        g_wheelHook = nullptr;
        LogF("wheel hook removed");
    }
}

static void ResizeToScale(HWND hwnd, PinData* p, bool keepCenter)
{
    int nw = std::max(24, (int)std::lround(p->w * p->scale));
    int nh = std::max(24, (int)std::lround(p->h * p->scale));

    RECT r;
    GetWindowRect(hwnd, &r);
    int x = r.left, y = r.top;
    if (keepCenter) {
        int cx = (r.left + r.right) / 2;
        int cy = (r.top + r.bottom) / 2;
        x = cx - nw / 2;
        y = cy - nh / 2;
    }
    SetWindowPos(hwnd, nullptr, x, y, nw, nh, SWP_NOZORDER | SWP_NOACTIVATE);
    InvalidateRect(hwnd, nullptr, FALSE);
}

static void PinSetAlpha(HWND hwnd, PinData* p, BYTE a)
{
    p->alpha = a;
    SetLayeredWindowAttributes(hwnd, 0, p->alpha, LWA_ALPHA);
    ShadowSync(hwnd, p, false);   // 阴影跟着一起变淡，不然底下一圈黑的会很怪
}

static void PinCopy(HWND hwnd, PinData* p)
{
    if (p->movie && !p->gifPath.empty()) {
        // 动图复制的是文件本身，粘到聊天窗口就是一张会动的图
        size_t cch = p->gifPath.size() + 1;
        SIZE_T bytes = sizeof(DROPFILES) + (cch + 2) * sizeof(wchar_t);
        HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
        if (hg) {
            DROPFILES* df = (DROPFILES*)GlobalLock(hg);
            if (df) {
                df->pFiles = sizeof(DROPFILES);
                df->fWide = TRUE;
                wchar_t* w = (wchar_t*)((BYTE*)df + sizeof(DROPFILES));
                memcpy(w, p->gifPath.c_str(), p->gifPath.size() * sizeof(wchar_t));
                w[p->gifPath.size()] = 0;
                w[p->gifPath.size() + 1] = 0;
                GlobalUnlock(hg);
                if (OpenClipboard(hwnd)) {
                    EmptyClipboard();
                    if (!SetClipboardData(CF_HDROP, hg)) GlobalFree(hg);
                    CloseClipboard();
                } else {
                    GlobalFree(hg);
                }
            }
        }
        LogF("pin copy gif file");
        return;
    }
    CopyBitsToClipboard(p->bits, p->w, p->h, hwnd);
    LogF("pin copy %dx%d", p->w, p->h);
}

// 右下角播放/暂停角标的位置（角标只是视觉，点击整块贴图都能切）
static RECT PinBadgeRect(const RECT& rc)
{
    return RECT{ rc.right - 30, rc.bottom - 30, rc.right - 8, rc.bottom - 8 };
}

// 动图贴图的两个"看得见的控制"：底边 2px 进度条（常显）+ 右下角播放/暂停角标（悬停才出）
static void PinDrawGifChrome(HDC hdc, const RECT& rc, PinData* p)
{
    int frames = p->movie->FrameCount();
    int cur = p->movie->CurIndex();
    const COLORREF kPlay = RGB(47, 111, 237);

    if (frames > 1 && rc.bottom > 6) {
        RECT track{ 0, rc.bottom - 2, rc.right, rc.bottom };
        HBRUSH tb = CreateSolidBrush(RGB(24, 26, 30));
        FillRect(hdc, &track, tb);
        DeleteObject(tb);

        int done = rc.right * (cur + 1) / frames;
        if (done < 2) done = 2;
        if (done > rc.right) done = rc.right;
        RECT fill{ 0, rc.bottom - 2, done, rc.bottom };
        HBRUSH fb = CreateSolidBrush(kPlay);
        FillRect(hdc, &fill, fb);
        DeleteObject(fb);
    }

    if (!p->hover || rc.right < 40 || rc.bottom < 40) return;

    RECT badge = PinBadgeRect(rc);
    {
        Gdiplus::Graphics g(hdc);
        GdiPlusBegin(g);
        Gdiplus::GraphicsPath path;
        RoundPath(path, Gdiplus::RectF((Gdiplus::REAL)badge.left, (Gdiplus::REAL)badge.top,
                                       (Gdiplus::REAL)(badge.right - badge.left),
                                       (Gdiplus::REAL)(badge.bottom - badge.top)), 5.f);
        Gdiplus::SolidBrush bg(Gdiplus::Color(210, 28, 30, 34));
        g.FillPath(&bg, &path);
        Gdiplus::Pen pen(Gdiplus::Color(230, 90, 94, 102), 1.f);
        g.DrawPath(&pen, &path);
    }

    int cx = (badge.left + badge.right) / 2, cy = (badge.top + badge.bottom) / 2;
    HBRUSH wb = CreateSolidBrush(RGB(240, 242, 245));
    if (p->paused) {           // 暂停中 → 显示"播放"
        POINT tri[3] = { { cx - 4, cy - 6 }, { cx - 4, cy + 6 }, { cx + 6, cy } };
        HPEN np = CreatePen(PS_SOLID, 1, RGB(240, 242, 245));
        HGDIOBJ op = SelectObject(hdc, np);
        HGDIOBJ ob = SelectObject(hdc, wb);
        Polygon(hdc, tri, 3);
        SelectObject(hdc, op);
        SelectObject(hdc, ob);
        DeleteObject(np);
    } else {                   // 播放中 → 显示"暂停"
        RECT b1{ cx - 5, cy - 6, cx - 2, cy + 6 };
        RECT b2{ cx + 1, cy - 6, cx + 4, cy + 6 };
        FillRect(hdc, &b1, wb);
        FillRect(hdc, &b2, wb);
    }
    DeleteObject(wb);
}

static void PinDrawGifChrome(HDC hdc, const RECT& rc, PinData* p);

static void PinNextFrame(HWND hwnd, PinData* p)
{
    if (!p->movie || !p->bits || p->paused) return;
    if (!p->movie->Next()) return;
    const BYTE* src = p->movie->Pixels();
    if (!src) return;
    memcpy(p->bits, src, (size_t)p->w * p->h * 4);
    InvalidateRect(hwnd, nullptr, FALSE);
}

// 不透明度四档，菜单 ID 11..14 依次对应
static const BYTE kAlphaSteps[4] = { 255, 191, 128, 64 };

static void ShowPinMenu(HWND hwnd, PinData* p)
{
    HMENU menu = CreatePopupMenu();
    if (p->movie) {
        AppendMenuW(menu, MF_STRING, 3, p->paused ? L"继续播放\tSpace" : L"暂停\tSpace");
        AppendMenuW(menu, MF_STRING, 1, L"复制动图文件\tCtrl+C");
        AppendMenuW(menu, MF_STRING, 2, L"另存为 GIF…");
    } else {
        AppendMenuW(menu, MF_STRING, 1, L"复制\tCtrl+C");
        AppendMenuW(menu, MF_STRING, 2, L"另存为 PNG...");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    HMENU sub = CreatePopupMenu();
    static const wchar_t* kAlphaLabels[4] = { L"100%", L"75%", L"50%", L"25%" };
    int cur = 0;
    for (int i = 0; i < 4; ++i) {
        AppendMenuW(sub, MF_STRING, 11 + i, kAlphaLabels[i]);
        if (p->alpha == kAlphaSteps[i]) cur = i;
    }
    CheckMenuRadioItem(sub, 11, 14, 11 + cur, MF_BYCOMMAND);
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)sub, L"不透明度");

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 21, L"关闭贴图\tEsc");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);

    int cmd = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD, pt.x, pt.y, 0, hwnd, nullptr);

    DestroyMenu(menu);
    PostMessageW(hwnd, WM_NULL, 0, 0);

    if (cmd == 1) PinCopy(hwnd, p);
    else if (cmd == 2) {
        if (p->movie) {
            wchar_t path[MAX_PATH]{};
            OPENFILENAMEW ofn{ sizeof(ofn) };
            ofn.hwndOwner = hwnd;
            ofn.lpstrFilter = L"GIF 动图\0*.gif\0";
            ofn.lpstrFile = path;
            ofn.nMaxFile = MAX_PATH;
            ofn.lpstrDefExt = L"gif";
            ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
            if (GetSaveFileNameW(&ofn)) CopyFileW(p->gifPath.c_str(), path, FALSE);
        } else {
            LogF("pin save %s", SaveBitsAs(p->bits, p->w, p->h) ? "ok" : "cancel/fail");
        }
    }
    else if (cmd == 3 && p->movie) {
        p->paused = !p->paused;
        if (!p->paused) {
            KillTimer(hwnd, 1);
            SetTimer(hwnd, 1, (UINT)std::max(20, p->movie->DelayMs()), nullptr);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        LogF("pin gif %s", p->paused ? "paused" : "playing");
    }
    else if (cmd >= 11 && cmd <= 14) PinSetAlpha(hwnd, p, kAlphaSteps[cmd - 11]);
    else if (cmd == 21) DestroyWindow(hwnd);
}

static LRESULT CALLBACK PinProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    PinData* p = (PinData*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        if (p && p->dc) {
            bool upscale = (p->scale > 1.0);
            SetStretchBltMode(hdc, upscale ? COLORONCOLOR : HALFTONE);
            SetBrushOrgEx(hdc, 0, 0, nullptr);
            StretchBlt(hdc, 0, 0, rc.right, rc.bottom, p->dc, 0, 0, p->w, p->h, SRCCOPY);
            if (p->movie) PinDrawGifChrome(hdc, rc, p);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_LBUTTONDOWN:
        SetFocus(hwnd);
        SetCapture(hwnd);
        g_dragFrom.x = GET_X_LPARAM(lp);
        g_dragFrom.y = GET_Y_LPARAM(lp);
        GetWindowRect(hwnd, &g_dragRect);
        g_pressScreen.x = g_dragRect.left + g_dragFrom.x;
        g_pressScreen.y = g_dragRect.top + g_dragFrom.y;
        g_clickPending = true;
        return 0;

    case WM_MOUSEMOVE:
        if (p && p->movie) {          // 悬停才露出播放/暂停角标
            if (!p->hover) {
                p->hover = true;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            if (!p->trackLeave) {
                TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&tme);
                p->trackLeave = true;
            }
        }
        if (GetCapture() == hwnd) {
            POINT pt;
            GetCursorPos(&pt);
            // 动图贴图：小位移仍是拖拽，几乎没动就当作「点了一下」
            if (g_clickPending &&
                (abs(pt.x - g_pressScreen.x) > 3 || abs(pt.y - g_pressScreen.y) > 3))
                g_clickPending = false;
            int dx = pt.x - (g_dragRect.left + g_dragFrom.x);
            int dy = pt.y - (g_dragRect.top + g_dragFrom.y);
            SetWindowPos(hwnd, g_cfg.pinTopmost ? HWND_TOPMOST : HWND_TOP,
                         g_dragRect.left + dx, g_dragRect.top + dy,
                         0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        }
        return 0;

    case WM_LBUTTONUP:
        if (GetCapture() == hwnd) ReleaseCapture();
        if (g_clickPending && p && p->movie) {   // 单击 GIF 贴图 = 暂停 / 继续
            g_clickPending = false;
            p->paused = !p->paused;
            if (!p->paused) {
                KillTimer(hwnd, 1);
                SetTimer(hwnd, 1, (UINT)std::max(20, p->movie->DelayMs()), nullptr);
            }
            LogF("pin gif click %s", p->paused ? "paused" : "playing");
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        g_clickPending = false;
        return 0;

    case WM_MOUSELEAVE:
        if (p && p->hover) {
            p->hover = false;
            p->trackLeave = false;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_SETCURSOR: {
        // 悬到播放/暂停角标上换成手型，其他位置保持"可拖走"的十字箭头
        if (p && p->movie && LOWORD(lp) == HTCLIENT) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            RECT rc;
            GetClientRect(hwnd, &rc);
            RECT badge = PinBadgeRect(rc);
            if (PtInRect(&badge, pt)) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
        }
        break;   // 交回 DefWindowProc，用窗口类的 SIZEALL
    }

    case WM_LBUTTONDBLCLK:
        DestroyWindow(hwnd);
        return 0;

    case WM_RBUTTONUP:
        if (p) ShowPinMenu(hwnd, p);
        return 0;

    case WM_MOUSEWHEEL: {
        if (!p) return 0;
        ZoomPin(hwnd, p, GET_WHEEL_DELTA_WPARAM(wp));
        return 0;
    }

    case WM_KEYDOWN:
        if (wp == VK_ESCAPE || (wp == 'C' && (GetKeyState(VK_CONTROL) & 0x8000))) {
            if (wp == VK_ESCAPE) DestroyWindow(hwnd);
            else if (p) PinCopy(hwnd, p);
            return 0;
        }
        if (wp == VK_SPACE && p && p->movie) {
            p->paused = !p->paused;
            if (!p->paused) {
                KillTimer(hwnd, 1);
                SetTimer(hwnd, 1, (UINT)std::max(20, p->movie->DelayMs()), nullptr);
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        return 0;

    case WM_WINDOWPOSCHANGED:
        // 拖动/缩放都从这里过，阴影跟着走，不另外挂在 WM_MOVE 上
        if (p) ShadowSync(hwnd, p, false);
        break;

    case WM_TIMER:
        if (wp == 1 && p) {
            PinNextFrame(hwnd, p);
            KillTimer(hwnd, 1);
            int d = p->movie ? p->movie->DelayMs() : 80;
            SetTimer(hwnd, 1, (UINT)std::max(20, d), nullptr);
        }
        return 0;

    case WM_DESTROY: {
        if (p) {
            KillTimer(hwnd, 1);
            if (p->shadow && IsWindow(p->shadow)) DestroyWindow(p->shadow);
            p->shadow = nullptr;
            if (p->shDc) DeleteDC(p->shDc);
            if (p->shBmp) DeleteObject(p->shBmp);
            if (p->dc) DeleteDC(p->dc);
            if (p->bmp) DeleteObject(p->bmp);
            delete p->movie;
            delete p;
        }
        auto it = std::find(g_pins.begin(), g_pins.end(), hwnd);
        if (it != g_pins.end()) g_pins.erase(it);
        UpdateHook();
        HideOrphanToolbar();   // 覆盖层已经关了的话，把可能残留的工具条/色板一起收掉
        LogF("pin closed, remain=%d", (int)g_pins.size());
        return 0;
    }

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void EnsurePinClass()
{
    static bool done = false;
    if (done) return;
    done = true;

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.style = CS_DBLCLKS;   // 阴影自己画了，别再让系统描那圈 4px 硬边
    wc.lpfnWndProc = PinProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_SIZEALL);
    wc.lpszClassName = kPinClass;
    RegisterClassExW(&wc);
}

static bool CreatePinWindow(HBITMAP bmp, void* bits, int w, int h, int x, int y,
                            GifMovie* movie = nullptr, const std::wstring& gifPath = std::wstring(),
                            bool deferShow = false)
{
    EnsurePinClass();
    if (!bmp || w <= 0 || h <= 0) return false;

    PinData* p = new PinData();
    p->bmp = bmp;
    p->bits = bits;
    p->w = w;
    p->h = h;
    p->alpha = (BYTE)g_cfg.pinAlpha;
    p->movie = movie;
    p->gifPath = gifPath;
    p->dc = CreateCompatibleDC(nullptr);
    SelectObject(p->dc, bmp);

    HWND hwnd = CreateWindowExW((g_cfg.pinTopmost ? WS_EX_TOPMOST : 0) | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
                                kPinClass, L"",
                                WS_POPUP, x, y, w, h,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hwnd) {
        DeleteDC(p->dc);
        DeleteObject(bmp);
        delete p;
        return false;
    }

    SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)p);
    SetLayeredWindowAttributes(hwnd, 0, p->alpha, LWA_ALPHA);

    // 覆盖层（截图冻结画面 + 压暗）还亮着时，先只把窗口建好、内容准备好，不出图。
    // 等覆盖层关闭那一个消息里再 Show —— 屏幕上只出现"桌面 + 已经就位的贴图"，
    // 不会先看到"压暗背景上蹦出一个亮方块"再整体变亮那样一闪。
    bool defer = deferShow && g_overlayOpen;
    p->pendingShow = defer;

    ShadowCreate(hwnd, p, !defer);

    if (!defer) {
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        UpdateWindow(hwnd);
    }
    g_pins.push_back(hwnd);
    UpdateHook();

    if (movie) {
        SetTimer(hwnd, 1, (UINT)std::max(20, movie->DelayMs()), nullptr);
        LogF("pin gif %dx%d frames=%d", w, h, movie->FrameCount());
    }
    LogF("pin created at (%d,%d) %dx%d, count=%d", x, y, w, h, (int)g_pins.size());
    return true;
}

bool PinGifFile(const wchar_t* path, POINT at, bool useAt)
{
    if (!path || !path[0]) return false;

    GifMovie* mv = new GifMovie();
    if (!mv->Open(path) || !mv->Next()) {
        delete mv;
        LogF("pin gif: open FAILED %ls", path);
        return false;
    }

    int w = mv->Width(), h = mv->Height();
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        delete mv;
        return false;
    }
    memcpy(bits, mv->Pixels(), (size_t)w * h * 4);

    // 给了位置就原地贴（和截图贴图一致），否则退回光标居中
    POINT pt{};
    if (useAt) pt = at;
    else GetCursorPos(&pt);
    int x = useAt ? pt.x : pt.x - w / 2;
    int y = useAt ? pt.y : pt.y - h / 2;
    RECT vr{};
    vr.left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    vr.top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    vr.right = vr.left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
    vr.bottom = vr.top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (x < vr.left) x = vr.left + 8;
    if (y < vr.top) y = vr.top + 8;
    if (x + w > vr.right) x = vr.right - w - 8;
    if (y + h > vr.bottom) y = vr.bottom - h - 8;

    return CreatePinWindow(bmp, bits, w, h, x, y, mv, path, true);
}

bool PinSelection()
{
    RECT sel = g_hasSel ? g_sel : g_vrect;
    int w = 0, h = 0;
    void* bits = nullptr;
    HBITMAP bmp = ComposeSelection(sel, w, h, &bits);
    if (!bmp) return false;
    return CreatePinWindow(bmp, bits, w, h, sel.left, sel.top, nullptr, std::wstring(), true);
}

// 覆盖层关闭时调用：把"等着的贴图"和覆盖层隐藏放进同一个消息里完成，
// 合成器只呈现最终一帧，不会出现"压暗屏上的亮方块"这个中间态。
void PinShowPending()
{
    for (size_t i = 0; i < g_pins.size(); ++i) {
        HWND h = g_pins[i];
        if (!IsWindow(h)) continue;
        PinData* p = (PinData*)GetWindowLongPtrW(h, GWLP_USERDATA);
        if (!p || !p->pendingShow) continue;
        p->pendingShow = false;

        ShowWindow(h, SW_SHOWNOACTIVATE);
        UpdateWindow(h);
        if (p->shadow && IsWindow(p->shadow)) {
            ShowWindow(p->shadow, SW_SHOWNOACTIVATE);
            ShadowSync(h, p, true);
        }
        RECT r{};
        GetWindowRect(h, &r);
        LogF("pin shown (deferred) at (%ld,%ld) %ldx%ld",
             r.left, r.top, r.right - r.left, r.bottom - r.top);
    }
}

// 剪贴板里若是 CF_DIB(24/32bpp 未压缩)，转成 32bpp 顶朝下 DIB
static HBITMAP DibFromClipboard(int& w, int& h, void** outBits)
{
    if (!OpenClipboard(g_msg)) return nullptr;

    HBITMAP out = nullptr;
    HGLOBAL hg = GetClipboardData(CF_DIB);
    if (hg) {
        BITMAPINFOHEADER* bih = (BITMAPINFOHEADER*)GlobalLock(hg);
        if (bih && bih->biSize >= 40 && bih->biCompression == BI_RGB) {
            int bw = (int)bih->biWidth;
            int bh = abs((int)bih->biHeight);
            int bpp = bih->biBitCount;
            if ((bpp == 24 || bpp == 32) && bw > 0 && bh > 0 && bw <= 16384 && bh <= 16384) {
                const BYTE* src = (const BYTE*)bih + bih->biSize;
                BITMAPINFO bi{};
                bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                bi.bmiHeader.biWidth = bw;
                bi.bmiHeader.biHeight = -bh;
                bi.bmiHeader.biPlanes = 1;
                bi.bmiHeader.biBitCount = 32;
                bi.bmiHeader.biCompression = BI_RGB;

                void* dstBits = nullptr;
                HDC screen = GetDC(nullptr);
                HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &dstBits, nullptr, 0);
                ReleaseDC(nullptr, screen);

                if (dib && dstBits) {
                    int sbpp = bpp / 8;
                    int sstride = ((bw * bpp + 31) / 32) * 4;
                    for (int y = 0; y < bh; ++y) {
                        const BYTE* s = src + (SIZE_T)(bih->biHeight > 0 ? (bh - 1 - y) : y) * sstride;
                        BYTE* d = (BYTE*)dstBits + (SIZE_T)y * bw * 4;
                        for (int x = 0; x < bw; ++x, s += sbpp, d += 4) {
                            d[0] = s[0];
                            d[1] = s[1];
                            d[2] = s[2];
                            d[3] = 255;
                        }
                    }
                    out = dib;
                    w = bw;
                    h = bh;
                    *outBits = dstBits;
                } else if (dib) {
                    DeleteObject(dib);
                }
            }
        }
        if (bih) GlobalUnlock(hg);
    }

    CloseClipboard();
    return out;
}

bool PinFromClipboard()
{
    if (!IsClipboardFormatAvailable(CF_DIB)) {
        LogF("pin from clipboard: no image");
        return false;
    }

    int w = 0, h = 0;
    void* bits = nullptr;
    HBITMAP bmp = DibFromClipboard(w, h, &bits);
    if (!bmp) {
        LogF("pin from clipboard: unsupported format");
        return false;
    }

    POINT pt{};
    GetCursorPos(&pt);
    int x = pt.x - w / 2;
    int y = pt.y - h / 2;
    RECT vr{};
    if (GetSystemMetrics(SM_CMONITORS) > 0) {
        vr.left = GetSystemMetrics(SM_XVIRTUALSCREEN);
        vr.top = GetSystemMetrics(SM_YVIRTUALSCREEN);
        vr.right = vr.left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
        vr.bottom = vr.top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
        if (x < vr.left) x = vr.left + 8;
        if (y < vr.top) y = vr.top + 8;
        if (x + w > vr.right) x = vr.right - w - 8;
        if (y + h > vr.bottom) y = vr.bottom - h - 8;
    }
    return CreatePinWindow(bmp, bits, w, h, x, y);
}

void CloseAllPins()
{
    std::vector<HWND> copy = g_pins;
    for (auto h : copy) {
        if (IsWindow(h)) DestroyWindow(h);
    }
    g_pins.clear();
    UpdateHook();
}

void SetPinsTopmost(bool on)
{
    for (HWND h : g_pins) {
        if (!IsWindow(h)) continue;
        SetWindowPos(h, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        PinData* p = (PinData*)GetWindowLongPtrW(h, GWLP_USERDATA);
        if (p && p->shadow && IsWindow(p->shadow)) {
            SetWindowPos(p->shadow, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            ShadowSync(h, p, false);
        }
    }
    LogF("pins topmost -> %s (%d pin)", on ? "on" : "off", (int)g_pins.size());
}
