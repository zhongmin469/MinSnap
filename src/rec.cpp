// 录制会话：倒计时 → BitBlt 抓帧 → H.264 落盘 → 停止后交给预览
// 视频边录边编码；GIF 是停止后从 MP4 抽帧转的，所以录制阶段只有一条采集路径。
#include "app.h"
#include "rec_internal.h"
#include <shlobj.h>
#include <cstdio>
#include <thread>

bool g_recMode = false;

namespace {

enum {
    RS_IDLE = 0,
    RS_COUNTDOWN,
    RS_SETTLE,   // 倒计时结束到首帧之间静置一下，避免录到残影
    RS_REC,
    RS_PAUSED,
    RS_DONE
};

const UINT TMR_TICK = 0x51;
const UINT TMR_SEC = 0x52;
const UINT TMR_SETTLE = 0x53;
const int HK_PAUSE = 3;
const UINT WM_GIF_DONE = WM_APP + 31;

HWND g_wnd = nullptr;
int g_state = RS_IDLE;
RECT g_rr{};
int g_rw = 0, g_rh = 0;
HBITMAP g_dib = nullptr;
HDC g_mem = nullptr;
void* g_bits = nullptr;
VideoWriter* g_vw = nullptr;
std::wstring g_tmpMp4, g_mp4Path, g_gifPath;
int g_frames = 0;
long long g_t0 = 0;
long long g_lastFrame = 0;
long long g_pauseStart = 0;
int g_countdown = 0;
bool g_hkPause = false;
volatile long g_gifCancel = 0;
bool g_gifBusy = false;
int g_ctlTick = 0;

std::wstring MakePath(const wchar_t* ext)
{
    std::wstring dir = g_cfg.saveDir.empty() ? DefaultSaveDir() : g_cfg.saveDir;
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);

    std::wstring base = ExpandNameTemplate(g_cfg.nameTemplate);
    std::wstring path = dir + L"\\" + base + ext;
    for (int n = 2; n < 1000; ++n) {
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) break;
        wchar_t suffix[16];
        swprintf_s(suffix, L"_%d", n);
        path = dir + L"\\" + base + suffix + ext;
    }
    return path;
}

std::wstring TempMp4Path()
{
    wchar_t tmp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp);
    std::wstring dir = std::wstring(tmp) + L"MinSnap";
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    wchar_t name[64];
    swprintf_s(name, L"rec_%llu.mp4", (unsigned long long)GetTickCount64());
    return dir + L"\\" + name;
}

void FreeCapture()
{
    if (g_mem) { DeleteDC(g_mem); g_mem = nullptr; }
    if (g_dib) { DeleteObject(g_dib); g_dib = nullptr; g_bits = nullptr; }
    g_rw = g_rh = 0;
}

void CaptureFrame()
{
    if (!g_mem) return;
    HDC screen = GetDC(nullptr);
    if (screen) {
        BitBlt(g_mem, 0, 0, g_rw, g_rh, screen, g_rr.left, g_rr.top, SRCCOPY | CAPTUREBLT);
        ReleaseDC(nullptr, screen);
    }

    if (!g_cfg.recCursor) return;
    CURSORINFO ci{ sizeof(ci) };
    if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING)) return;
    ICONINFO ii{};
    if (!GetIconInfo(ci.hCursor, &ii)) return;
    int x = ci.ptScreenPos.x - g_rr.left - (int)ii.xHotspot;
    int y = ci.ptScreenPos.y - g_rr.top - (int)ii.yHotspot;
    DrawIconEx(g_mem, x, y, ci.hCursor, 0, 0, 0, nullptr, DI_NORMAL);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
}

bool StartCapture()
{
    g_rw = (g_rr.right - g_rr.left) & ~1;
    g_rh = (g_rr.bottom - g_rr.top) & ~1;
    if (g_rw < 16 || g_rh < 16) {
        LogF("rec: region too small %dx%d", g_rw, g_rh);
        return false;
    }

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

    g_tmpMp4 = TempMp4Path();
    long long px = (long long)g_rw * g_rh * g_cfg.recCapFps;
    int bitrate = (int)(px * 22 / 100);   // 每像素约 0.22 bit/帧，1080p30 约 13 Mbps
    if (bitrate < 2000000) bitrate = 2000000;
    if (bitrate > 40000000) bitrate = 40000000;

    g_vw = new VideoWriter();
    if (!g_vw->Open(g_tmpMp4.c_str(), g_rw, g_rh, g_cfg.recCapFps, bitrate)) {
        delete g_vw;
        g_vw = nullptr;
        FreeCapture();
        return false;
    }

    g_frames = 0;
    g_t0 = NowMs();
    g_lastFrame = g_t0;
    g_ctlTick = 0;
    g_state = RS_REC;

    // 暂停热键：主选 Ctrl+Alt+P，被占用时依次回退（很多输入法/IDE 会占用前者）
    g_hkPause = false;
    const struct { UINT mod; UINT vk; const char* name; } kPauseKeys[] = {
        { MOD_CONTROL | MOD_ALT,   'P', "Ctrl+Alt+P" },
        { MOD_CONTROL | MOD_SHIFT, 'P', "Ctrl+Shift+P" },
        { MOD_CONTROL | MOD_ALT,   'R', "Ctrl+Alt+R" },
    };
    for (const auto& k : kPauseKeys) {
        if (RegisterHotKey(g_wnd, HK_PAUSE, k.mod, k.vk)) {
            g_hkPause = true;
            LogF("rec: pause hotkey %s", k.name);
            break;
        }
        LogF("rec: pause hotkey %s unavailable", k.name);
    }

    RecCtlShow(g_rr);
    SetTimer(g_wnd, TMR_TICK, 10, nullptr);
    LogF("rec: start %dx%d @%dfps", g_rw, g_rh, g_cfg.recCapFps);
    return true;
}

void FinishAndPreview(bool keep);

void StopCapture(bool keep)
{
    KillTimer(g_wnd, TMR_TICK);
    KillTimer(g_wnd, TMR_SEC);
    KillTimer(g_wnd, TMR_SETTLE);
    if (g_hkPause) { UnregisterHotKey(g_wnd, HK_PAUSE); g_hkPause = false; }
    RecCtlHide();

    int frames = g_frames;
    if (g_vw) {
        g_vw->Close();
        delete g_vw;
        g_vw = nullptr;
    }

    // 留一张首帧缩略图给预览窗（预览用真实文件，但缩略图省一次解码）
    HBITMAP thumb = nullptr;
    if (g_bits && g_rw > 0 && g_rh > 0) {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = g_rw;
        bi.bmiHeader.biHeight = -g_rh;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* tb = nullptr;
        thumb = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &tb, nullptr, 0);
        if (thumb && tb) memcpy(tb, g_bits, (size_t)g_rw * g_rh * 4);
        else if (thumb) { DeleteObject(thumb); thumb = nullptr; }
    }

    int w = g_rw, h = g_rh;
    FreeCapture();
    g_state = RS_DONE;

    if (!keep) {
        DeleteFileW(g_tmpMp4.c_str());
        g_tmpMp4.clear();
        if (thumb) DeleteObject(thumb);
        g_state = RS_IDLE;
        LogF("rec: discarded");
        return;
    }

    g_mp4Path = MakePath(L".mp4");
    g_gifPath = g_mp4Path.substr(0, g_mp4Path.size() - 4) + L".gif";

    if (!MoveFileExW(g_tmpMp4.c_str(), g_mp4Path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        if (!CopyFileW(g_tmpMp4.c_str(), g_mp4Path.c_str(), FALSE)) {
            LogF("rec: move mp4 FAILED");
            if (thumb) DeleteObject(thumb);
            g_state = RS_IDLE;
            return;
        }
        DeleteFileW(g_tmpMp4.c_str());
    }
    g_tmpMp4.clear();

    LogF("rec: saved %ls (%d frames)", g_mp4Path.c_str(), frames);
    if (g_cfg.recAfter) RecPreviewOpen(g_mp4Path, g_gifPath, thumb, w, h, g_cfg.recCapFps);
    else if (thumb) DeleteObject(thumb);
}

void StopAndReset()
{
    if (g_state == RS_COUNTDOWN || g_state == RS_SETTLE) {
        KillTimer(g_wnd, TMR_SEC);
        KillTimer(g_wnd, TMR_SETTLE);
        RecCountdownHide();
        g_state = RS_IDLE;
        return;
    }
    if (g_state == RS_REC || g_state == RS_PAUSED) StopCapture(true);
}

LRESULT CALLBACK RecProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_TIMER:
        if (wp == TMR_SEC) {
            --g_countdown;
            if (g_countdown > 0) {
                RecCountdownShow(g_rr, g_countdown);
            } else {
                KillTimer(hwnd, TMR_SEC);
                RecCountdownHide();
                g_state = RS_SETTLE;
                SetTimer(hwnd, TMR_SETTLE, 120, nullptr);
            }
            return 0;
        }
        if (wp == TMR_SETTLE) {
            KillTimer(hwnd, TMR_SETTLE);
            if (!StartCapture()) {
                g_state = RS_IDLE;
                MessageBoxW(nullptr, L"录制启动失败：可能是系统缺少 H.264 编码器（Windows N 版需要安装 Media Feature Pack）。",
                            L"MinSnap 录制", MB_ICONWARNING | MB_OK);
            }
            return 0;
        }
        if (wp == TMR_TICK) {
            if (g_state != RS_REC) return 0;
            long long now = (long long)NowMs();
            long long interval = 1000 / (g_cfg.recCapFps > 0 ? g_cfg.recCapFps : 30);
            if (now - g_lastFrame < interval) return 0;
            g_lastFrame = now;

            CaptureFrame();
            long long timeNs = (long long)g_frames * 1000000000LL / g_cfg.recCapFps;
            long long durNs = 1000000000LL / g_cfg.recCapFps;
            if (g_vw && !g_vw->Write((const BYTE*)g_bits, g_rw * 4, timeNs, durNs)) {
                StopCapture(true);   // 编码器中途拒绝：把已录的保住
                return 0;
            }
            ++g_frames;

            if ((g_frames % 6) == 0) {
                int elapsed = (int)(now - g_t0);
                double mb = 0;
                HANDLE f = CreateFileW(g_tmpMp4.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                       nullptr, OPEN_EXISTING, 0, nullptr);
                if (f != INVALID_HANDLE_VALUE) {
                    LARGE_INTEGER sz{};
                    if (GetFileSizeEx(f, &sz)) mb = (double)sz.QuadPart / (1024.0 * 1024.0);
                    CloseHandle(f);
                }
                RecCtlUpdate(elapsed / 10, g_frames, mb, false);

                bool tooLong = g_cfg.recMaxSec > 0 && elapsed >= g_cfg.recMaxSec * 1000;
                bool tooBig = g_cfg.recMaxMb > 0 && mb >= g_cfg.recMaxMb;
                if (tooLong || tooBig) {
                    LogF("rec: hit %s limit", tooLong ? "time" : "size");
                    StopCapture(true);
                }
            }
            return 0;
        }
        return 0;

    case WM_HOTKEY:
        if (wp == HK_PAUSE) { RecTogglePause(); return 0; }
        return 0;

    case WM_GIF_DONE:
        g_gifBusy = false;
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void EnsureWnd()
{
    if (g_wnd && IsWindow(g_wnd)) return;

    static bool cls = false;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!cls) {
        WNDCLASSEXW wc{ sizeof(wc) };
        wc.lpfnWndProc = RecProc;
        wc.hInstance = inst;
        wc.lpszClassName = L"SSRecWnd";
        RegisterClassExW(&wc);
        cls = true;
    }
    g_wnd = CreateWindowExW(0, L"SSRecWnd", L"", 0, 0, 0, 0, 0,
                            HWND_MESSAGE, nullptr, inst, nullptr);
}

}  // namespace

void RecEnterMode()
{
    if (!g_overlayOpen || !g_hasSel) return;
    g_recMode = true;
    SetTool(T_NONE);
    UpdateToolbar();
    RefreshOverlays();
    LogF("rec: enter mode %ldx%ld", g_sel.right - g_sel.left, g_sel.bottom - g_sel.top);
}

void RecLeaveMode()
{
    if (!g_recMode) return;
    g_recMode = false;
    UpdateToolbar();
    RefreshOverlays();
}

void RecStartCountdown()
{
    if (g_state != RS_IDLE || !g_hasSel) return;

    g_rr = g_sel;
    HMONITOR hm = MonitorFromRect(&g_rr, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof(mi) };
    if (GetMonitorInfoW(hm, &mi)) IntersectRect(&g_rr, &g_rr, &mi.rcMonitor);

    g_recMode = false;
    CloseOverlay("start record");
    EnsureWnd();

    g_countdown = g_cfg.recCountdown > 0 ? g_cfg.recCountdown : 0;
    g_state = RS_COUNTDOWN;
    if (g_countdown > 0) {
        RecCountdownShow(g_rr, g_countdown);
        SetTimer(g_wnd, TMR_SEC, 1000, nullptr);
    } else {
        g_state = RS_SETTLE;
        SetTimer(g_wnd, TMR_SETTLE, 120, nullptr);
    }
    LogF("rec: countdown %d at (%ld,%ld) %ldx%ld", g_countdown, g_rr.left, g_rr.top,
         g_rr.right - g_rr.left, g_rr.bottom - g_rr.top);
}

void RecCancelCountdown()
{
    if (g_state != RS_COUNTDOWN) return;
    KillTimer(g_wnd, TMR_SEC);
    RecCountdownHide();
    g_state = RS_IDLE;
}

bool RecBusy()
{
    return g_state == RS_COUNTDOWN || g_state == RS_SETTLE ||
           g_state == RS_REC || g_state == RS_PAUSED;
}

bool RecCapturing()
{
    return g_state == RS_REC || g_state == RS_PAUSED;
}

void RecTogglePause()
{
    if (g_state == RS_REC) {
        g_pauseStart = (long long)NowMs();
        g_state = RS_PAUSED;
        RecCtlUpdate((int)(NowMs() - g_t0) / 10, g_frames, 0, true);
        LogF("rec: paused at %d frames", g_frames);
    } else if (g_state == RS_PAUSED) {
        long long now = (long long)NowMs();
        g_t0 += now - g_pauseStart;   // 暂停不计时：时间轴与显示的时间都跳过这一段
        g_lastFrame = now;
        g_state = RS_REC;
        RecCtlUpdate((int)(now - g_t0) / 10, g_frames, 0, false);
        LogF("rec: resumed");
    }
}

void RecStop(bool keep)
{
    if (g_state == RS_COUNTDOWN || g_state == RS_SETTLE) { StopAndReset(); return; }
    if (g_state == RS_REC || g_state == RS_PAUSED) StopCapture(keep);
}

void RecOnHotkeyStop()
{
    RecStop(true);
}

void RecOnHotkeyPause()
{
    RecTogglePause();
}

void RecShutdown()
{
    if (g_state == RS_REC || g_state == RS_PAUSED) StopCapture(false);
    RecCancelCountdown();
    if (g_wnd && IsWindow(g_wnd)) DestroyWindow(g_wnd);
    g_wnd = nullptr;
    FreeCapture();
}

void RecGifCancel()
{
    g_gifCancel = 1;
}

void RecGifGenerate(const std::wstring& mp4, const std::wstring& gif, int outW, int outH, int fps, HWND notify)
{
    (void)outH;
    if (g_gifBusy) return;
    g_gifBusy = true;
    g_gifCancel = 0;

    std::thread th([mp4, gif, outW, fps, notify]() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        bool ok = Mp4ToGif(mp4.c_str(), gif.c_str(), outW, fps, g_cfg.recLoop, &g_gifCancel);
        CoUninitialize();
        g_gifBusy = false;   // 必须在这里释放：通知窗是预览窗，RecProc 收不到 WM_GIF_DONE
        LogF("rec: gif %s -> %ls", ok ? "ok" : "FAILED", gif.c_str());
        if (notify && IsWindow(notify)) PostMessageW(notify, WM_GIF_DONE, ok ? 1 : 0, 0);
    });
    th.detach();
}

std::wstring RecBasePath()
{
    return MakePath(L"");
}

RECT RecLastRect()
{
    return g_rr;
}

int RecSelfTest()
{
    wchar_t tmp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp);
    std::wstring dir = std::wstring(tmp) + L"MinSnap";
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    std::wstring mp4 = dir + L"\\selftest.mp4";
    std::wstring gif = dir + L"\\selftest.gif";
    DeleteFileW(mp4.c_str());
    DeleteFileW(gif.c_str());

    const int w = 512, h = 288, fps = 15;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib) { LogF("rectest: no dib"); return 2; }
    HDC mem = CreateCompatibleDC(nullptr);
    SelectObject(mem, dib);

    VideoWriter vw;
    if (!vw.Open(mp4.c_str(), w, h, fps, 4000000)) {
        LogF("rectest: mp4 open FAILED (no h264 encoder?)");
        DeleteDC(mem); DeleteObject(dib);
        return 3;
    }

    HDC screen = GetDC(nullptr);
    const int frames = fps * 3 / 2;
    for (int i = 0; i < frames; ++i) {
        BitBlt(mem, 0, 0, w, h, screen, 0, 0, SRCCOPY | CAPTUREBLT);
        vw.Write((const BYTE*)bits, w * 4, (long long)i * 1000000000LL / fps, 1000000000LL / fps);
        Sleep(1000 / fps);
    }
    ReleaseDC(nullptr, screen);
    vw.Close();
    DeleteDC(mem);
    DeleteObject(dib);

    LARGE_INTEGER sz{};
    HANDLE f = CreateFileW(mp4.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) { GetFileSizeEx(f, &sz); CloseHandle(f); }
    LogF("rectest: mp4 %lld bytes", (long long)sz.QuadPart);

    bool gifOk = Mp4ToGif(mp4.c_str(), gif.c_str(), w, fps, 0, nullptr);
    sz.QuadPart = 0;
    f = CreateFileW(gif.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) { GetFileSizeEx(f, &sz); CloseHandle(f); }
    LogF("rectest: gif %s %lld bytes", gifOk ? "ok" : "FAILED", (long long)sz.QuadPart);

    GifMovie mv;
    int decoded = 0;
    if (mv.Open(gif.c_str())) {
        while (mv.Next() && decoded < 400) ++decoded;
    }
    LogF("rectest: gif frames decoded=%d size=%dx%d", decoded, mv.Width(), mv.Height());

    return (gifOk && decoded > 5) ? 0 : 4;
}
