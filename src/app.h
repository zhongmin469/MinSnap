// MinSnap 公共定义：窗口之间共享的状态和接口都在这里
#pragma once

#ifndef WINVER
#define WINVER 0x0A00
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include <vector>
#include <string>

#ifndef CLR_NONE
#define CLR_NONE 0xFFFFFFFFL
#endif

#define MWM_CLOSE_OVERLAY (WM_APP + 20)

bool EnsureGdiPlus();  // GDI+ 进程级初始化，抗锯齿绘制和工具栏图标共用

struct MonitorGrab {
    HMONITOR hmon = nullptr;
    RECT rect{};  // 物理像素，虚拟桌面坐标
    HBITMAP bmp = nullptr;
    HDC dc = nullptr;
    void* bits = nullptr;
    int w = 0;
    int h = 0;
    // 预先压暗的副本，绘制时直接 BitBlt
    HBITMAP dimBmp = nullptr;
    HDC dimDc = nullptr;
    void* dimBits = nullptr;
    // 离屏缓冲，一帧画完再整体上屏
    HBITMAP bufBmp = nullptr;
    HDC bufDc = nullptr;
    void* bufBits = nullptr;
};

enum ToolType {
    T_NONE = 0,
    T_RECT,
    T_ELLIPSE,
    T_ARROW,
    T_LINE,
    T_PEN,
    T_TEXT,
    T_MOSAIC,
    T_STEP,            // 步骤序号，单击落一枚，编号自动重排
    T_MOVE             // 移动选区，连同标注一起
};

struct Shape {
    ToolType type = T_NONE;
    COLORREF color = RGB(255, 82, 82);
    int width = 2;
    POINT a{};
    POINT b{};
    std::vector<POINT> pts;  // 画笔轨迹
    std::wstring text;
    int fontH = 22;  // 字号（像素），a/b 是文本框左上和右下
    int fontFace = 0;
    COLORREF bg = CLR_NONE;  // 文本底色
    int style = 0;  // 马赛克风格 0 普通 1 高斯 2 毛玻璃；步骤序号时存序号
    int arrow = 0;  // 箭头风格 0 实心 1 细线V 2 圆点 3 燕尾
};
// 步骤圆标直径随线宽档走：w1 20、w3 24、w5 28、w9 36
inline constexpr int StepDiameter(int w) { return 18 + w * 2; }
inline constexpr COLORREF STEP_RED = RGB(230, 0, 18);

extern std::vector<MonitorGrab> g_mons;
extern RECT g_vrect;  // 虚拟桌面
extern std::vector<HWND> g_overlays;
extern HWND g_msg;
extern HWND g_toolbar;
extern bool g_overlayOpen;

extern RECT g_sel;  // 选区，虚拟坐标，右下开区间
extern bool g_hasSel;

extern std::vector<Shape> g_shapes;
extern std::vector<Shape> g_redo;
extern ToolType g_tool;

extern Shape g_pending;  // 拖拽中的图元
extern bool g_pendingActive;

extern COLORREF g_color;
extern int g_width;
extern int g_fontH;
extern COLORREF g_customColor;  // 取色器里最近选中的自定义色
extern COLORREF g_textBg;
extern int g_fontFace;
extern int g_mosaicStyle;
extern int g_arrowStyle;

// 任务栏图标、聊天窗口分区这类窗口内部画出来的块，HWND 体系里没有矩形，
// 只能靠 UI Automation 拿。
struct UiaItem {
    RECT r;
    wchar_t kind[12];  // 中文类型短标签，可空
    wchar_t name[44];  // 元素名，可空
};

void UiaStart();
void UiaStop();
void UiaSetTarget(HWND h);
int UiaGet(POINT pt, UiaItem* out, int maxN);  // 该点附近的元素链，根 → 最细

enum AfterAction {
    ACT_COPY = 0,
    ACT_SAVE,
    ACT_PIN,
    ACT_CLOSE
};

struct Settings {
    std::wstring saveDir;  // 空 = 图片\MinSnap
    std::wstring nameTemplate;  // {yyyy}{MM}{dd}{HH}{mm}{ss}
    int afterAction = ACT_COPY;
    int pinAlpha = 255;
    std::wstring hotkeyShot = L"F2";  // 空串表示不注册
    std::wstring hotkeyPin = L"F3";
    bool pinTopmost = true;
    int theme = 0;  // 0 深色 1 浅色，只管截图工具栏和面板
};

extern Settings g_cfg;
extern bool g_lightTheme;
extern std::wstring g_iniPath;

void LoadSettings();
void SaveSettings();
std::wstring DefaultSaveDir();
std::wstring BuildSavePath();
std::wstring ExpandNameTemplate(const std::wstring& tpl);
void PerformAfterAction();
// 快捷键字符串和 (mods, vk) 互转，空串表示禁用
bool ParseHotkey(const std::wstring& s, UINT& mods, UINT& vk);
std::wstring FormatHotkey(UINT mods, UINT vk);

int ApplyHotkeys();  // 0 正常 / 1 截图键被占 / 2 贴图键被占 / 3 写法无效
void UnregisterHotkeys();
bool IsAutoStartEnabled();
void SetAutoStartEnabled(bool on);

void OpenSettings();
bool SettingsVisible();
void UpdateTrayTip();

void LogF(const char* fmt, ...);
void LogMem(const char* tag);

bool CaptureAllMonitors();
void FreeMonitors();
COLORREF SamplePixel(POINT v, bool* ok = nullptr);
bool GrabRegionBits(RECT& v, std::vector<BYTE>& out, int& w, int& h);  // 冻结区域 -> BGRA，v 会夹到单屏
int MonitorIndexAt(POINT v);
// 在冻结画面上找真实边界线，浏览器分栏、自绘控件、圆角对话框都适用
bool SnapEdgeX(int x, int yCenter, int tol, int& outX);
bool SnapEdgeY(int y, int xCenter, int tol, int& outY);
void SnapPointEdges(POINT p, int tol, bool allowX, bool allowY,
                    POINT& out, bool& gotX, bool& gotY);

void DrawShape(HDC hdc, const Shape& s, POINT origin);
void DrawShapes(HDC hdc, POINT origin, const RECT* clipLocal = nullptr);
// 面板里的 4 个箭头风格预览格也用这一套画法
void DrawArrowShape(HDC hdc, POINT a, POINT b, int width, COLORREF col, int style);
void UndoShape();
void RedoShape();
void RenumberSteps();
void ResetShapeMemo();  // 换了冻结画面，马赛克这些像素缓存要作废
void LogShapeMemoStats();
HFONT TextFont(int px, int face = 0);
const wchar_t* FontFaceName(int face);
int FontFaceCount();
// 按字形墨迹居中，比 DrawText 的行高居中准，也没有 ClearType 彩边
void DrawTextInkCentered(HDC hdc, const wchar_t* s, int fontPx, bool bold,
                         const RECT& box, COLORREF color,
                         const wchar_t* face = L"Microsoft YaHei UI",
                         const RECT* clip = nullptr);

HBITMAP ComposeSelection(RECT sel, int& w, int& h, void** bits);
bool CopySelectionToClipboard();
bool SaveSelectionAs(HWND owner = nullptr);  // owner 让保存框压在覆盖层上面
bool SaveSelectionTo(const wchar_t* path);

bool SaveBitsToPng(void* bits, int w, int h, const wchar_t* path);
bool SaveBitsAs(void* bits, int w, int h);
bool CopyBitsToClipboard(void* bits, int w, int h, HWND owner);

bool PinSelection();
bool PinFromClipboard();
void CloseAllPins();
int PinCount();
void SetPinsTopmost(bool on);

void OpenOverlay();
void CloseOverlay(const char* why);
void RefreshOverlays();
void UpdateToolbar();
void HideToolbar();
void SetTool(ToolType t);
