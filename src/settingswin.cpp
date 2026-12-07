// ============================================================
//  设置窗口（S5）：自绘深色界面 + 两个原生 EDIT（保证中文输入法可用）
//  620x660 设计尺寸，按 DPI 缩放
// ============================================================
#include "app.h"
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <cstdio>
#include <cmath>

static const wchar_t* kCls = L"SSSettingsWnd";

// ---------------- 配色（跟随界面主题，S11.1） ----------------
struct SwTheme {
    COLORREF bg, panel, panelH, border, text, sub, accent, accDark, field, err,
             track, knob, cardText, saveHover, btnText;
};
static const SwTheme kSwDark = {
    RGB(30, 31, 35),  RGB(38, 40, 45),   RGB(50, 53, 60),  RGB(52, 55, 61),
    RGB(232, 233, 236), RGB(154, 160, 170), RGB(47, 111, 237), RGB(40, 62, 110),
    RGB(22, 23, 26),  RGB(240, 96, 96),  RGB(70, 74, 82),  RGB(245, 246, 248),
    RGB(196, 200, 208), RGB(70, 132, 250), RGB(255, 255, 255)
};
static const SwTheme kSwLight = {
    RGB(247, 248, 250), RGB(255, 255, 255), RGB(240, 242, 246), RGB(213, 216, 222),
    RGB(32, 35, 42),  RGB(118, 124, 134), RGB(47, 111, 237), RGB(226, 235, 253),
    RGB(255, 255, 255), RGB(214, 58, 58), RGB(221, 225, 231), RGB(255, 255, 255),
    RGB(92, 98, 108),  RGB(70, 132, 250), RGB(255, 255, 255)
};

enum {
    ID_HOT_SHOT = 100, ID_HOT_PIN,
    ID_ACT0, ID_ACT1, ID_ACT2, ID_ACT3,
    ID_BROWSE, ID_SLIDER, ID_CHK_TOP, ID_CHK_AUTO,
    ID_BTN_DEFAULT, ID_BTN_CANCEL, ID_BTN_SAVE, ID_BTN_CLOSE,
    ID_THEME_DARK, ID_THEME_LIGHT,
    ID_EDIT_DIR = 200, ID_EDIT_NAME
};

struct Draft {
    std::wstring dir, name, hotShot, hotPin;
    int  action  = ACT_COPY;
    int  alpha   = 255;
    bool topmost = true;
    bool autostart = false;
    int  theme   = 0;      // 0 深色 / 1 浅色（截图工具栏与面板）
};

struct Layout {
    RECT hotShot, hotPin, act[4], dirField, browse, nameField, slider, chkTop, chkAuto,
         btnDefault, btnCancel, btnSave, btnClose,
        lblTheme, themeDark, themeLight;
};

static Draft     d;
static Layout    L;
static HWND      g_sw = nullptr, g_edDir = nullptr, g_edName = nullptr;
static HFONT     g_fTitle = nullptr, g_fUi = nullptr, g_fSmall = nullptr, g_fHint = nullptr;
static HBRUSH    g_brField = nullptr;
static WNDPROC   g_oldEditProc = nullptr;
static float     g_S = 1.0f;
static int       g_hover = 0;
static int       g_hotRec = 0;            // 0 无 / 1 截图键 / 2 贴图键
static bool      g_dragAlpha = false;
static std::wstring g_err;

static const SwTheme& T() { return (d.theme == 1) ? kSwLight : kSwDark; }

#define COL_BG       (T().bg)
#define COL_PANEL    (T().panel)
#define COL_PANEL_H  (T().panelH)
#define COL_BORDER   (T().border)
#define COL_TEXT     (T().text)
#define COL_SUB      (T().sub)
#define COL_ACCENT   (T().accent)
#define COL_ACC_DARK (T().accDark)
#define COL_FIELD    (T().field)
#define COL_ERR      (T().err)
#define COL_TRACK    (T().track)
#define COL_KNOB     (T().knob)
#define COL_CARD     (T().cardText)
#define COL_SAVEHOV  (T().saveHover)
#define COL_BTNTEXT  (T().btnText)

static int P(int v) { return (int)(v * g_S + 0.5f); }

// ---------------- 小工具 ----------------
static void FillRGB(HDC dc, const RECT& r, COLORREF c)
{
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, &r, b);
    DeleteObject(b);
}

static void RoundBox(HDC dc, const RECT& r, int radius, COLORREF fill, COLORREF border, int bw = 1)
{
    HBRUSH br = CreateSolidBrush(fill);
    HPEN   pn = CreatePen(PS_SOLID, bw, border);
    HGDIOBJ ob = SelectObject(dc, br);
    HGDIOBJ op = SelectObject(dc, pn);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius * 2, radius * 2);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(br);
    DeleteObject(pn);
}

static void Text(HDC dc, const wchar_t* s, RECT r, COLORREF col, HFONT f,
                 UINT fmt = DT_LEFT | DT_VCENTER | DT_SINGLELINE)
{
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, col);
    HGDIOBJ old = SelectObject(dc, f);
    DrawTextW(dc, s, -1, &r, fmt);
    SelectObject(dc, old);
}

static bool InRect(const RECT& r, POINT p)
{
    return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom;
}

// ---------------- 布局 ----------------
static void ComputeLayout(int W, int H)
{
    int x = P(26), r = W - P(26);

    L.hotShot  = { x + P(92), P(114), x + P(242), P(144) };
    L.hotPin   = { x + P(92), P(154), x + P(242), P(184) };

    for (int i = 0; i < 4; ++i) {
        int lx = x + i * (P(132) + P(12));
        L.act[i] = { lx, P(226), lx + P(132), P(282) };
    }

    L.dirField  = { x + P(92), P(326), x + P(472), P(356) };
    L.browse    = { x + P(480), P(326), r, P(356) };
    L.nameField = { x + P(92), P(366), x + P(472), P(396) };
    L.slider    = { x + P(92), P(462), x + P(412), P(500) };
    L.chkTop    = { x, P(500), x + P(320), P(520) };
    L.lblTheme  = { x + P(330), P(498), x + P(402), P(522) };
    L.themeDark = { x + P(406), P(498), x + P(470), P(522) };
    L.themeLight= { x + P(472), P(498), x + P(536), P(522) };
    L.chkAuto   = { x, P(560), x + P(320), P(580) };

    int by = H - P(52);
    L.btnDefault = { x, by, x + P(110), by + P(32) };
    L.btnCancel  = { x + P(392), by, x + P(468), by + P(32) };
    L.btnSave    = { r - P(88), by, r, by + P(32) };
    L.btnClose   = { W - P(46), P(16), W - P(16), P(46) };
}

static int TrackLeft()  { return L.slider.left + P(8); }
static int TrackRight() { return L.slider.right - P(8); }

static int AlphaToX(int alpha)
{
    int span = TrackRight() - TrackLeft();
    return TrackLeft() + (int)((alpha - 25) * span / 230.0 + 0.5);
}

static int XToAlpha(int x)
{
    int span = TrackRight() - TrackLeft();
    double t = (double)(x - TrackLeft()) / span;
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    int a = 25 + (int)(t * 230 + 0.5);
    // 吸附到 5 的倍数
    a = 25 + (int)(((a - 25) / 5.0) + 0.5) * 5;
    if (a < 25) a = 25;
    if (a > 255) a = 255;
    return a;
}

// ---------------- 绘制 ----------------
static void DrawCheck(HDC dc, const RECT& area, bool on)
{
    int s = P(15);
    RECT box{ area.left, area.top + (area.bottom - area.top - s) / 2,
              area.left + s, area.top + (area.bottom - area.top - s) / 2 + s };
    RoundBox(dc, box, P(3), COL_FIELD, on ? COL_ACCENT : COL_BORDER);
    if (!on) return;
    HPEN pn = CreatePen(PS_SOLID, P(2), COL_ACCENT);
    HGDIOBJ old = SelectObject(dc, pn);
    int l = box.left, t = box.top, w = box.right - box.left, h = box.bottom - box.top;
    MoveToEx(dc, l + w * 30 / 100, t + h * 55 / 100, nullptr);
    LineTo(dc, l + w * 45 / 100, t + h * 72 / 100);
    LineTo(dc, l + w * 76 / 100, t + h * 30 / 100);
    SelectObject(dc, old);
    DeleteObject(pn);
}

static void Paint(HDC dc, int W, int H)
{
    RECT all{ 0, 0, W, H };
    FillRGB(dc, all, COL_BG);

    // 外框
    {
        HBRUSH br = (HBRUSH)GetStockObject(NULL_BRUSH);
        HPEN   pn = CreatePen(PS_SOLID, 1, COL_BORDER);
        HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pn);
        RoundRect(dc, 0, 0, W, H, P(20), P(20));
        SelectObject(dc, ob); SelectObject(dc, op);
        DeleteObject(pn);
    }

    int x = P(26), r = W - P(26);

    // 标题
    Text(dc, L"设置", { x, P(16), x + P(240), P(44) }, COL_TEXT, g_fTitle);
    Text(dc, L"Screenshotool", { x, P(46), x + P(240), P(64) }, COL_SUB, g_fSmall);

    // 关闭按钮
    {
        COLORREF cc = (g_hover == ID_BTN_CLOSE) ? COL_TEXT : COL_SUB;
        HPEN pn = CreatePen(PS_SOLID, P(2), cc);
        HGDIOBJ old = SelectObject(dc, pn);
        int cx = (L.btnClose.left + L.btnClose.right) / 2;
        int cy = (L.btnClose.top + L.btnClose.bottom) / 2;
        int k = P(6);
        MoveToEx(dc, cx - k, cy - k, nullptr); LineTo(dc, cx + k, cy + k);
        MoveToEx(dc, cx + k, cy - k, nullptr); LineTo(dc, cx - k, cy + k);
        SelectObject(dc, old);
        DeleteObject(pn);
    }

    // 分隔线
    {
        RECT line{ P(1), P(76), W - P(1), P(77) };
        FillRGB(dc, line, COL_BORDER);
    }

    // ---- 快捷键 ----
    Text(dc, L"快捷键", { x, P(88), x + P(200), P(106) }, COL_SUB, g_fSmall);

    Text(dc, L"截图", { x, P(114), x + P(86), P(144) }, COL_TEXT, g_fUi);
    {
        bool rec = (g_hotRec == 1);
        RoundBox(dc, L.hotShot, P(6), COL_FIELD, rec ? COL_ACCENT : COL_BORDER);
        std::wstring t = rec ? L"按下新的组合键…" : (d.hotShot.empty() ? L"未设置" : d.hotShot);
        RECT tr = L.hotShot; tr.left += P(12);
        Text(dc, t.c_str(), tr, rec ? COL_ACCENT : (d.hotShot.empty() ? COL_SUB : COL_TEXT), g_fUi);
    }
    Text(dc, L"点击可重新录制", { x + P(252), P(114), x + P(420), P(144) }, COL_SUB, g_fHint);

    Text(dc, L"贴图剪贴板", { x, P(154), x + P(90), P(184) }, COL_TEXT, g_fUi);
    {
        bool rec = (g_hotRec == 2);
        RoundBox(dc, L.hotPin, P(6), COL_FIELD, rec ? COL_ACCENT : COL_BORDER);
        std::wstring t = rec ? L"按下新的组合键…" : (d.hotPin.empty() ? L"未设置" : d.hotPin);
        RECT tr = L.hotPin; tr.left += P(12);
        Text(dc, t.c_str(), tr, rec ? COL_ACCENT : (d.hotPin.empty() ? COL_SUB : COL_TEXT), g_fUi);
    }
    // 快捷键相关的提示/报错占用右侧空白，不挤按钮
    if (!g_err.empty())
        Text(dc, g_err.c_str(), { x + P(252), P(154), r, P(184) }, COL_ERR, g_fHint);

    // ---- 截图后 ----
    Text(dc, L"截图后（Enter 的动作）", { x, P(200), x + P(300), P(218) }, COL_SUB, g_fSmall);
    const wchar_t* cards[4] = { L"复制到剪贴板", L"直接保存文件", L"贴到屏幕上", L"什么都不做" };
    for (int i = 0; i < 4; ++i) {
        bool sel = (d.action == i);
        COLORREF fill = sel ? COL_ACC_DARK : (g_hover == ID_ACT0 + i ? COL_PANEL_H : COL_PANEL);
        RoundBox(dc, L.act[i], P(8), fill, sel ? COL_ACCENT : COL_BORDER, sel ? P(2) : 1);
        RECT tr = L.act[i];
        Text(dc, cards[i], tr, sel ? COL_TEXT : COL_CARD, g_fUi, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // ---- 保存 ----
    Text(dc, L"保存", { x, P(300), x + P(200), P(318) }, COL_SUB, g_fSmall);
    Text(dc, L"保存目录", { x, P(326), x + P(88), P(356) }, COL_TEXT, g_fUi);
    RoundBox(dc, L.dirField, P(6), COL_FIELD, COL_BORDER);
    RoundBox(dc, L.browse, P(6), g_hover == ID_BROWSE ? COL_PANEL_H : COL_PANEL, COL_BORDER);
    Text(dc, L"浏览…", L.browse, COL_TEXT, g_fUi, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    Text(dc, L"文件名", { x, P(366), x + P(88), P(396) }, COL_TEXT, g_fUi);
    RoundBox(dc, L.nameField, P(6), COL_FIELD, COL_BORDER);

    // 变量提示 / 示例
    {
        wchar_t buf[1024] = {};
        if (g_edName) GetWindowTextW(g_edName, buf, 1024);
        std::wstring tpl = buf;
        bool bad = tpl.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos;
        std::wstring hint = L"可用变量 {yyyy} {MM} {dd} {HH} {mm} {ss}　示例：";
        hint += ExpandNameTemplate(tpl.empty() ? L"Screenshot" : tpl);
        hint += L".png";
        if (bad) {
            hint = L"文件名不能包含 \\ / : * ? \" < > |，保存时会自动换成下划线";
            Text(dc, hint.c_str(), { x, P(402), r, P(422) }, COL_ERR, g_fHint);
        } else {
            Text(dc, hint.c_str(), { x, P(402), r, P(422) }, COL_SUB, g_fHint);
        }
    }

    // ---- 贴图 ----
    Text(dc, L"贴图", { x, P(436), x + P(200), P(454) }, COL_SUB, g_fSmall);

    {
        int cy = (L.slider.top + L.slider.bottom) / 2;
        RECT base{ TrackLeft(), cy - P(2), TrackRight(), cy + P(2) };
        FillRGB(dc, base, COL_TRACK);
        int kx = AlphaToX(d.alpha);
        RECT fill{ TrackLeft(), cy - P(2), kx, cy + P(2) };
        FillRGB(dc, fill, COL_ACCENT);

        HBRUSH br = CreateSolidBrush(COL_KNOB);
        HPEN   pn = CreatePen(PS_SOLID, P(2), COL_ACCENT);
        HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pn);
        Ellipse(dc, kx - P(7), cy - P(7), kx + P(7), cy + P(7));
        SelectObject(dc, ob); SelectObject(dc, op);
        DeleteObject(br); DeleteObject(pn);

        wchar_t pct[16];
        swprintf_s(pct, L"%d%%", (int)((d.alpha * 100 + 127) / 255));
        Text(dc, pct, { L.slider.right + P(8), L.slider.top, L.slider.right + P(90), L.slider.bottom },
             COL_TEXT, g_fUi);
        Text(dc, L"默认不透明度", { x, L.slider.top, L.slider.left - P(4), L.slider.bottom },
             COL_TEXT, g_fUi);
    }

    DrawCheck(dc, L.chkTop, d.topmost);
    {
        RECT tr = L.chkTop; tr.left += P(24);
        Text(dc, L"贴图窗口始终置顶", tr, COL_TEXT, g_fUi);
    }

    // ---- 界面主题（影响截图时的工具栏 / 面板 / 提示） ----
    Text(dc, L"界面主题", L.lblTheme, COL_TEXT, g_fUi);
    {
        bool dark = (d.theme == 0);
        RoundBox(dc, L.themeDark, P(6), dark ? COL_ACC_DARK : (g_hover == ID_THEME_DARK ? COL_PANEL_H : COL_PANEL),
                 dark ? COL_ACCENT : COL_BORDER, dark ? P(2) : 1);
        Text(dc, L"深色", L.themeDark, dark ? COL_TEXT : COL_SUB, g_fSmall,
             DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        RoundBox(dc, L.themeLight, P(6), !dark ? COL_ACC_DARK : (g_hover == ID_THEME_LIGHT ? COL_PANEL_H : COL_PANEL),
                 !dark ? COL_ACCENT : COL_BORDER, !dark ? P(2) : 1);
        Text(dc, L"浅色", L.themeLight, !dark ? COL_TEXT : COL_SUB, g_fSmall,
             DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // ---- 通用 ----
    Text(dc, L"通用", { x, P(534), x + P(200), P(552) }, COL_SUB, g_fSmall);
    DrawCheck(dc, L.chkAuto, d.autostart);
    {
        RECT tr = L.chkAuto; tr.left += P(24);
        Text(dc, L"开机自启", tr, COL_TEXT, g_fUi);
    }

    // ---- 按钮 ----
    Text(dc, L"恢复默认", L.btnDefault, g_hover == ID_BTN_DEFAULT ? COL_TEXT : COL_SUB, g_fSmall);

    RoundBox(dc, L.btnCancel, P(6), g_hover == ID_BTN_CANCEL ? COL_PANEL_H : COL_PANEL, COL_BORDER);
    Text(dc, L"取消", L.btnCancel, COL_TEXT, g_fUi, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    RoundBox(dc, L.btnSave, P(6), g_hover == ID_BTN_SAVE ? COL_SAVEHOV : COL_ACCENT, COL_ACCENT);
    {
        HFONT f = g_fUi;
        Text(dc, L"保存", L.btnSave, COL_BTNTEXT, f, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
}

// ---------------- 交互 ----------------
static int HitTest(POINT p)
{
    if (InRect(L.btnClose, p)) return ID_BTN_CLOSE;
    if (InRect(L.btnSave, p)) return ID_BTN_SAVE;
    if (InRect(L.btnCancel, p)) return ID_BTN_CANCEL;
    if (InRect(L.btnDefault, p)) return ID_BTN_DEFAULT;
    if (InRect(L.hotShot, p)) return ID_HOT_SHOT;
    if (InRect(L.hotPin, p)) return ID_HOT_PIN;
    for (int i = 0; i < 4; ++i) if (InRect(L.act[i], p)) return ID_ACT0 + i;
    if (InRect(L.browse, p)) return ID_BROWSE;
    {
        RECT s = L.slider;
        s.top -= P(10); s.bottom += P(10); s.left -= P(6); s.right += P(6);
        if (InRect(s, p)) return ID_SLIDER;
    }
    if (InRect(L.chkTop, p)) return ID_CHK_TOP;
    if (InRect(L.chkAuto, p)) return ID_CHK_AUTO;
    if (InRect(L.themeDark, p)) return ID_THEME_DARK;
    if (InRect(L.themeLight, p)) return ID_THEME_LIGHT;
    return 0;
}

static bool IsModVk(UINT vk)
{
    return vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN;
}

static void HandleRecord(UINT vk)
{
    if (vk == VK_ESCAPE) { g_hotRec = 0; g_err.clear(); InvalidateRect(g_sw, nullptr, FALSE); return; }
    if (IsModVk(vk)) return;

    if (vk == VK_DELETE || vk == VK_BACK) {
        if (g_hotRec == 1) d.hotShot.clear(); else d.hotPin.clear();
        g_hotRec = 0; g_err.clear();
        InvalidateRect(g_sw, nullptr, FALSE);
        return;
    }

    UINT mods = 0;
    if (GetKeyState(VK_CONTROL) & 0x8000) mods |= MOD_CONTROL;
    if (GetKeyState(VK_MENU) & 0x8000)    mods |= MOD_ALT;
    if (GetKeyState(VK_SHIFT) & 0x8000)   mods |= MOD_SHIFT;
    if (((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000)) mods |= MOD_WIN;

    bool fnKey = (vk >= VK_F1 && vk <= VK_F24) || vk == VK_SNAPSHOT;
    if (!fnKey && (mods & (MOD_CONTROL | MOD_ALT | MOD_WIN)) == 0) {
        g_err = L"字母/数字键要配合 Ctrl、Alt 或 Win 使用";
        InvalidateRect(g_sw, nullptr, FALSE);
        return;
    }

    std::wstring s = FormatHotkey(mods, vk);
    if (s.empty()) {
        g_err = L"这个键不支持，换一个试试";
        InvalidateRect(g_sw, nullptr, FALSE);
        return;
    }

    if (g_hotRec == 1) d.hotShot = s; else d.hotPin = s;
    g_hotRec = 0;
    g_err.clear();
    InvalidateRect(g_sw, nullptr, FALSE);
    LogF("settings: record hotkey [%ls]", s.c_str());
}

static bool PickFolder(HWND owner, std::wstring& out)
{
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&dlg)))) return false;

    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);

    bool ok = false;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR p = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) {
                out = p;
                CoTaskMemFree(p);
                ok = true;
            }
            item->Release();
        }
    }
    dlg->Release();

    // 现代文件夹选择器会把 shell 命名空间栈载进本进程（实测 +11 MB），用完尽量还回去
    CoFreeUnusedLibraries();
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
    return ok;
}

static void LoadDraft()
{
    g_S = g_S > 0 ? g_S : 1.0f;
    d.dir       = g_cfg.saveDir.empty() ? DefaultSaveDir() : g_cfg.saveDir;
    d.name      = g_cfg.nameTemplate;
    d.hotShot   = g_cfg.hotkeyShot;
    d.hotPin    = g_cfg.hotkeyPin;
    d.action    = g_cfg.afterAction;
    d.alpha     = g_cfg.pinAlpha;
    d.topmost   = g_cfg.pinTopmost;
    d.autostart = IsAutoStartEnabled();
    d.theme     = g_cfg.theme;
    g_hotRec = 0;
    g_err.clear();

    if (g_edDir)  SetWindowTextW(g_edDir, d.dir.c_str());
    if (g_edName) SetWindowTextW(g_edName, d.name.c_str());
}

static void ResetDraft()
{
    d.dir       = DefaultSaveDir();
    d.name      = L"Screenshot_{yyyy}{MM}{dd}_{HH}{mm}{ss}";
    d.hotShot   = L"F2";
    d.hotPin    = L"F3";
    d.action    = ACT_COPY;
    d.alpha     = 255;
    d.topmost   = true;
    d.autostart = false;
    d.theme     = 0;
    g_err.clear();
    g_hotRec = 0;
    if (g_edDir)  SetWindowTextW(g_edDir, d.dir.c_str());
    if (g_edName) SetWindowTextW(g_edName, d.name.c_str());
    if (g_sw) RedrawWindow(g_sw, nullptr, nullptr,
                           RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    LogF("settings: draft reset to defaults");
}

static void Commit()
{
    wchar_t nbuf[1024] = {};
    GetWindowTextW(g_edName, nbuf, 1024);
    std::wstring name = nbuf;
    if (name.empty()) {
        g_err = L"文件名不能为空";
        InvalidateRect(g_sw, nullptr, FALSE);
        return;
    }

    wchar_t dbuf[1024] = {};
    GetWindowTextW(g_edDir, dbuf, 1024);
    std::wstring dir = dbuf;

    std::wstring oldShot = g_cfg.hotkeyShot, oldPin = g_cfg.hotkeyPin;
    bool hotChanged = (oldShot != d.hotShot) || (oldPin != d.hotPin);
    g_cfg.hotkeyShot = d.hotShot;
    g_cfg.hotkeyPin  = d.hotPin;
    if (hotChanged) {
        int rc = ApplyHotkeys();
        // 只有「这次改的那个键」被占用才拦下；另一个键本来就被别的程序占着不该挡住保存
        bool block = (rc == 1 && d.hotShot != oldShot)
                  || (rc == 2 && d.hotPin  != oldPin)
                  || rc == 3;
        if (block) {
            g_cfg.hotkeyShot = oldShot;
            g_cfg.hotkeyPin  = oldPin;
            ApplyHotkeys();
            g_err = rc == 1 ? L"截图快捷键已被别的程序占用，换一个"
                  : rc == 2 ? L"贴图快捷键已被别的程序占用，换一个"
                            : L"快捷键写法无效";
            InvalidateRect(g_sw, nullptr, FALSE);
            return;
        }
    }

    g_cfg.saveDir      = (dir == DefaultSaveDir()) ? L"" : dir;
    g_cfg.nameTemplate = name;
    g_cfg.afterAction  = d.action;
    g_cfg.pinAlpha     = d.alpha;
    g_cfg.pinTopmost   = d.topmost;
    g_cfg.theme        = d.theme;
    g_lightTheme       = (d.theme == 1);

    SaveSettings();
    SetPinsTopmost(d.topmost);
    if (d.autostart != IsAutoStartEnabled()) SetAutoStartEnabled(d.autostart);
    UpdateTrayTip();

    LogF("settings applied (action=%d alpha=%d topmost=%d autostart=%d theme=%d)",
         g_cfg.afterAction, g_cfg.pinAlpha, (int)g_cfg.pinTopmost, (int)d.autostart, g_cfg.theme);

    DestroyWindow(g_sw);
}

// ---------------- EDIT 子类 ----------------
static LRESULT CALLBACK EditProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    // 点进/切到输入框时，取消“录制快捷键”状态，否则按键会被两个地方同时抢
    if (m == WM_SETFOCUS && g_hotRec) {
        g_hotRec = 0;
        g_err.clear();
        if (g_sw) InvalidateRect(g_sw, nullptr, FALSE);
    }
    if (m == WM_KEYDOWN) {
        if (w == VK_RETURN) { PostMessageW(g_sw, WM_COMMAND, ID_BTN_SAVE, 0); return 0; }
        if (w == VK_ESCAPE) { PostMessageW(g_sw, WM_COMMAND, ID_BTN_CANCEL, 0); return 0; }
        if (w == VK_TAB) {
            SetFocus(h == g_edDir ? g_edName : g_edDir);
            return 0;
        }
    }
    if (m == WM_CHAR && (w == 9 || w == 13 || w == 27)) return 0;
    return CallWindowProcW(g_oldEditProc, h, m, w, l);
}

// ---------------- 窗口过程 ----------------
static void CreateChildren(HWND hwnd)
{
    RECT er = L.dirField;
    InflateRect(&er, -P(1), -P(1));
    int th = P(20);
    RECT e1 = { er.left + P(8), er.top + (er.bottom - er.top - th) / 2, er.right - P(4), er.top + (er.bottom - er.top - th) / 2 + th };

    RECT nr = L.nameField;
    InflateRect(&nr, -P(1), -P(1));
    RECT e2 = { nr.left + P(8), nr.top + (nr.bottom - nr.top - th) / 2, nr.right - P(4), nr.top + (nr.bottom - nr.top - th) / 2 + th };

    g_edDir = CreateWindowExW(0, L"EDIT", L"",
                              WS_CHILD | WS_VISIBLE | ES_LEFT | ES_AUTOHSCROLL,
                              e1.left, e1.top, e1.right - e1.left, e1.bottom - e1.top,
                              hwnd, (HMENU)(INT_PTR)ID_EDIT_DIR, nullptr, nullptr);

    g_edName = CreateWindowExW(0, L"EDIT", L"",
                               WS_CHILD | WS_VISIBLE | ES_LEFT | ES_AUTOHSCROLL,
                               e2.left, e2.top, e2.right - e2.left, e2.bottom - e2.top,
                               hwnd, (HMENU)(INT_PTR)ID_EDIT_NAME, nullptr, nullptr);

    SendMessageW(g_edDir,  EM_SETLIMITTEXT, 1000, 0);
    SendMessageW(g_edName, EM_SETLIMITTEXT, 200, 0);
    SendMessageW(g_edDir,  EM_SETMARGINS, EC_LEFTMARGIN, 0);
    SendMessageW(g_edName, EM_SETMARGINS, EC_LEFTMARGIN, 0);

    for (HWND h : { g_edDir, g_edName }) {
        SendMessageW(h, WM_SETFONT, (WPARAM)g_fUi, TRUE);
        if (!g_oldEditProc) g_oldEditProc = (WNDPROC)SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)EditProc);
        else SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)EditProc);
    }
}

static void BuildFonts()
{
    auto mk = [](int px, int weight) {
        return CreateFontW(-(int)(px * g_S + 0.5f), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    };
    if (g_fTitle) DeleteObject(g_fTitle);
    if (g_fUi)    DeleteObject(g_fUi);
    if (g_fSmall) DeleteObject(g_fSmall);
    if (g_fHint)  DeleteObject(g_fHint);

    g_fTitle = mk(18, FW_SEMIBOLD);
    g_fUi    = mk(13, FW_NORMAL);
    g_fSmall = mk(12, FW_NORMAL);
    g_fHint  = mk(11, FW_NORMAL);
}

// EDIT 子窗的底色画刷：主题变了就地重建，避免残留上一套配色
static HBRUSH FieldBrush()
{
    static COLORREF cached = 0;
    static bool hasCache = false;
    if (!g_brField || !hasCache || cached != COL_FIELD) {
        if (g_brField) DeleteObject(g_brField);
        g_brField = CreateSolidBrush(COL_FIELD);
        cached = COL_FIELD;
        hasCache = true;
    }
    return g_brField;
}

static void RepaintAll(HWND hwnd)
{
    RedrawWindow(hwnd, nullptr, nullptr,
                 RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
}
static LRESULT CALLBACK SettingsProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;

    case WM_SIZE: {
        int W = LOWORD(lp), H = HIWORD(lp);
        HRGN rgn = CreateRoundRectRgn(0, 0, W + 1, H + 1, P(20), P(20));
        SetWindowRgn(hwnd, rgn, TRUE);
        return 0;
    }

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HGDIOBJ old = SelectObject(mem, bmp);
        Paint(mem, rc.right, rc.bottom);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetTextColor(dc, COL_TEXT);
        SetBkColor(dc, COL_FIELD);
        return (LRESULT)FieldBrush();
    }

    case WM_COMMAND:
        if (HIWORD(wp) == EN_CHANGE) {
            if (LOWORD(wp) == ID_EDIT_NAME) InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (LOWORD(wp) == ID_BTN_SAVE)   { Commit(); return 0; }
        if (LOWORD(wp) == ID_BTN_CANCEL) { DestroyWindow(hwnd); return 0; }
        return 0;

    case WM_NCHITTEST: {
        LRESULT hit = DefWindowProcW(hwnd, msg, wp, lp);
        if (hit == HTCLIENT) {
            POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ScreenToClient(hwnd, &p);
            if (p.y < P(76) && !InRect(L.btnClose, p)) return HTCAPTION;
        }
        return hit;
    }

    case WM_MOUSEMOVE: {
        POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (g_dragAlpha && (GetCapture() == hwnd)) {
            int a = XToAlpha(p.x);
            if (a != d.alpha) { d.alpha = a; InvalidateRect(hwnd, nullptr, FALSE); }
            return 0;
        }
        int id = HitTest(p);
        if (id != g_hover) {
            g_hover = id;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&tme);
        return 0;
    }

    case WM_MOUSELEAVE:
        if (g_hover) { g_hover = 0; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;

    case WM_LBUTTONDOWN: {
        POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        SetFocus(hwnd);
        if (g_hotRec) { g_hotRec = 0; g_err.clear(); InvalidateRect(hwnd, nullptr, FALSE); }

        int id = HitTest(p);
        switch (id) {
        case ID_BTN_CLOSE:
        case ID_BTN_CANCEL:
            DestroyWindow(hwnd);
            return 0;
        case ID_BTN_SAVE:
            Commit();
            return 0;
        case ID_BTN_DEFAULT:
            ResetDraft();
            return 0;
        case ID_HOT_SHOT:
            g_hotRec = 1; InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case ID_HOT_PIN:
            g_hotRec = 2; InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case ID_ACT0: case ID_ACT1: case ID_ACT2: case ID_ACT3:
            d.action = id - ID_ACT0;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case ID_BROWSE: {
            std::wstring picked;
            if (PickFolder(hwnd, picked) && g_edDir) {
                SetWindowTextW(g_edDir, picked.c_str());
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case ID_SLIDER:
            g_dragAlpha = true;
            SetCapture(hwnd);
            d.alpha = XToAlpha(p.x);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case ID_CHK_TOP:
            d.topmost = !d.topmost;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case ID_CHK_AUTO:
            d.autostart = !d.autostart;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case ID_THEME_DARK:
        case ID_THEME_LIGHT:
            d.theme = (id == ID_THEME_LIGHT) ? 1 : 0;
            RepaintAll(hwnd);     // 本窗口立即预览，保存后才影响截图界面
            return 0;
        default:
            return 0;
        }
    }

    case WM_LBUTTONUP:
        if (g_dragAlpha) {
            g_dragAlpha = false;
            if (GetCapture() == hwnd) ReleaseCapture();
        }
        return 0;

    case WM_KEYDOWN:
        if (g_hotRec) { HandleRecord((UINT)wp); return 0; }
        if (wp == VK_ESCAPE) { DestroyWindow(hwnd); return 0; }
        if (wp == VK_RETURN) { Commit(); return 0; }
        if (wp == VK_TAB) { SetFocus(g_edDir); return 0; }
        return 0;

    case WM_SYSKEYDOWN:
        if (g_hotRec) { HandleRecord((UINT)wp); return 0; }
        break;

    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        if (GetCapture() == hwnd) ReleaseCapture();
        g_sw = nullptr;
        g_edDir = nullptr;
        g_edName = nullptr;
        g_dragAlpha = false;
        g_hotRec = 0;
        g_hover = 0;
        LogF("settings window closed");
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool SettingsVisible()
{
    return g_sw && IsWindow(g_sw) && IsWindowVisible(g_sw);
}

void OpenSettings()
{
    if (SettingsVisible()) {
        SetForegroundWindow(g_sw);
        return;
    }

    static bool clsReady = false;
    if (!clsReady) {
        WNDCLASSEXW wc{ sizeof(wc) };
        wc.style         = CS_HREDRAW | CS_VREDRAW | CS_DROPSHADOW;
        wc.lpfnWndProc   = SettingsProc;
        wc.hInstance     = GetModuleHandleW(nullptr);
        wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kCls;
        wc.hIcon         = (HICON)LoadImageW(wc.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                             GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON),
                                             LR_SHARED | LR_DEFAULTSIZE);
        if (!RegisterClassExW(&wc)) {
            LogF("settings: RegisterClass failed");
            return;
        }
        clsReady = true;
    }


    POINT pt;
    GetCursorPos(&pt);
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(mon, &mi);
    int cx = (mi.rcWork.left + mi.rcWork.right) / 2;
    int cy = (mi.rcWork.top + mi.rcWork.bottom) / 2;

    g_S = 1.0f;
    g_sw = CreateWindowExW(WS_EX_TOOLWINDOW, kCls, L"设置",
                           WS_POPUP | WS_SYSMENU | WS_CLIPCHILDREN,
                           cx - 310, cy - 330, 620, 660,
                           nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!g_sw) {
        LogF("settings: CreateWindow failed (%lu)", GetLastError());
        return;
    }

    UINT dpi = GetDpiForWindow(g_sw);
    if (dpi < 72) dpi = 96;
    g_S = dpi / 96.0f;

    int W = P(620), H = P(660);
    SetWindowPos(g_sw, nullptr, cx - W / 2, cy - H / 2, W, H, SWP_NOZORDER | SWP_NOACTIVATE);
    ComputeLayout(W, H);
    BuildFonts();
    CreateChildren(g_sw);
    LoadDraft();

    ShowWindow(g_sw, SW_SHOWNORMAL);
    SetForegroundWindow(g_sw);
    LogF("settings window opened, dpi=%u scale=%.2f", dpi, g_S);
}
