// 界面内部共用：只有 overlay / toolbar / panels / picker 这几个文件用得到。
// app.h 是给外部模块看的，这里放窗口之间的状态与绘制小工具。
#pragma once

#include "app.h"

// WIN32_LEAN_AND_MEAN 下 windows.h 不带 IStream / IUnknown，GDI+ 的头要用
#include <objidl.h>
#include <gdiplus.h>

struct UiTheme {
    COLORREF barBg, barBorder, iconFg, iconDim, pillSel, pillHover;
    COLORREF panelBg, panelBorder, divider;
    COLORREF fieldBg, fieldBorder, hoverBg, text, textDim, tri, streak;
    COLORREF labelBg, labelBorder, labelFg;
    COLORREF tipBg, tipBorder, tipFg;
};

const UiTheme& Th();

Gdiplus::Color ToC(COLORREF c);
void RoundPath(Gdiplus::GraphicsPath& p, Gdiplus::RectF rc, float r);
void GdiPlusBegin(Gdiplus::Graphics& g);
void ApplyRoundRegion(HWND hwnd, int radius);
void CreateUiFonts();
// 离屏画一帧再一次性贴回：自绘子窗口都走这一条
template <class Fn>
void PaintBuffered(HDC hdc, int w, int h, Fn draw)
{
    if (w <= 0 || h <= 0) return;
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);
    draw(mem);
    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}

RECT NormalizeRect(POINT a, POINT b);
RECT ClampRect(RECT r);
POINT ClampPoint(POINT p);

double NowMs();
double MsSince(LARGE_INTEGER t0);
// 窗口类名（overlay 判定“自己的窗口”要用）
extern const wchar_t* kOverlayClass;
extern const wchar_t* kToolbarClass;
extern const wchar_t* kColorbarClass;

extern HWND g_toolbar;
extern HWND g_colorbar;
extern int g_dragMode;  // 0 无 1 拉选区 2 移动选区 3 缩放 4 画标注 5 拉文本框 6 带标注移动 7 拖单层
extern int g_dragHandle;
extern POINT g_dragStart;
extern RECT g_selStart;
extern RECT g_selSnap;
extern bool g_snapV;
extern int g_snapVX;
extern bool g_snapH;
extern int g_snapHY;
extern RECT g_hoverRect;
extern bool g_haveHover;
extern HWND g_activeOverlay;
extern RECT g_magAll;
extern bool g_magValid;
extern bool g_magSuppress;
extern HFONT g_fontLabel;
extern HFONT g_fontIcon;
extern HFONT g_fontTip;
extern double g_paintSum;
extern int g_paintN;
extern LARGE_INTEGER g_tHotkey;
extern double g_capMs;
extern bool g_firstPaint;

struct HoverCand {
    RECT r;
    wchar_t kind[12];
    wchar_t name[44];
};
extern std::vector<HoverCand> g_cands;
extern int g_level;
extern HWND g_hoverRoot;
extern int g_hoverBtn;
extern bool g_tracking;
const HoverCand* HoverCandNow();

void BuildDimCache();
void DrawOverlay(HDC hdc, int idx, const RECT* dirty);
void RefreshCursorVisual();
void InvalidateUnion(const RECT& a, const RECT& b, int margin);
void InvalidateMoveUnion(const RECT& was, const RECT& now);
void InvalidateVirt(RECT v);

int ToolbarWidth();
int ToolbarHeight();

// 工具条图标（toolbar.cpp）：按索引在 (cx,cy) 处画 28px 见方的线稿图标，单色
enum {
    TBI_RECT = 0, TBI_ELLIPSE, TBI_ARROW, TBI_LINE, TBI_PEN, TBI_MOSAIC,
    TBI_MOVE = 7, TBI_UNDO, TBI_REDO, TBI_COPY = 10, TBI_FLOPPY = 11,
    TBI_PIN = 12, TBI_CLOSE = 13, TBI_CHECK = 14, TBI_STEP = 15, TBI_REC = 16,
    // 下面这些给 GIF 操作条用
    TBI_CIRCLE = 17, TBI_SQUARE = 18, TBI_REFRESH = 19, TBI_PLAY = 20,
    TBI_PAUSE = 21, TBI_GIF = 22
};
void DrawTbIcon(HDC hdc, int idx, int cx, int cy, COLORREF col);

extern HWND g_edit;
extern RECT g_editBox;
extern int g_editIdx;
extern int g_editFont;
extern int g_editShape;
extern int g_moveIdx;

RECT ShapeBox(const Shape& s);
void CommitText();
void CancelText();
void StartTextEdit(HWND owner, RECT boxVirt);

extern wchar_t g_sizeBuf[8];
extern bool g_sizeTyping;
extern bool g_sizeFresh;
extern bool g_sizeGuard;
bool SizeTypingKey(wchar_t ch);
void ApplyFontSize();

const UINT TIP_TIMER = 11;
const UINT HOVER_TIMER = 12;
const UINT kTipDelay = 160;

void ShowTipAt(const wchar_t* text, RECT anchor, bool below);
void HideTip();

extern bool g_cbarOpen;
int CbarWidth();
int CbarHeight();
void InvalidateColorbar();
void ShowFontList();
void HideFontList();
bool FontListVisible();

extern int g_pickTarget;
extern bool g_eyedrop;
void ShowPicker(int target);
void HidePicker();
bool PickerVisible();
void ApplyPickColor(COLORREF c);
void SyncPickFromColor(COLORREF c);
void RefreshPickViews();
void RgbToHsv(COLORREF c, int& h, int& s, int& v);
COLORREF HsvToRgb(int h, int s, int v);

bool SaveInteractive(HWND owner);

void RegisterOverlayClass(HINSTANCE inst);
void RegisterToolbarClasses(HINSTANCE inst);
void RegisterPanelClasses(HINSTANCE inst);
void RegisterPickerClass(HINSTANCE inst);

LRESULT CALLBACK ToolbarProc(HWND, UINT, WPARAM, LPARAM);
LRESULT CALLBACK ColorbarProc(HWND, UINT, WPARAM, LPARAM);
LRESULT CALLBACK FontProc(HWND, UINT, WPARAM, LPARAM);
LRESULT CALLBACK TipProc(HWND, UINT, WPARAM, LPARAM);
LRESULT CALLBACK PickProc(HWND, UINT, WPARAM, LPARAM);
