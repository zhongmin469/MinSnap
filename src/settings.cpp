// 配置读写 + 截图后动作 + 文件名模板
#include "app.h"
#include <shlobj.h>
#include <cstdio>
#include <cstdlib>
#include <cwctype>

Settings   g_cfg;
std::wstring g_iniPath;

static std::wstring ExeDir()
{
    wchar_t p[MAX_PATH]{};
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    wchar_t* s = wcsrchr(p, L'\\');
    if (s) *s = L'\0';
    return p;
}

static std::wstring TrimW(const std::wstring& s)
{
    size_t b = s.find_first_not_of(L" \t\r\n");
    if (b == std::wstring::npos) return L"";
    size_t e = s.find_last_not_of(L" \t\r\n");
    return s.substr(b, e - b + 1);
}

static std::wstring ReadTextFile(const std::wstring& path)
{
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return L"";

    DWORD size = GetFileSize(f, nullptr);
    if (size == INVALID_FILE_SIZE || size > 64 * 1024) { CloseHandle(f); return L""; }

    std::string bytes(size, '\0');
    DWORD got = 0;
    ReadFile(f, &bytes[0], size, &got, nullptr);
    CloseHandle(f);
    bytes.resize(got);

    size_t off = 0;
    if (bytes.size() >= 3 && (BYTE)bytes[0] == 0xEF && (BYTE)bytes[1] == 0xBB && (BYTE)bytes[2] == 0xBF) off = 3;

    int need = MultiByteToWideChar(CP_UTF8, 0, bytes.data() + off, (int)(bytes.size() - off), nullptr, 0);
    if (need <= 0) return L"";
    std::wstring out(need, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, bytes.data() + off, (int)(bytes.size() - off), &out[0], need);
    return out;
}

static bool WriteTextFile(const std::wstring& path, const std::wstring& text)
{
    int need = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), nullptr, 0, nullptr, nullptr);
    std::string bytes("\xEF\xBB\xBF", 3);
    bytes.resize(3 + need);
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), &bytes[3], need, nullptr, nullptr);

    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    bool ok = WriteFile(f, bytes.data(), (DWORD)bytes.size(), &wrote, nullptr) != FALSE;
    CloseHandle(f);
    return ok;
}

std::wstring DefaultSaveDir()
{
    std::wstring dir;
    PWSTR pics = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &pics)) && pics) {
        dir = pics;
        CoTaskMemFree(pics);
    } else {
        dir = ExeDir();
    }
    dir += L"\\MinSnap";
    return dir;
}

static const wchar_t* ActionName(int a)
{
    switch (a) {
    case ACT_SAVE:  return L"save";
    case ACT_PIN:   return L"pin";
    case ACT_CLOSE: return L"none";
    default:        return L"copy";
    }
}

static int ActionFromName(const std::wstring& s)
{
    if (s == L"save") return ACT_SAVE;
    if (s == L"pin") return ACT_PIN;
    if (s == L"none") return ACT_CLOSE;
    return ACT_COPY;
}

void LoadSettings()
{
    g_cfg.saveDir = L"";
    g_cfg.nameTemplate = L"MinSnap_{yyyy}{MM}{dd}_{HH}{mm}{ss}";
    g_cfg.afterAction = ACT_COPY;
    g_cfg.pinAlpha = 255;
    g_cfg.hotkeyShot = L"F2";
    g_cfg.hotkeyPin = L"F3";
    g_cfg.pinTopmost = true;
    g_cfg.theme = 0;
    g_cfg.recFps = 15;
    g_cfg.recCapFps = 30;
    g_cfg.recScale = 100;
    g_cfg.recCursor = true;
    g_cfg.recCountdown = 3;
    g_cfg.recMaxSec = 120;
    g_cfg.recMaxMb = 200;
    g_cfg.recLoop = 0;
    g_cfg.recAfter = 1;

    g_iniPath = ExeDir() + L"\\MinSnap.ini";

    std::wstring text = ReadTextFile(g_iniPath);
    if (text.empty()) {
        LogF("settings: no ini, using defaults");
        return;
    }

    bool cfgVer = false;  // ini 是否已经被新版写过（用于一次性迁移）

    size_t pos = 0;
    while (pos <= text.size()) {
        size_t nl = text.find(L'\n', pos);
        std::wstring line = text.substr(pos, (nl == std::wstring::npos ? text.size() : nl) - pos);
        pos = (nl == std::wstring::npos) ? text.size() + 1 : nl + 1;

        line = TrimW(line);
        if (line.empty() || line[0] == L'#' || line[0] == L';' || line[0] == L'[') continue;
        size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) continue;

        std::wstring k = TrimW(line.substr(0, eq));
        std::wstring v = TrimW(line.substr(eq + 1));

        if (k == L"save_dir") g_cfg.saveDir = v;
        else if (k == L"name_template") g_cfg.nameTemplate = v.empty() ? L"MinSnap_{yyyy}{MM}{dd}_{HH}{mm}{ss}" : v;
        else if (k == L"after_action") g_cfg.afterAction = ActionFromName(v);
        else if (k == L"pin_alpha") g_cfg.pinAlpha = (int)std::wcstol(v.c_str(), nullptr, 10);
        else if (k == L"hotkey_shot") g_cfg.hotkeyShot = v;
        else if (k == L"hotkey_pin") g_cfg.hotkeyPin = v;
        else if (k == L"pin_topmost") g_cfg.pinTopmost = (v != L"0" && v != L"false");
        else if (k == L"theme") g_cfg.theme = (v == L"light") ? 1 : 0;
        else if (k == L"rec_fps") g_cfg.recFps = (int)std::wcstol(v.c_str(), nullptr, 10);
        else if (k == L"rec_cap_fps") g_cfg.recCapFps = (int)std::wcstol(v.c_str(), nullptr, 10);
        else if (k == L"rec_scale") g_cfg.recScale = (int)std::wcstol(v.c_str(), nullptr, 10);
        else if (k == L"rec_cursor") g_cfg.recCursor = (v != L"0" && v != L"false");
        else if (k == L"rec_countdown") g_cfg.recCountdown = (int)std::wcstol(v.c_str(), nullptr, 10);
        else if (k == L"rec_max_sec") g_cfg.recMaxSec = (int)std::wcstol(v.c_str(), nullptr, 10);
        else if (k == L"rec_max_mb") g_cfg.recMaxMb = (int)std::wcstol(v.c_str(), nullptr, 10);
        else if (k == L"rec_loop") g_cfg.recLoop = (int)std::wcstol(v.c_str(), nullptr, 10);
        else if (k == L"rec_after") g_cfg.recAfter = (int)std::wcstol(v.c_str(), nullptr, 10);
        else if (k == L"cfg_ver") cfgVer = true;
    }

    // 一次性迁移：老 ini 里没人动过的默认 F1 → F2（自己改成别的键位不受影响）
    // 同时写入 cfg_ver：已迁移的旧 ini 不再被改写 F1→F2
    g_lightTheme = (g_cfg.theme == 1);
    if (g_cfg.pinAlpha < 25) g_cfg.pinAlpha = 25;
    if (g_cfg.pinAlpha > 255) g_cfg.pinAlpha = 255;

    // 录制参数兜底：ini 被手改坏了也别把定时器带进非法值
    if (g_cfg.recFps < 10 || g_cfg.recFps > 25) g_cfg.recFps = 15;
    if (g_cfg.recCapFps != 60) g_cfg.recCapFps = 30;
    if (g_cfg.recScale != 100 && g_cfg.recScale != 75 && g_cfg.recScale != 50 && g_cfg.recScale != 0)
        g_cfg.recScale = 100;
    if (g_cfg.recCountdown != 0 && g_cfg.recCountdown != 3 && g_cfg.recCountdown != 5)
        g_cfg.recCountdown = 3;
    if (g_cfg.recMaxSec < 10 || g_cfg.recMaxSec > 600) g_cfg.recMaxSec = 120;
    if (g_cfg.recMaxMb < 10 || g_cfg.recMaxMb > 2000) g_cfg.recMaxMb = 200;
    if (g_cfg.recLoop != 1 && g_cfg.recLoop != 3) g_cfg.recLoop = 0;

    if (!cfgVer) {
        bool flip = (g_cfg.hotkeyShot == L"F1");
        if (flip) g_cfg.hotkeyShot = L"F2";
        SaveSettings();
        LogF("settings: migrate cfg_ver=2%s", flip ? ", hotkey_shot F1 -> F2" : "");
    }

    LogF("settings: dir=%ls action=%ls alpha=%d hot=%ls/%ls topmost=%d theme=%ls",
         g_cfg.saveDir.empty() ? L"(default)" : g_cfg.saveDir.c_str(),
         ActionName(g_cfg.afterAction), g_cfg.pinAlpha,
         g_cfg.hotkeyShot.c_str(), g_cfg.hotkeyPin.c_str(), (int)g_cfg.pinTopmost,
         g_cfg.theme ? L"light" : L"dark");
}

void SaveSettings()
{
    std::wstring out;
    out += L"# MinSnap 配置（UTF-8）\n";
    out += L"# save_dir 留空 = 图片\\MinSnap\n";
    out += L"# after_action: copy | save | pin | none\n";
    out += L"# name_template 可用 {yyyy} {MM} {dd} {HH} {mm} {ss}\n";
    out += L"# hotkey_shot / hotkey_pin 例：F1、Alt+A、Ctrl+Shift+S；留空 = 不注册\n\n";
    out += L"[general]\n";
    out += L"save_dir=" + g_cfg.saveDir + L"\n";
    out += L"name_template=" + g_cfg.nameTemplate + L"\n";
    out += std::wstring(L"after_action=") + ActionName(g_cfg.afterAction) + L"\n";
    wchar_t buf[32];
    swprintf_s(buf, L"%d", g_cfg.pinAlpha);
    out += std::wstring(L"pin_alpha=") + buf + L"\n";
    out += L"hotkey_shot=" + g_cfg.hotkeyShot + L"\n";
    out += L"hotkey_pin=" + g_cfg.hotkeyPin + L"\n";
    out += std::wstring(L"pin_topmost=") + (g_cfg.pinTopmost ? L"1" : L"0") + L"\n";
    out += std::wstring(L"theme=") + (g_cfg.theme ? L"light" : L"dark") + L"\n";
    out += L"cfg_ver=3\n";
    out += L"\n[record]\n";
    swprintf_s(buf, L"%d", g_cfg.recFps);
    out += std::wstring(L"rec_fps=") + buf + L"\n";
    swprintf_s(buf, L"%d", g_cfg.recCapFps);
    out += std::wstring(L"rec_cap_fps=") + buf + L"\n";
    swprintf_s(buf, L"%d", g_cfg.recScale);
    out += std::wstring(L"rec_scale=") + buf + L"\n";
    out += std::wstring(L"rec_cursor=") + (g_cfg.recCursor ? L"1" : L"0") + L"\n";
    swprintf_s(buf, L"%d", g_cfg.recCountdown);
    out += std::wstring(L"rec_countdown=") + buf + L"\n";
    swprintf_s(buf, L"%d", g_cfg.recMaxSec);
    out += std::wstring(L"rec_max_sec=") + buf + L"\n";
    swprintf_s(buf, L"%d", g_cfg.recMaxMb);
    out += std::wstring(L"rec_max_mb=") + buf + L"\n";
    swprintf_s(buf, L"%d", g_cfg.recLoop);
    out += std::wstring(L"rec_loop=") + buf + L"\n";
    swprintf_s(buf, L"%d", g_cfg.recAfter);
    out += std::wstring(L"rec_after=") + buf + L"\n";

    bool ok = WriteTextFile(g_iniPath, out);
    LogF("settings saved: %s", ok ? "ok" : "FAILED");
}

struct KeyName { const wchar_t* name; UINT vk; };

static const KeyName kKeyNames[] = {
    { L"PrintScreen", VK_SNAPSHOT }, { L"Insert", VK_INSERT },  { L"Delete", VK_DELETE },
    { L"Home", VK_HOME },            { L"End", VK_END },        { L"PgUp", VK_PRIOR },
    { L"PgDn", VK_NEXT },            { L"Space", VK_SPACE },    { L"Tab", VK_TAB },
    { L"Backspace", VK_BACK },       { L"Pause", VK_PAUSE },    { L"ScrollLock", VK_SCROLL },
    { L"Up", VK_UP },                { L"Down", VK_DOWN },      { L"Left", VK_LEFT },
    { L"Right", VK_RIGHT },          { L"`", VK_OEM_3 },        { L"-", VK_OEM_MINUS },
    { L"=", VK_OEM_PLUS },           { L"[", VK_OEM_4 },        { L"]", VK_OEM_6 },
    { L";", VK_OEM_1 },              { L"'", VK_OEM_7 },        { L",", VK_OEM_COMMA },
    { L".", VK_OEM_PERIOD },         { L"/", VK_OEM_2 },        { L"\\", VK_OEM_5 },
};

static UINT VkFromToken(const std::wstring& t)
{
    for (const auto& k : kKeyNames) if (t == k.name) return k.vk;

    if (t.size() >= 2 && (t[0] == L'F' || t[0] == L'f')) {
        int n = (int)std::wcstol(t.c_str() + 1, nullptr, 10);
        if (n >= 1 && n <= 24) return (UINT)(VK_F1 + n - 1);
    }
    if (t.size() == 1) {
        wchar_t c = t[0];
        if (c >= L'a' && c <= L'z') c = (wchar_t)(c - 32);
        if (c >= L'A' && c <= L'Z') return (UINT)c;
        if (c >= L'0' && c <= L'9') return (UINT)c;
    }
    return 0;
}

static std::wstring TokenFromVk(UINT vk)
{
    for (const auto& k : kKeyNames) if (vk == k.vk) return k.name;
    if (vk >= VK_F1 && vk <= VK_F24) { wchar_t b[8]; swprintf_s(b, L"F%u", vk - VK_F1 + 1); return b; }
    if ((vk >= L'A' && vk <= L'Z') || (vk >= L'0' && vk <= L'9')) return std::wstring(1, (wchar_t)vk);
    return L"";
}

bool ParseHotkey(const std::wstring& s, UINT& mods, UINT& vk)
{
    mods = 0; vk = 0;
    if (TrimW(s).empty()) return true;  // 空 = 禁用

    UINT m = 0, key = 0;
    size_t pos = 0;
    while (pos <= s.size()) {
        size_t plus = s.find(L'+', pos);
        std::wstring tok = TrimW(s.substr(pos, (plus == std::wstring::npos ? s.size() : plus) - pos));
        pos = (plus == std::wstring::npos) ? s.size() + 1 : plus + 1;
        if (tok.empty()) continue;

        std::wstring low = tok;
        for (auto& c : low) c = (wchar_t)towlower(c);
        if (low == L"ctrl" || low == L"control") { m |= MOD_CONTROL; continue; }
        if (low == L"alt" || low == L"menu") { m |= MOD_ALT;     continue; }
        if (low == L"shift") { m |= MOD_SHIFT;   continue; }
        if (low == L"win" || low == L"super") { m |= MOD_WIN;     continue; }

        UINT k = VkFromToken(tok);
        if (!k) return false;
        key = k;
    }
    if (!key) return false;
    mods = m; vk = key;
    return true;
}

std::wstring FormatHotkey(UINT mods, UINT vk)
{
    if (!vk) return L"";
    std::wstring out;
    if (mods & MOD_CONTROL) out += L"Ctrl+";
    if (mods & MOD_ALT) out += L"Alt+";
    if (mods & MOD_SHIFT) out += L"Shift+";
    if (mods & MOD_WIN) out += L"Win+";
    out += TokenFromVk(vk);
    return out;
}

static void TokenToText(const std::wstring& tok, const SYSTEMTIME& st, std::wstring& out)
{
    wchar_t buf[16];
    if (tok == L"yyyy") { swprintf_s(buf, L"%04d", st.wYear); out += buf; }
    else if (tok == L"yy") { swprintf_s(buf, L"%02d", st.wYear % 100); out += buf; }
    else if (tok == L"MM") { swprintf_s(buf, L"%02d", st.wMonth); out += buf; }
    else if (tok == L"dd") { swprintf_s(buf, L"%02d", st.wDay); out += buf; }
    else if (tok == L"HH") { swprintf_s(buf, L"%02d", st.wHour); out += buf; }
    else if (tok == L"mm") { swprintf_s(buf, L"%02d", st.wMinute); out += buf; }
    else if (tok == L"ss") { swprintf_s(buf, L"%02d", st.wSecond); out += buf; }
    else out += L"{" + tok + L"}";
}

std::wstring ExpandNameTemplate(const std::wstring& tpl)
{
    SYSTEMTIME st{};
    GetLocalTime(&st);

    std::wstring out, tok;
    bool inTok = false;
    for (wchar_t c : tpl) {
        if (c == L'{') { inTok = true; tok.clear(); }
        else if (c == L'}' && inTok) { inTok = false; TokenToText(tok, st, out); }
        else if (inTok) tok += c;
        else out += c;
    }
    if (inTok) out += L"{" + tok;
    // 文件名里不能出现的字符一律换成下划线
    for (auto& c : out) {
        if (c == L'\\' || c == L'/' || c == L':' || c == L'*' || c == L'?' ||
            c == L'"' || c == L'<' || c == L'>' || c == L'|') c = L'_';
    }
    if (out.empty()) out = L"Screenshot";
    return out;
}

std::wstring BuildSavePath()
{
    std::wstring dir = g_cfg.saveDir.empty() ? DefaultSaveDir() : g_cfg.saveDir;
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);

    std::wstring base = ExpandNameTemplate(g_cfg.nameTemplate);
    std::wstring path = dir + L"\\" + base + L".png";
    for (int n = 2; n < 1000; ++n) {
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) break;
        wchar_t suffix[16];
        swprintf_s(suffix, L"_%d", n);
        path = dir + L"\\" + base + suffix + L".png";
    }
    return path;
}

void PerformAfterAction()
{
    switch (g_cfg.afterAction) {
    case ACT_SAVE: {
        std::wstring p = BuildSavePath();
        DWORD t0 = GetTickCount();
        bool ok = SaveSelectionTo(p.c_str());
        LogF("after action: save %s in %lu ms (%ls)", ok ? "ok" : "FAILED",
             GetTickCount() - t0, p.c_str());
        break;
    }
    case ACT_PIN:
        LogF("after action: pin %s", PinSelection() ? "ok" : "FAILED");
        break;
    case ACT_CLOSE:
        LogF("after action: close only");
        break;
    case ACT_COPY:
    default: {
        DWORD t0 = GetTickCount();
        bool ok = CopySelectionToClipboard();
        LogF("after action: copy %s in %lu ms", ok ? "ok" : "FAILED", GetTickCount() - t0);
        break;
    }
    }
}
