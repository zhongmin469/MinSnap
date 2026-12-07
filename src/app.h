// ============================================================
//  Screenshotool - 公共定义
//  S1：多屏覆盖层 + 选区编辑 + 标注 + 导出
// ============================================================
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

bool EnsureGdiPlus();   // GDI+ 进程级初始化（抗锯齿绘制 / 工具栏图标共用）

// ---------------- 消息 ----------------
#define MWM_CLOSE_OVERLAY (WM_APP + 20)

// ---------------- 显示器快照 ----------------
struct MonitorGrab {
    HMONITOR hmon = nullptr;
    RECT     rect{};        // 物理像素，虚拟桌面坐标
    HBITMAP  bmp  = nullptr;
    HDC      dc   = nullptr;
    void*    bits = nullptr;
    int      w = 0, h = 0;

    // 预先压暗的副本：绘制时直接 BitBlt，不再逐帧做 AlphaBlend
    HBITMAP  dimBmp  = nullptr;
    HDC      dimDc   = nullptr;
    void*    dimBits = nullptr;

    // 离屏双缓冲：每帧先画在这里，最后一次 BitBlt 上屏，避免逐图元绘制被看见
    HBITMAP  bufBmp  = nullptr;
    HDC      bufDc   = nullptr;
    void*    bufBits = nullptr;
};

// ---------------- 标注图元 ----------------
enum ToolType {
    T_NONE = 0,
    T_RECT,
    T_ELLIPSE,
    T_ARROW,
    T_LINE,
    T_PEN,
    T_TEXT,
    T_MOSAIC,
    T_STEP,            // 步骤序号（红底圆标，单击落一枚，编号自动重排）
    T_MOVE             // 移动选区（连同标注）
};

struct Shape {
    ToolType     type  = T_NONE;
    COLORREF     color = RGB(255, 82, 82);
    int          width = 2;
    POINT        a{};
    POINT        b{};
    std::vector<POINT> pts;     // 画笔轨迹，虚拟坐标
    std::wstring text;
    int          fontH = 22;    // 文本字号（像素），a/b 即文本框左上/右下
    int          fontFace = 0;  // 字体下标
    COLORREF     bg = CLR_NONE; // 文本底色，CLR_NONE = 透明
    int          style = 0;     // 马赛克风格：0 普通 1 加强高斯 2 毛玻璃；步骤序号时存序号
    int          arrow = 0;     // 箭头风格：0 实心 1 细线V 2 圆点 3 燕尾
};

// 步骤序号圆标：直径随线宽档联动（w1→20, w3→24, w5→28, w9→36）
inline constexpr int StepDiameter(int w) { return 18 + w * 2; }
inline constexpr COLORREF STEP_RED = RGB(230, 0, 18);    // 大红色红底

// ---------------- 全局状态 ----------------
extern std::vector<MonitorGrab> g_mons;
extern RECT         g_vrect;            // 虚拟桌面矩形
extern std::vector<HWND> g_overlays;
extern HWND         g_msg;
extern HWND         g_toolbar;
extern bool         g_overlayOpen;

extern RECT         g_sel;              // 选区，虚拟坐标，右下开区间
extern bool         g_hasSel;

extern std::vector<Shape> g_shapes;
extern std::vector<Shape> g_redo;
extern ToolType     g_tool;

extern Shape        g_pending;          // 正在拖拽绘制中的图元
extern bool         g_pendingActive;

extern COLORREF     g_color;            // 当前标注颜色
extern int          g_width;            // 当前线宽
extern int          g_fontH;            // 当前文本字号（像素）
extern COLORREF     g_customColor;      // 自定义颜色（取色器里最近一次选中的）
extern COLORREF     g_textBg;           // 文本底色，CLR_NONE = 透明
extern int          g_fontFace;         // 当前字体下标
extern int          g_mosaicStyle;      // 马赛克风格下标
extern int          g_arrowStyle;       // 箭头风格下标

// ---------------- UIA 元素级命中 ----------------
// 任务栏图标、聊天窗口的每个分区这类“窗口内部自己画出来的块”，
// HWND 体系里根本不存在，只有 UI Automation 能给出矩形。
struct UiaItem {
    RECT    r;
    wchar_t kind[12];       // 中文类型短标签：按钮 / 文本 / 面板…（可空）
    wchar_t name[44];       // 元素名（可空）
};

void UiaStart();                                  // 起工作线程（幂等）
void UiaStop();                                   // 停线程
void UiaSetTarget(HWND h);                        // 告知当前悬停的顶层窗口
int  UiaGet(POINT pt, UiaItem* out, int maxN);    // 取该点附近缓存的元素链（根 → 最细）

// ---------------- 设置 ----------------
enum AfterAction {
    ACT_COPY = 0,   // 复制到剪贴板
    ACT_SAVE,       // 直接存到保存目录
    ACT_PIN,        // 贴图
    ACT_CLOSE       // 只关闭
};

struct Settings {
    std::wstring saveDir;        // 空 = 图片\Screenshotool
    std::wstring nameTemplate;   // {yyyy}{MM}{dd}{HH}{mm}{ss}
    int          afterAction = ACT_COPY;
    int          pinAlpha    = 255;
    std::wstring hotkeyShot  = L"F2";   // 空 = 不注册（2026-12-07 起默认 F2）
    std::wstring hotkeyPin   = L"F3";
    bool         pinTopmost  = true;
    int          theme       = 0;       // 0 深色 / 1 浅色（截图工具栏与面板）
};

extern Settings     g_cfg;
extern bool         g_lightTheme;       // 浅色界面开关，LoadSettings 时赋值
extern std::wstring g_iniPath;

void         LoadSettings();
void         SaveSettings();
std::wstring DefaultSaveDir();
std::wstring BuildSavePath();
std::wstring ExpandNameTemplate(const std::wstring& tpl);
void         PerformAfterAction();

// 快捷键字符串 <-> (mods, vk)；空串表示禁用
bool         ParseHotkey(const std::wstring& s, UINT& mods, UINT& vk);
std::wstring FormatHotkey(UINT mods, UINT vk);

// ---------------- 主窗口设施（main.cpp） ----------------
int  ApplyHotkeys();                 // 0 ok / 1 截图键被占用 / 2 贴图键被占用 / 3 写法无效
void UnregisterHotkeys();
bool IsAutoStartEnabled();
void SetAutoStartEnabled(bool on);

// ---------------- 设置窗口 ----------------
void OpenSettings();
bool SettingsVisible();
void UpdateTrayTip();

// ---------------- 日志 ----------------
void LogF(const char* fmt, ...);
void LogMem(const char* tag);

// ---------------- 抓屏 ----------------
bool CaptureAllMonitors();
void FreeMonitors();
COLORREF SamplePixel(POINT v, bool* ok = nullptr);
bool GrabRegionBits(RECT& v, std::vector<BYTE>& out, int& w, int& h);  // 冻结屏幕矩形区 -> BGRA（v 会被夹到单屏）
int  MonitorIndexAt(POINT v);

// ---------------- 像素级边缘吸附 ----------------
// 在冻结画面上找真实边界线：浏览器分栏、自绘控件、圆角对话框都适用
bool SnapEdgeX(int x, int yCenter, int tol, int& outX);   // 竖直边（改 x）
bool SnapEdgeY(int y, int xCenter, int tol, int& outY);   // 水平边（改 y）
void SnapPointEdges(POINT p, int tol, bool allowX, bool allowY,
                    POINT& out, bool& gotX, bool& gotY);

// ---------------- 标注 ----------------
void DrawShape(HDC hdc, const Shape& s, POINT origin);
void DrawShapes(HDC hdc, POINT origin, const RECT* clipLocal = nullptr);
// 箭头单独暴露：面板里的 4 个风格预览格复用同一套画法
void DrawArrowShape(HDC hdc, POINT a, POINT b, int width, COLORREF col, int style);
void UndoShape();
void RedoShape();
void RenumberSteps();   // 步骤序号按图层顺序从 1 连续重排（删除/撤销后不留空号）
void ResetShapeMemo();  // 换一次截图（冻结画面变了）后丢掉马赛克等形状的像素缓存
void LogShapeMemoStats();
HFONT TextFont(int px, int face = 0);   // 按字号/字体取或建字体（带缓存）
const wchar_t* FontFaceName(int face); // 字体下标 -> 字体名
int  FontFaceCount();

// 按字形墨迹居中绘制（GDI+ 路径填充）：圆标里的数字、字号框里的数字都靠它，
// 比 DrawText/DrawString 的“行高居中”准，也没有 ClearType 彩色毛边
void DrawTextInkCentered(HDC hdc, const wchar_t* s, int fontPx, bool bold,
                         const RECT& box, COLORREF color,
                         const wchar_t* face = L"Microsoft YaHei UI",
                         const RECT* clip = nullptr);   // clip 用本地坐标，可空

// ---------------- 导出 ----------------
HBITMAP ComposeSelection(RECT sel, int& w, int& h, void** bits);
bool CopySelectionToClipboard();
bool SaveSelectionAs(HWND owner = nullptr);   // owner 用于让保存框压在覆盖层之上
bool SaveSelectionTo(const wchar_t* path);

bool SaveBitsToPng(void* bits, int w, int h, const wchar_t* path);
bool SaveBitsAs(void* bits, int w, int h);
bool CopyBitsToClipboard(void* bits, int w, int h, HWND owner);

// ---------------- 贴图 ----------------
bool PinSelection();        // 合成选区 -> 生成贴图窗口，成功返回 true
bool PinFromClipboard();    // 剪贴板图片 -> 贴图窗口
void CloseAllPins();
int  PinCount();
void SetPinsTopmost(bool on);

// ---------------- 覆盖层 ----------------
void OpenOverlay();
void CloseOverlay(const char* why);
void RefreshOverlays();
void UpdateToolbar();
void HideToolbar();
void SetTool(ToolType t);
