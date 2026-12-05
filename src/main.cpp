// 入口：托盘、全局热键、消息循环
#include "app.h"
#include <shellapi.h>
#include <psapi.h>
#include <objbase.h>
#include <shlobj.h>
#include <cstdio>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "dwmapi.lib")

static const UINT WM_TRAY           = WM_APP + 1;
static const UINT ID_TRAY           = 1;
static const int  HOTKEY_SHOT       = 1;
static const UINT ID_TIMER_IDLE     = 3;
static const UINT ID_TIMER_SELFTEST = 2;
static const int  HOTKEY_PIN        = 2;
static const int  MENU_SHOT         = 100;
static const int  MENU_EXIT         = 101;
static const int  MENU_PIN_CLIP     = 102;
static const int  MENU_SAVE_DIR     = 103;
static const int  MENU_INI          = 104;
static const int  MENU_AUTOSTART    = 105;

#define IDI_APP 1

static HWND g_msgWnd = nullptr;
HWND g_msg = nullptr;          // app.h 中声明，供其它模块投递消息
static bool g_selftest = false;
static HICON g_iconSmall = nullptr;
static HICON g_iconLarge = nullptr;

// ---- 开机自启：HKCU\...\Run ----
static const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* kRunVal = L"Screenshotool";

static bool IsAutoStart()
{
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return false;
    // 只查询存在性与类型，不取数据：给固定小缓冲会返回 ERROR_MORE_DATA 被误判为“未启用”
    DWORD type = 0, cb = 0;
    LONG r = RegQueryValueExW(k, kRunVal, nullptr, &type, nullptr, &cb);
    RegCloseKey(k);
    return r == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ);
}

static void SetAutoStart(bool on)
{
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS) {
        LogF("autostart: cannot open Run key");
        return;
    }
    if (on) {
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring cmd = L"\"";
        cmd += exe;
        cmd += L"\"";
        LONG r = RegSetValueExW(k, kRunVal, 0, REG_SZ, (const BYTE*)cmd.c_str(),
                                (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
        LogF("autostart: enabled (%s)", r == ERROR_SUCCESS ? "ok" : "FAILED");
    } else {
        RegDeleteValueW(k, kRunVal);
        LogF("autostart: disabled");
    }
    RegCloseKey(k);
}

static void AddTrayIcon()
{
    NOTIFYICONDATAW nid{ sizeof(nid) };
    nid.hWnd             = g_msgWnd;
    nid.uID              = ID_TRAY;
    nid.uFlags           = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_TRAY;
    nid.hIcon            = g_iconSmall ? g_iconSmall : LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(nid.szTip, L"Screenshotool — F1 截图 / F3 贴剪贴板");
    Shell_NotifyIconW(NIM_ADD, &nid);
}

static void ShowBalloon(const wchar_t* title, const wchar_t* text, DWORD flags)
{
    NOTIFYICONDATAW nid{ sizeof(nid) };
    nid.hWnd        = g_msgWnd;
    nid.uID         = ID_TRAY;
    nid.uFlags      = NIF_INFO;
    nid.dwInfoFlags = flags;
    wcscpy_s(nid.szInfoTitle, title);
    wcscpy_s(nid.szInfo, text);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

static void SelftestFinish()
{
    KillTimer(g_msgWnd, ID_TIMER_SELFTEST);
    if (!g_overlayOpen) { PostQuitMessage(0); return; }

    g_sel = g_vrect;
    g_hasSel = true;
    RefreshOverlays();

    double t0 = (double)GetTickCount64();
    bool ok = CopySelectionToClipboard();
    LogF("selftest clipboard %s in %.0f ms (%ldx%ld)", ok ? "ok" : "FAILED",
         (double)GetTickCount64() - t0,
         g_sel.right - g_sel.left, g_sel.bottom - g_sel.top);

    wchar_t dir[MAX_PATH];
    GetModuleFileNameW(nullptr, dir, MAX_PATH);
    wchar_t* slash = wcsrchr(dir, L'\\');
    if (slash) *slash = L'\0';
    wchar_t out[MAX_PATH];
    swprintf_s(out, L"%s\\selftest.png", dir);
    DeleteFileW(out);
    bool png = SaveSelectionTo(out);
    LogF("selftest png %s", png ? "ok" : "FAILED");

    CloseOverlay("selftest");
    PostQuitMessage(0);
}
static LRESULT CALLBACK MsgProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_HOTKEY:
        if (wp == HOTKEY_SHOT) OpenOverlay();
        else if (wp == HOTKEY_PIN) {
            if (!PinFromClipboard()) LogF("F3: clipboard has no image");
        }
        return 0;

    case WM_TRAY:
        if (LOWORD(lp) == WM_LBUTTONUP) {
            OpenOverlay();
            return 0;
        }
        if (LOWORD(lp) == WM_RBUTTONUP) {
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, MENU_SHOT, L"截图\tF1");
            AppendMenuW(menu, MF_STRING, MENU_PIN_CLIP, L"把剪贴板图片贴到屏幕\tF3");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, MENU_SAVE_DIR, L"打开保存目录");
            AppendMenuW(menu, MF_STRING, MENU_INI, L"编辑设置文件…");
            AppendMenuW(menu, MF_STRING | (IsAutoStart() ? MF_CHECKED : MF_UNCHECKED),
                        MENU_AUTOSTART, L"开机自启");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, MENU_EXIT, L"退出");

            POINT pt;
            GetCursorPos(&pt);
            SetForegroundWindow(hwnd);
            int cmd = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD, pt.x, pt.y, 0, hwnd, nullptr);
            DestroyMenu(menu);
            PostMessageW(hwnd, WM_NULL, 0, 0);

            if (cmd == MENU_SHOT) {
                OpenOverlay();
            } else if (cmd == MENU_PIN_CLIP) {
                if (!PinFromClipboard()) ShowBalloon(L"贴图失败", L"剪贴板里没有可用的图片。", NIIF_WARNING);
            } else if (cmd == MENU_SAVE_DIR) {
                std::wstring dir = g_cfg.saveDir.empty() ? DefaultSaveDir() : g_cfg.saveDir;
                SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
                ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            } else if (cmd == MENU_INI) {
                if (GetFileAttributesW(g_iniPath.c_str()) == INVALID_FILE_ATTRIBUTES) SaveSettings();
                ShellExecuteW(nullptr, L"open", L"notepad.exe", g_iniPath.c_str(), nullptr, SW_SHOWNORMAL);
            } else if (cmd == MENU_AUTOSTART) {
                SetAutoStart(!IsAutoStart());
            } else if (cmd == MENU_EXIT) {
                DestroyWindow(hwnd);
            }
        }
        return 0;

    case MWM_CLOSE_OVERLAY:
        CloseOverlay((const char*)lp);
        return 0;

    case WM_TIMER:
        if (wp == ID_TIMER_IDLE) {
            KillTimer(hwnd, ID_TIMER_IDLE);
            LogMem("idle");
        } else if (wp == ID_TIMER_SELFTEST) {
            SelftestFinish();
        }
        return 0;

    case WM_DESTROY: {
        NOTIFYICONDATAW nid{ sizeof(nid) };
        nid.hWnd = hwnd;
        nid.uID  = ID_TRAY;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        UnregisterHotKey(hwnd, HOTKEY_SHOT);
        UnregisterHotKey(hwnd, HOTKEY_PIN);
        CloseAllPins();
        PostQuitMessage(0);
        return 0;
    }

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR lpCmdLine, int)
{
    if (lpCmdLine && wcsstr(lpCmdLine, L"--selftest")) g_selftest = true;
    // 供安装/脚本使用的静默开关
    if (lpCmdLine && wcsstr(lpCmdLine, L"--autostart-on"))  { SetAutoStart(true);  return 0; }
    if (lpCmdLine && wcsstr(lpCmdLine, L"--autostart-off")) { SetAutoStart(false); return 0; }

    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* dummy = nullptr;
        freopen_s(&dummy, "CONOUT$", "w", stdout);
    }

    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        SetProcessDPIAware();

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    LogF("=== S4 start mode=%s ===", g_selftest ? "selftest" : "interactive");
    LoadSettings();
    LogF("autostart: %s", IsAutoStart() ? "on" : "off");

    WNDCLASSEXW wc{ sizeof(wc) };
    g_iconLarge = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                    GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_SHARED);
    g_iconSmall = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                    GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED);
    wc.lpfnWndProc   = MsgProc;
    wc.hInstance     = hInst;
    wc.hIcon         = g_iconLarge;
    wc.hIconSm       = g_iconSmall;
    wc.lpszClassName = L"SSMsg";
    RegisterClassExW(&wc);

    g_msgWnd = CreateWindowExW(0, L"SSMsg", L"SS", 0, 0, 0, 0, 0,
                               HWND_MESSAGE, nullptr, hInst, nullptr);
    if (!g_msgWnd) return 1;
    g_msg = g_msgWnd;

    BOOL hotkeyOk = RegisterHotKey(g_msgWnd, HOTKEY_SHOT, MOD_NOREPEAT, VK_F1);
    LogF("hotkey F1: %s", hotkeyOk ? "registered" : "FAILED");
    BOOL pinKeyOk = RegisterHotKey(g_msgWnd, HOTKEY_PIN, MOD_NOREPEAT, VK_F3);
    LogF("hotkey F3: %s", pinKeyOk ? "registered" : "FAILED");

    AddTrayIcon();
    LogMem("startup");

    if (!g_selftest) {
        if (hotkeyOk)
            ShowBalloon(L"截图工具已就绪",
                        g_cfg.afterAction == ACT_SAVE ? L"F1 截图，Enter 直接存到保存目录，Ctrl+C 复制，Ctrl+S 另存为。"
                      : g_cfg.afterAction == ACT_PIN  ? L"F1 截图，Enter 直接贴到屏幕，Ctrl+C 复制，Ctrl+S 保存。"
                      : L"F1 截图，Enter 复制到剪贴板，Ctrl+S 保存，F3 把剪贴板图片贴到屏幕。",
                        NIIF_INFO);
        else
            ShowBalloon(L"快捷键被占用", L"F1 无法注册为全局热键，请改用托盘图标左键截图。", NIIF_WARNING);
    }

    SetTimer(g_msgWnd, ID_TIMER_IDLE, 1500, nullptr);

    if (g_selftest) {
        OpenOverlay();
        SetTimer(g_msgWnd, ID_TIMER_SELFTEST, 600, nullptr);
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoUninitialize();
    LogF("=== S1 exit ===");
    return (int)msg.wParam;
}
