// 贴图：把截好的图钉在屏幕上，可拖动、缩放、调透明度
#include "app.h"
#include <windowsx.h>
#include <algorithm>
#include <cmath>

static const wchar_t* kPinClass = L"SSPinWnd";
static std::vector<HWND> g_pins;

struct PinData {
    HBITMAP bmp = nullptr;
    HDC     dc  = nullptr;
    void*   bits = nullptr;
    int     w = 0, h = 0;
    double  scale = 1.0;
    BYTE    alpha = 255;
};

static POINT g_dragFrom{};
static RECT  g_dragRect{};

int PinCount() { return (int)g_pins.size(); }

// 贴图存在期间才安装的滚轮钩子：鼠标悬停在贴图上即可缩放，无需先点一下
static HHOOK g_wheelHook = nullptr;
static void ResizeToScale(HWND hwnd, PinData* p, bool keepCenter);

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
                return 1;   // 吞掉，避免同时滚动下层窗口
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

static void ApplyAlpha(HWND hwnd, PinData* p)
{
    SetLayeredWindowAttributes(hwnd, 0, p->alpha, LWA_ALPHA);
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

static void PinCopy(HWND hwnd, PinData* p)
{
    CopyBitsToClipboard(p->bits, p->w, p->h, hwnd);
    LogF("pin copy %dx%d", p->w, p->h);
}

static void PinSave(HWND hwnd, PinData* p)
{
    bool ok = SaveBitsAs(p->bits, p->w, p->h);
    LogF("pin save %s", ok ? "ok" : "cancel/fail");
}

static void PinSetAlpha(HWND hwnd, PinData* p, BYTE a)
{
    p->alpha = a;
    ApplyAlpha(hwnd, p);
}

static void ShowPinMenu(HWND hwnd, PinData* p)
{
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, 1, L"复制\tCtrl+C");
    AppendMenuW(menu, MF_STRING, 2, L"另存为 PNG...");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    HMENU sub = CreatePopupMenu();
    AppendMenuW(sub, MF_STRING, 11, L"100%");
    AppendMenuW(sub, MF_STRING, 12, L"75%");
    AppendMenuW(sub, MF_STRING, 13, L"50%");
    AppendMenuW(sub, MF_STRING, 14, L"25%");
    CheckMenuRadioItem(sub, 11, 14, p->alpha == 255 ? 11 : p->alpha == 191 ? 12 : p->alpha == 128 ? 13 : 14, MF_BYCOMMAND);
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)sub, L"不透明度");

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 21, L"关闭贴图\tEsc");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);

    int cmd = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD, pt.x, pt.y, 0, hwnd, nullptr);

    DestroyMenu(menu);
    PostMessageW(hwnd, WM_NULL, 0, 0);

    switch (cmd) {
    case 1:  PinCopy(hwnd, p); break;
    case 2:  PinSave(hwnd, p); break;
    case 11: PinSetAlpha(hwnd, p, 255); break;
    case 12: PinSetAlpha(hwnd, p, 191); break;
    case 13: PinSetAlpha(hwnd, p, 128); break;
    case 14: PinSetAlpha(hwnd, p, 64);  break;
    case 21: DestroyWindow(hwnd); break;
    default: break;
    }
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
        }
        HPEN pen = CreatePen(PS_SOLID, 1, RGB(120, 124, 132));
        HGDIOBJ op = SelectObject(hdc, pen);
        HGDIOBJ ob = SelectObject(hdc, GetStockObject(NULL_BRUSH));
        Rectangle(hdc, 0, 0, rc.right, rc.bottom);
        SelectObject(hdc, ob);
        SelectObject(hdc, op);
        DeleteObject(pen);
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
        return 0;

    case WM_MOUSEMOVE:
        if (GetCapture() == hwnd) {
            POINT pt;
            GetCursorPos(&pt);
            int dx = pt.x - (g_dragRect.left + g_dragFrom.x);
            int dy = pt.y - (g_dragRect.top + g_dragFrom.y);
            SetWindowPos(hwnd, g_cfg.pinTopmost ? HWND_TOPMOST : HWND_TOP,
                         g_dragRect.left + dx, g_dragRect.top + dy,
                         0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        }
        return 0;

    case WM_LBUTTONUP:
        if (GetCapture() == hwnd) ReleaseCapture();
        return 0;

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
        return 0;

    case WM_DESTROY: {
        if (p) {
            if (p->dc) DeleteDC(p->dc);
            if (p->bmp) DeleteObject(p->bmp);
            delete p;
        }
        auto it = std::find(g_pins.begin(), g_pins.end(), hwnd);
        if (it != g_pins.end()) g_pins.erase(it);
        UpdateHook();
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
    wc.style         = CS_DBLCLKS;
    wc.lpfnWndProc   = PinProc;
    wc.hInstance     = GetModuleHandleW(nullptr);
    wc.hCursor       = LoadCursorW(nullptr, IDC_SIZEALL);
    wc.lpszClassName = kPinClass;
    RegisterClassExW(&wc);
}

static bool CreatePinWindow(HBITMAP bmp, void* bits, int w, int h, int x, int y)
{
    EnsurePinClass();
    if (!bmp || w <= 0 || h <= 0) return false;

    PinData* p = new PinData();
    p->bmp  = bmp;
    p->bits = bits;
    p->w    = w;
    p->h    = h;
    p->alpha = (BYTE)g_cfg.pinAlpha;
    p->dc   = CreateCompatibleDC(nullptr);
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
    ApplyAlpha(hwnd, p);

    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    UpdateWindow(hwnd);
    g_pins.push_back(hwnd);
    UpdateHook();

    LogF("pin created at (%d,%d) %dx%d, count=%d", x, y, w, h, (int)g_pins.size());
    return true;
}

bool PinSelection()
{
    RECT sel = g_hasSel ? g_sel : g_vrect;
    int w = 0, h = 0;
    void* bits = nullptr;
    HBITMAP bmp = ComposeSelection(sel, w, h, &bits);
    if (!bmp) return false;
    return CreatePinWindow(bmp, bits, w, h, sel.left, sel.top);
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
                bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
                bi.bmiHeader.biWidth       = bw;
                bi.bmiHeader.biHeight      = -bh;
                bi.bmiHeader.biPlanes      = 1;
                bi.bmiHeader.biBitCount    = 32;
                bi.bmiHeader.biCompression = BI_RGB;

                void* dstBits = nullptr;
                HDC screen = GetDC(nullptr);
                HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &dstBits, nullptr, 0);
                ReleaseDC(nullptr, screen);

                if (dib && dstBits) {
                    int sstride = ((bw * bpp + 31) / 32) * 4;
                    for (int y = 0; y < bh; ++y) {
                        const BYTE* s = src + (SIZE_T)(bih->biHeight > 0 ? (bh - 1 - y) : y) * sstride;
                        BYTE* d = (BYTE*)dstBits + (SIZE_T)y * bw * 4;
                        if (bpp == 32) {
                            for (int x = 0; x < bw; ++x) {
                                d[x * 4 + 0] = s[x * 4 + 0];
                                d[x * 4 + 1] = s[x * 4 + 1];
                                d[x * 4 + 2] = s[x * 4 + 2];
                                d[x * 4 + 3] = 255;
                            }
                        } else {
                            for (int x = 0; x < bw; ++x) {
                                d[x * 4 + 0] = s[x * 3 + 0];
                                d[x * 4 + 1] = s[x * 3 + 1];
                                d[x * 4 + 2] = s[x * 3 + 2];
                                d[x * 4 + 3] = 255;
                            }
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
        vr.top  = GetSystemMetrics(SM_YVIRTUALSCREEN);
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
    }
    LogF("pins topmost -> %s (%d pin)", on ? "on" : "off", (int)g_pins.size());
}
