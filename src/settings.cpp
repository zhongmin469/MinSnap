// 配置读写 + 截图后动作 + 文件名模板
#include "app.h"
#include <shlobj.h>
#include <cstdio>
#include <cstdlib>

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
    dir += L"\\Screenshotool";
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
    if (s == L"pin")  return ACT_PIN;
    if (s == L"none") return ACT_CLOSE;
    return ACT_COPY;
}

void LoadSettings()
{
    g_cfg.saveDir       = L"";
    g_cfg.nameTemplate  = L"Screenshot_{yyyy}{MM}{dd}_{HH}{mm}{ss}";
    g_cfg.afterAction   = ACT_COPY;
    g_cfg.pinAlpha      = 255;

    g_iniPath = ExeDir() + L"\\Screenshotool.ini";

    std::wstring text = ReadTextFile(g_iniPath);
    if (text.empty()) {
        LogF("settings: no ini, using defaults");
        return;
    }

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

        if (k == L"save_dir")          g_cfg.saveDir = v;
        else if (k == L"name_template") g_cfg.nameTemplate = v.empty() ? L"Screenshot_{yyyy}{MM}{dd}_{HH}{mm}{ss}" : v;
        else if (k == L"after_action")  g_cfg.afterAction = ActionFromName(v);
        else if (k == L"pin_alpha")     g_cfg.pinAlpha = (int)std::wcstol(v.c_str(), nullptr, 10);
    }

    if (g_cfg.pinAlpha < 25)  g_cfg.pinAlpha = 25;
    if (g_cfg.pinAlpha > 255) g_cfg.pinAlpha = 255;

    LogF("settings: dir=%ls action=%ls alpha=%d", 
         g_cfg.saveDir.empty() ? L"(default)" : g_cfg.saveDir.c_str(),
         ActionName(g_cfg.afterAction), g_cfg.pinAlpha);
}

void SaveSettings()
{
    std::wstring out;
    out += L"# Screenshotool 配置（UTF-8）\n";
    out += L"# save_dir 留空 = 图片\\Screenshotool\n";
    out += L"# after_action: copy | save | pin | none\n";
    out += L"# name_template 可用 {yyyy} {MM} {dd} {HH} {mm} {ss}\n\n";
    out += L"[general]\n";
    out += L"save_dir=" + g_cfg.saveDir + L"\n";
    out += L"name_template=" + g_cfg.nameTemplate + L"\n";
    out += std::wstring(L"after_action=") + ActionName(g_cfg.afterAction) + L"\n";
    wchar_t buf[32];
    swprintf_s(buf, L"%d", g_cfg.pinAlpha);
    out += std::wstring(L"pin_alpha=") + buf + L"\n";

    bool ok = WriteTextFile(g_iniPath, out);
    LogF("settings saved: %s", ok ? "ok" : "FAILED");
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
