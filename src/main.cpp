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
static const int  MENU_SETTINGS     = 106;

#define IDI_APP 1

static HWND g_msgWnd = nullptr;
HWND g_msg = nullptr;          // app.h 中声明，供其它模块投递消息
static bool g_selftest = false;
static HICON g_iconSmall = nullptr;
static HICON g_iconLarge = nullptr;

// ---- 开机自启：HKCU\...\Run ----
static const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* kRunVal = L"Screenshotool";

bool IsAutoStartEnabled()
{
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return false;
    // 只查询存在性与类型，不取数据：给固定小缓冲会返回 ERROR_MORE_DATA 被误判为“未启用”
    DWORD type = 0, cb = 0;
    LONG r = RegQueryValueExW(k, kRunVal, nullptr, &type, nullptr, &cb);
    RegCloseKey(k);
    return r == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ);
}

void SetAutoStartEnabled(bool on)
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
    std::wstring tip = L"Screenshotool — ";
    tip += g_cfg.hotkeyShot.empty() ? L"托盘截图" : g_cfg.hotkeyShot + L" 截图";
    tip += L" / ";
    tip += g_cfg.hotkeyPin.empty() ? L"无贴图键" : g_cfg.hotkeyPin + L" 贴剪贴板";
    wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_ADD, &nid);
}

void UpdateTrayTip()
{
    NOTIFYICONDATAW nid{ sizeof(nid) };
    nid.hWnd    = g_msgWnd;
    nid.uID     = ID_TRAY;
    nid.uFlags  = NIF_TIP;
    std::wstring tip = L"Screenshotool — ";
    tip += g_cfg.hotkeyShot.empty() ? L"托盘截图" : g_cfg.hotkeyShot + L" 截图";
    tip += L" / ";
    tip += g_cfg.hotkeyPin.empty() ? L"无贴图键" : g_cfg.hotkeyPin + L" 贴剪贴板";
    wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

// ---- 全局热键 ----
static UINT g_hkShotMods = 0, g_hkShotVk = 0;
static UINT g_hkPinMods  = 0, g_hkPinVk  = 0;
static bool g_hkShotOk = false, g_hkPinOk = false;

void UnregisterHotkeys()
{
    if (g_hkShotOk) { UnregisterHotKey(g_msgWnd, HOTKEY_SHOT); g_hkShotOk = false; }
    if (g_hkPinOk)  { UnregisterHotKey(g_msgWnd, HOTKEY_PIN);  g_hkPinOk  = false; }
}

int ApplyHotkeys()
{
    UnregisterHotkeys();

    UINT sm = 0, sv = 0, pm = 0, pv = 0;
    if (!ParseHotkey(g_cfg.hotkeyShot, sm, sv)) return 3;
    if (!ParseHotkey(g_cfg.hotkeyPin,  pm, pv)) return 3;

    // 两个键各自独立注册：一个被占用不影响另一个（否则贴图键冲突会把截图键一起注销，
    // 表现成「按截图键完全没反应」）。
    int rc = 0;
    if (sv) {
        if (RegisterHotKey(g_msgWnd, HOTKEY_SHOT, sm | MOD_NOREPEAT, sv)) {
            g_hkShotOk = true; g_hkShotMods = sm; g_hkShotVk = sv;
        } else {
            rc = 1;
        }
    }
    if (pv) {
        if (RegisterHotKey(g_msgWnd, HOTKEY_PIN, pm | MOD_NOREPEAT, pv)) {
            g_hkPinOk = true; g_hkPinMods = pm; g_hkPinVk = pv;
        } else if (!rc) {
            rc = 2;
        }
    }
    LogF("hotkeys: shot=[%ls] %s  pin=[%ls] %s  rc=%d",
         g_cfg.hotkeyShot.c_str(), g_hkShotOk ? "ok" : "off",
         g_cfg.hotkeyPin.c_str(),  g_hkPinOk  ? "ok" : "off", rc);
    return rc;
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
        if (SettingsVisible()) return 0;      // 设置窗口开着时不抢输入
        if (wp == HOTKEY_SHOT) OpenOverlay();
        else if (wp == HOTKEY_PIN) {
            if (!PinFromClipboard()) LogF("pin hotkey: clipboard has no image");
        }
        return 0;

    case WM_TRAY:
        if (LOWORD(lp) == WM_LBUTTONUP) {
            if (SettingsVisible()) { OpenSettings(); return 0; }   // 已开着就拉到前面
            OpenOverlay();
            return 0;
        }
        if (LOWORD(lp) == WM_RBUTTONUP) {
            HMENU menu = CreatePopupMenu();
            std::wstring shotLabel = L"截图";
            if (!g_cfg.hotkeyShot.empty()) shotLabel += L"\t" + g_cfg.hotkeyShot;
            std::wstring pinLabel = L"把剪贴板图片贴到屏幕";
            if (!g_cfg.hotkeyPin.empty()) pinLabel += L"\t" + g_cfg.hotkeyPin;

            AppendMenuW(menu, MF_STRING, MENU_SHOT, shotLabel.c_str());
            AppendMenuW(menu, MF_STRING, MENU_PIN_CLIP, pinLabel.c_str());
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, MENU_SETTINGS, L"设置…");
            AppendMenuW(menu, MF_STRING, MENU_SAVE_DIR, L"打开保存目录");
            AppendMenuW(menu, MF_STRING, MENU_INI, L"编辑设置文件…");
            AppendMenuW(menu, MF_STRING | (IsAutoStartEnabled() ? MF_CHECKED : MF_UNCHECKED),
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
            } else if (cmd == MENU_SETTINGS) {
                OpenSettings();
            } else if (cmd == MENU_SAVE_DIR) {
                std::wstring dir = g_cfg.saveDir.empty() ? DefaultSaveDir() : g_cfg.saveDir;
                SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
                ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            } else if (cmd == MENU_INI) {
                if (GetFileAttributesW(g_iniPath.c_str()) == INVALID_FILE_ATTRIBUTES) SaveSettings();
                ShellExecuteW(nullptr, L"open", L"notepad.exe", g_iniPath.c_str(), nullptr, SW_SHOWNORMAL);
            } else if (cmd == MENU_AUTOSTART) {
                SetAutoStartEnabled(!IsAutoStartEnabled());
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
        UnregisterHotkeys();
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
    // 直接打开设置窗口（也方便脚本/快捷方式直达）
    bool openSettingsAtStart = (lpCmdLine && wcsstr(lpCmdLine, L"--settings"));
    // 供安装/脚本使用的静默开关
    if (lpCmdLine && wcsstr(lpCmdLine, L"--autostart-on"))  { SetAutoStartEnabled(true);  return 0; }
    if (lpCmdLine && wcsstr(lpCmdLine, L"--autostart-off")) { SetAutoStartEnabled(false); return 0; }

    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* dummy = nullptr;
        freopen_s(&dummy, "CONOUT$", "w", stdout);
    }

    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        SetProcessDPIAware();

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    EnsureGdiPlus();

    LogF("=== S5 start mode=%s ===", g_selftest ? "selftest" : "interactive");
    LoadSettings();
    LogF("autostart: %s", IsAutoStartEnabled() ? "on" : "off");

    // 元素级命中（任务栏图标、聊天窗口里的每一块）依赖 UIA 工作线程。
    // 但它是按需的：截图时才拉起、退出画面就收掉，托盘常驻期间不占那 5~6 MB。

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

    int hk = ApplyHotkeys();
    BOOL hotkeyOk = (hk == 0 || hk == 2);
    UpdateTrayTip();

    AddTrayIcon();
    LogMem("startup");

    if (!g_selftest) {
        std::wstring shotKey = g_cfg.hotkeyShot.empty() ? L"托盘左键" : g_cfg.hotkeyShot;
        std::wstring text;
        if (hk == 1) {
            text = L"截图快捷键被其他程序占用，请在托盘「设置…」里换一个。";
        } else if (hk == 3) {
            text = L"快捷键写法无效，请在托盘「设置…」里重新录制。";
        } else if (g_cfg.afterAction == ACT_SAVE) {
            text = shotKey + L" 截图，Enter 直接存到保存目录，Ctrl+C 复制，Ctrl+S 另存为。";
        } else if (g_cfg.afterAction == ACT_PIN) {
            text = shotKey + L" 截图，Enter 直接贴到屏幕，Ctrl+C 复制，Ctrl+S 保存。";
        } else {
            text = shotKey + L" 截图，Enter 复制到剪贴板，Ctrl+S 保存。";
            if (!g_cfg.hotkeyPin.empty()) text += g_cfg.hotkeyPin + L" 把剪贴板图片贴到屏幕。";
        }
        ShowBalloon(hk == 1 ? L"快捷键被占用" : L"截图工具已就绪", text.c_str(),
                    hk == 1 ? NIIF_WARNING : NIIF_INFO);
    }

    SetTimer(g_msgWnd, ID_TIMER_IDLE, 1500, nullptr);

    if (openSettingsAtStart) OpenSettings();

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
