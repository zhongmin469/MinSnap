// 导出：合成选区、写剪贴板、另存 PNG
#include "app.h"
#include <shobjidl.h>
#include <shlobj.h>
#include <wincodec.h>
#include <objbase.h>
#include <cstdio>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")

// ---------------- 合成 ----------------
HBITMAP ComposeSelection(RECT sel, int& w, int& h, void** bitsOut)
{
    w = sel.right - sel.left;
    h = sel.bottom - sel.top;
    if (w <= 0 || h <= 0) return nullptr;

    HDC ref = g_mons.empty() ? GetDC(nullptr) : g_mons[0].dc;

    BITMAPINFO bi{};
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = w;
    bi.bmiHeader.biHeight      = -h;
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(ref, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (g_mons.empty()) ReleaseDC(nullptr, ref);
    if (!bmp) return nullptr;

    HDC dc = CreateCompatibleDC(ref);
    HGDIOBJ old = SelectObject(dc, bmp);

    // 各显示器按交集贴入
    for (auto& m : g_mons) {
        RECT in;
        if (!IntersectRect(&in, &m.rect, &sel)) continue;
        BitBlt(dc, in.left - sel.left, in.top - sel.top,
               in.right - in.left, in.bottom - in.top,
               m.dc, in.left - m.rect.left, in.top - m.rect.top, SRCCOPY);
    }

    // 标注
    int saved = SaveDC(dc);
    IntersectClipRect(dc, 0, 0, w, h);
    POINT origin{ sel.left, sel.top };
    RenumberSteps();
    for (auto& s : g_shapes) DrawShape(dc, s, origin);
    RestoreDC(dc, saved);

    // GDI 绘制会清掉 alpha，导出一律不透明
    BYTE* p = (BYTE*)bits;
    for (SIZE_T i = 0, n = (SIZE_T)w * h; i < n; ++i) p[i * 4 + 3] = 255;

    SelectObject(dc, old);
    DeleteDC(dc);

    if (bitsOut) *bitsOut = bits;
    return bmp;
}

static RECT CurrentSel()
{
    if (g_hasSel) return g_sel;
    return g_vrect;
}

// ---------------- 剪贴板 ----------------
bool CopyBitsToClipboard(void* bits, int w, int h, HWND owner)
{
    if (!bits || w <= 0 || h <= 0) return false;

    SIZE_T bytes = (SIZE_T)w * h * 4;
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + bytes);
    if (!hg) return false;

    BITMAPINFOHEADER* bih = (BITMAPINFOHEADER*)GlobalLock(hg);
    if (!bih) {
        GlobalFree(hg);
        return false;
    }

    ZeroMemory(bih, sizeof(BITMAPINFOHEADER));
    bih->biSize        = sizeof(BITMAPINFOHEADER);
    bih->biWidth       = w;
    bih->biHeight      = h;
    bih->biPlanes      = 1;
    bih->biBitCount    = 32;
    bih->biCompression = BI_RGB;
    bih->biSizeImage   = (DWORD)bytes;

    BYTE* dst = (BYTE*)(bih + 1);
    const BYTE* src = (const BYTE*)bits;
    for (int y = 0; y < h; ++y) {
        memcpy(dst + (SIZE_T)y * w * 4, src + (SIZE_T)(h - 1 - y) * w * 4, (SIZE_T)w * 4);
    }

    GlobalUnlock(hg);

    if (!owner) owner = g_overlays.empty() ? g_msg : g_overlays[0];
    if (!OpenClipboard(owner)) {
        GlobalFree(hg);
        return false;
    }
    EmptyClipboard();
    if (!SetClipboardData(CF_DIB, hg)) {
        CloseClipboard();
        GlobalFree(hg);
        return false;
    }
    CloseClipboard();
    return true;
}

bool CopySelectionToClipboard()
{
    RECT sel = CurrentSel();
    int w = 0, h = 0;
    void* bits = nullptr;
    HBITMAP bmp = ComposeSelection(sel, w, h, &bits);
    if (!bmp) return false;

    bool ok = CopyBitsToClipboard(bits, w, h, nullptr);
    DeleteObject(bmp);
    return ok;
}

// ---------------- WIC 写 PNG ----------------
static bool WritePngFromMemory(void* bits, int w, int h, const wchar_t* path)
{
    IWICImagingFactory* factory = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                               IID_PPV_ARGS(&factory)))) return false;

    bool ok = false;
    IWICBitmap* bmp = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;

    do {
        UINT size = (UINT)((SIZE_T)w * h * 4);
        if (FAILED(factory->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppBGRA,
                                                  (UINT)w * 4, size, (BYTE*)bits, &bmp))) break;
        if (FAILED(factory->CreateStream(&stream))) break;
        if (FAILED(stream->InitializeFromFilename(path, GENERIC_WRITE))) break;
        if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc))) break;
        if (FAILED(enc->Initialize(stream, WICBitmapEncoderNoCache))) break;
        if (FAILED(enc->CreateNewFrame(&frame, nullptr))) break;
        if (FAILED(frame->Initialize(nullptr))) break;
        if (FAILED(frame->SetSize(w, h))) break;

        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        frame->SetPixelFormat(&fmt);
        if (FAILED(frame->WriteSource(bmp, nullptr))) break;
        if (FAILED(frame->Commit())) break;
        if (FAILED(enc->Commit())) break;
        ok = true;
    } while (false);

    if (frame) frame->Release();
    if (enc) enc->Release();
    if (stream) stream->Release();
    if (bmp) bmp->Release();
    factory->Release();
    return ok;
}

// ---------------- 另存为 ----------------
static bool PickSavePath(wchar_t* out, size_t cch, HWND owner)
{
    IFileSaveDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
                               IID_PPV_ARGS(&dlg)))) return false;

    COMDLG_FILTERSPEC filter[]{ { L"PNG 图片", L"*.png" } };
    dlg->SetFileTypes(1, filter);
    dlg->SetDefaultExtension(L"png");
    dlg->SetTitle(L"保存截图");

    // 初始目录：跟随设置里的保存目录（不存在就建），文件名用命名模板
    std::wstring dir = g_cfg.saveDir.empty() ? DefaultSaveDir() : g_cfg.saveDir;
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    IShellItem* folder = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(dir.c_str(), nullptr, IID_PPV_ARGS(&folder)))) {
        dlg->SetDefaultFolder(folder);
        dlg->SetFolder(folder);
        folder->Release();
    }

    std::wstring full = BuildSavePath();          // 目录\名字.png（已处理重名）
    const wchar_t* leaf = wcsrchr(full.c_str(), L'\\');
    std::wstring name = leaf ? leaf + 1 : full;
    size_t dot = name.rfind(L'.');
    if (dot != std::wstring::npos) name = name.substr(0, dot);
    dlg->SetFileName(name.c_str());

    bool ok = false;
    // 必须带 owner：覆盖层是 TOPMOST，无主对话框会被压在它下面（用户看不到保存框）
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                wcsncpy_s(out, cch, p, _TRUNCATE);
                CoTaskMemFree(p);
                ok = true;
            }
            item->Release();
        }
    }
    dlg->Release();
    return ok;
}

bool SaveSelectionAs(HWND owner)
{
    wchar_t path[MAX_PATH]{};
    if (!PickSavePath(path, MAX_PATH, owner)) return false;

    bool ok = SaveSelectionTo(path);
    return ok;
}

bool SaveBitsToPng(void* bits, int w, int h, const wchar_t* path)
{
    return WritePngFromMemory(bits, w, h, path);
}

bool SaveBitsAs(void* bits, int w, int h)
{
    wchar_t path[MAX_PATH]{};
    if (!PickSavePath(path, MAX_PATH, nullptr)) return false;
    return WritePngFromMemory(bits, w, h, path);
}

bool SaveSelectionTo(const wchar_t* path)
{
    RECT sel = CurrentSel();
    int w = 0, h = 0;
    void* bits = nullptr;
    HBITMAP bmp = ComposeSelection(sel, w, h, &bits);
    if (!bmp) return false;

    bool ok = WritePngFromMemory(bits, w, h, path);
    DeleteObject(bmp);
    LogF("save png %s (%dx%d)", ok ? "ok" : "FAILED", w, h);
    return ok;
}
