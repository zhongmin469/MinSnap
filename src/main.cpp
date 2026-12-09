// 入口：托盘、全局热键、消息循环
#include "app.h"
#include "rec_internal.h"
#include <shellapi.h>
#include <psapi.h>
#include <objbase.h>
#include <shlobj.h>
#include <cstdio>

#define IDI_APP 1

static const UINT WM_TRAY = WM_APP + 1;
static const UINT ID_TRAY = 1;
static const int HOTKEY_SHOT = 1;
static const int HOTKEY_PIN = 2;
static const UINT ID_TIMER_SELFTEST = 2;
static const UINT ID_TIMER_IDLE = 3;
static const int MENU_SHOT = 100;
static const int MENU_EXIT = 101;
static const int MENU_PIN_CLIP = 102;
static const int MENU_SAVE_DIR = 103;
static const int MENU_INI = 104;
static const int MENU_AUTOSTART = 105;
static const int MENU_SETTINGS = 106;

HWND g_msg = nullptr;  // app.h 里声明，其它模块投递消息用
static bool g_selftest = false;
static HICON g_iconSmall = nullptr;
static HICON g_iconLarge = nullptr;
// 开机自启写在 HKCU\...\Run
static const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* kRunVal = L"MinSnap";

bool IsAutoStartEnabled()
{
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return false;
    // 只看类型不取数据：给固定小缓冲会拿到 ERROR_MORE_DATA，被误判成没启用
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

static std::wstring MakeTrayTip()
{
    std::wstring tip = L"MinSnap — ";
    tip += g_cfg.hotkeyShot.empty() ? L"托盘截图" : g_cfg.hotkeyShot + L" 截图";
    tip += L" / ";
    tip += g_cfg.hotkeyPin.empty() ? L"无贴图键" : g_cfg.hotkeyPin + L" 贴剪贴板";
    return tip;
}

static void AddTrayIcon()
{
    NOTIFYICONDATAW nid{ sizeof(nid) };
    nid.hWnd = g_msg;
    nid.uID = ID_TRAY;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_TRAY;
    nid.hIcon = g_iconSmall ? g_iconSmall : LoadIconW(nullptr, IDI_APPLICATION);
    wcsncpy_s(nid.szTip, MakeTrayTip().c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_ADD, &nid);
}

void UpdateTrayTip()
{
    NOTIFYICONDATAW nid{ sizeof(nid) };
    nid.hWnd = g_msg;
    nid.uID = ID_TRAY;
    nid.uFlags = NIF_TIP;
    wcsncpy_s(nid.szTip, MakeTrayTip().c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

static void ShowBalloon(const wchar_t* title, const wchar_t* text, DWORD flags)
{
    NOTIFYICONDATAW nid{ sizeof(nid) };
    nid.hWnd = g_msg;
    nid.uID = ID_TRAY;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = flags;
    wcscpy_s(nid.szInfoTitle, title);
    wcscpy_s(nid.szInfo, text);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

// 两个热键各自独立注册：一个被占用不该把另一个一起注销
static UINT g_hkShotMods = 0, g_hkShotVk = 0;
static UINT g_hkPinMods = 0, g_hkPinVk = 0;
static bool g_hkShotOk = false, g_hkPinOk = false;

void UnregisterHotkeys()
{
    if (g_hkShotOk) { UnregisterHotKey(g_msg, HOTKEY_SHOT); g_hkShotOk = false; }
    if (g_hkPinOk) { UnregisterHotKey(g_msg, HOTKEY_PIN);  g_hkPinOk = false; }
}

int ApplyHotkeys()
{
    UnregisterHotkeys();

    UINT sm = 0, sv = 0, pm = 0, pv = 0;
    if (!ParseHotkey(g_cfg.hotkeyShot, sm, sv)) return 3;
    if (!ParseHotkey(g_cfg.hotkeyPin,  pm, pv)) return 3;

    int rc = 0;
    if (sv) {
        if (RegisterHotKey(g_msg, HOTKEY_SHOT, sm | MOD_NOREPEAT, sv)) {
            g_hkShotOk = true; g_hkShotMods = sm; g_hkShotVk = sv;
        } else {
            rc = 1;
        }
    }
    if (pv) {
        if (RegisterHotKey(g_msg, HOTKEY_PIN, pm | MOD_NOREPEAT, pv)) {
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

static void SelftestFinish()
{
    KillTimer(g_msg, ID_TIMER_SELFTEST);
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

static void ShowTrayMenu(HWND hwnd)
{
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

    switch (cmd) {
    case MENU_SHOT:
        OpenOverlay();
        break;
    case MENU_PIN_CLIP:
        if (!PinFromClipboard()) ShowBalloon(L"贴图失败", L"剪贴板里没有可用的图片。", NIIF_WARNING);
        break;
    case MENU_SETTINGS:
        OpenSettings();
        break;
    case MENU_SAVE_DIR: {
        std::wstring dir = g_cfg.saveDir.empty() ? DefaultSaveDir() : g_cfg.saveDir;
        SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
        ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    }
    case MENU_INI:
        if (GetFileAttributesW(g_iniPath.c_str()) == INVALID_FILE_ATTRIBUTES) SaveSettings();
        ShellExecuteW(nullptr, L"open", L"notepad.exe", g_iniPath.c_str(), nullptr, SW_SHOWNORMAL);
        break;
    case MENU_AUTOSTART:
        SetAutoStartEnabled(!IsAutoStartEnabled());
        break;
    case MENU_EXIT:
        DestroyWindow(hwnd);
        break;
    default:
        break;
    }
}

static LRESULT CALLBACK MsgProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_HOTKEY:
        if (SettingsVisible()) return 0;  // 设置窗口开着时不抢输入
        if (wp == HOTKEY_SHOT) {
            // 录制期间 F2 是"停止并保留"：同一个入口键开、同一个键停，不会再叠一层选区
            if (GifBusy()) GifStop();
            else if (RecBusy()) RecStop(true);
            else OpenOverlay();
        } else if (wp == HOTKEY_PIN) {
            if (!RecBusy() && !GifBusy() && !PinFromClipboard()) LogF("pin hotkey: clipboard has no image");
        }
        return 0;

    case WM_TRAY:
        if (LOWORD(lp) == WM_LBUTTONUP) {
            if (SettingsVisible()) OpenSettings();  // 已开着就拉到前面
            else OpenOverlay();
        } else if (LOWORD(lp) == WM_RBUTTONUP) {
            ShowTrayMenu(hwnd);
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
        nid.uID = ID_TRAY;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        UnregisterHotkeys();
        RecShutdown();
        GifShutdown();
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
    bool openSettingsAtStart = (lpCmdLine && wcsstr(lpCmdLine, L"--settings"));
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

    if (lpCmdLine && wcsstr(lpCmdLine, L"--rectest")) {
        int rc = RecSelfTest();
        LogF("rectest: exit %d", rc);
        CoUninitialize();
        return rc;
    }

    // 调试用：--gifui 直接开一张冻结画面、给一个固定选区并进 GIF 模式（自动化截图用）
    bool gifUi = (lpCmdLine && wcsstr(lpCmdLine, L"--gifui"));

    // 调试用：--gif2 <in.mp4> <out.gif> [宽度] [fps]
    if (lpCmdLine && wcsstr(lpCmdLine, L"--gif2")) {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        int rc = 2;
        if (argv && argc >= 4) {
            int w = argc >= 5 ? _wtoi(argv[4]) : 0;
            int fps = argc >= 6 ? _wtoi(argv[5]) : 15;
            rc = Mp4ToGif(argv[2], argv[3], w, fps, 0, nullptr) ? 0 : 1;
            LogF("gif2: exit %d", rc);
        }
        if (argv) LocalFree(argv);
        CoUninitialize();
        return rc;
    }

    LogF("start mode=%s", g_selftest ? "selftest" : "interactive");
    LoadSettings();
    LogF("autostart: %s", IsAutoStartEnabled() ? "on" : "off");

    // UIA 是按需的：截图时才拉起，退出画面就收掉，托盘常驻期间不占那几 MB
    WNDCLASSEXW wc{ sizeof(wc) };
    g_iconLarge = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                    GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_SHARED);
    g_iconSmall = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                    GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED);
    wc.lpfnWndProc = MsgProc;
    wc.hInstance = hInst;
    wc.hIcon = g_iconLarge;
    wc.hIconSm = g_iconSmall;
    wc.lpszClassName = L"SSMsg";
    RegisterClassExW(&wc);

    g_msg = CreateWindowExW(0, L"SSMsg", L"SS", 0, 0, 0, 0, 0,
                            HWND_MESSAGE, nullptr, hInst, nullptr);
    if (!g_msg) return 1;

    int hk = ApplyHotkeys();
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

    SetTimer(g_msg, ID_TIMER_IDLE, 1500, nullptr);

    if (openSettingsAtStart) OpenSettings();

    if (g_selftest) {
        OpenOverlay();
        SetTimer(g_msg, ID_TIMER_SELFTEST, 600, nullptr);
    }

    if (gifUi) {
        OpenOverlay();
        if (g_overlayOpen) {
            g_sel = RECT{ 240, 240, 1000, 780 };
            g_hasSel = true;
            UpdateToolbar();
            GifEnterMode();
            LogF("gifui: entered gif mode");
        }
    }

    // 调试用：--shotui 只开截图模式的冻结画面 + 固定选区（贴图/复制这类动作用的自动化测试）
    if (lpCmdLine && wcsstr(lpCmdLine, L"--shotui")) {
        OpenOverlay();
        if (g_overlayOpen) {
            g_sel = RECT{ 240, 240, 1000, 780 };
            g_hasSel = true;
            UpdateToolbar();
            RefreshOverlays();
            LogF("shotui: overlay with fixed selection");
        }
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoUninitialize();
    LogF("exit");
    return (int)msg.wParam;
}
