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
extern HWND g_colorbar;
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

    // ---- 录制 ----
    int recFps = 15;       // GIF 帧率（导出时可选 10/15/20/25）
    int recCapFps = 30;    // 抓帧 / 视频帧率
    int recScale = 100;    // GIF 输出宽度档：100 / 75 / 50 / 0（最大 1280）
    bool recCursor = true;
    int recCountdown = 3;  // 0 / 3 / 5
    int recMaxSec = 120;
    int recMaxMb = 200;    // 视频上限；GIF 另有 50MB 上限
    int recLoop = 0;       // 0 无限 / 1 / 3
    int recAfter = 1;      // 1 录完弹预览 / 0 只落盘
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
// 覆盖层还开着时新建的贴图先不出图，等覆盖层关闭那一下同步显示（避免"压暗屏上先蹦出一个亮方块"）
void PinShowPending();
void CloseAllPins();
int PinCount();
void SetPinsTopmost(bool on);

void OpenOverlay();
void CloseOverlay(const char* why);
void RefreshOverlays();
// GIF 录制回场专用：录制遮罩还盖在屏幕上时就抓屏，抓到的画面已经带压暗（0.56 倍）。
// 这种情况下覆盖层不能再压一层暗（否则背景会黑成 0.31），改成直接把抓屏当压暗底图用。
// 副作用是底图偏暗，所以退出 GIF 模式时必须调 OverlayRecaptureBg() 重新抓一张干净的。
extern bool g_capPreDimmed;
extern bool g_capDimmed;      // 当前底图是"压暗屏"上抓的（GIF 录制回场），关覆盖层前要反算
extern bool g_closingTrace;   // 调试：关闭覆盖层期间把 paint/hide 时序写进日志
extern bool g_closingPaint;   // 关闭收尾阶段：覆盖层直接画真实桌面、不画任何装饰
void OverlayRecaptureBg();
// 把"录制遮罩还亮着时抓到的压暗底图"就地反算回正常亮度（不藏窗口、不重新抓屏 → 零亮帧）。
// 只反算记录选区所在显示器、且只处理选区与它外围 3px 边框圈之外的部分；处理完重建压暗缓存。
bool OverlayUndimBaked();   // 返回是否真的处理了（false = 需要退回重新抓屏）
void UpdateToolbar();
void HideToolbar();
// 覆盖层没开的时候，把可能残留的工具条/色板/取色器收掉（贴图关闭时兜底用）
void HideOrphanToolbar();
// 弹层（取色器 / 字体列表）开着时，把「工具条 → 色板 → 字体列表 → 取色器」自下而上重码一遍，
// 保证取色器永远压在工具条和色板上面；没有弹层时是空操作
void EnforcePanelZOrder();
HWND FontListHwnd();
void SetTool(ToolType t);

// ---------------- 录制（rec.cpp / recui.cpp） ----------------
// 截图与录制共用一个入口：F2 打开冻结画面，工具条上的「录制」按钮把同一次会话切到录制模式
extern bool g_recMode;  // 覆盖层处于录制模式（工具条换成录制参数条）

void RecEnterMode();      // 切到录制模式（选区保留，标注隐藏但不销毁）
void RecLeaveMode();      // 退回截图标注模式
void RecStartCountdown(); // 录制模式下按开始：3 秒倒计时后开录
void RecCancelCountdown();
bool RecBusy();           // 倒计时 / 录制 / 暂停 / 收尾 都算忙
bool RecCapturing();      // 正在录（含暂停）
void RecStop(bool keep);  // 停止：keep=false 时删除本次结果
void RecTogglePause();
void RecOnHotkeyStop();   // 录制期间 F2 / 热键
void RecOnHotkeyPause();  // 录制期间 Ctrl+Alt+P
void RecShutdown();

double NowMs();

// 录制界面（recui.cpp）
int  RecBarWidth();
int  RecBarHeight();
int  RecBarHit(int x, int y);   // 返回录制条按钮编号，-1 无
void RecBarPaint(HDC hdc, const RECT& rc);
void RecBarAction(int id);
void RecCtlShow(RECT sel);
void RecCtlHide();
void RecCtlUpdate(int elapsedCs, int frames, double mb, bool paused);
void RecCountdownShow(RECT sel, int n);
void RecCountdownHide();
void RecPreviewOpen(const std::wstring& mp4, const std::wstring& gif, HBITMAP thumb, int w, int h, int fps);
bool RecPreviewVisible();
void RecPreviewClose();
void RecGifGenerate(const std::wstring& mp4, const std::wstring& gif, int w, int h, int fps, HWND notify);
void RecGifCancel();
RECT RecLastRect();             // 上一次录制的区域

// GIF 贴图：与静态贴图同一个窗口类，动图循环播放
bool PinGifFile(const wchar_t* path, POINT at = POINT{}, bool useAt = false);

// ---------------- GIF 录制（gifrec.cpp） ----------------
// 与视频录制彻底解耦的独立功能：F2 选区 → 工具条「GIF」→ 浮动操作条 → 直写 GIF89a
extern bool g_gifMode;
extern bool g_gifPendingSel;  // OpenOverlay 时把上次的选区带回来（录制完回场用）
extern RECT g_gifSelRect;

void GifEnsureWindows();
void GifEnterMode();          // 从工具条进入 GIF 模式，弹操作条
void GifLeaveMode();          // 退出 GIF 模式，回到截图标注
void GifStart();              // 开始 / 结束（按当前状态切换）
void GifTogglePause();        // 录制中 暂停 / 继续（Space）
void GifCancel();             // × 取消：录制中丢弃、其余状态退出 GIF 模式
void GifStop();               // 倒计时或录制中停止（F2）
bool GifBusy();               // 正在倒计时 / 录制
void GifRerecord();
void GifFinish();             // ✓ 完成：进剪贴板
void GifSaveAs();
void GifCopy();
void GifPin();                // 贴到屏幕上循环播放
void GifTogglePlay();         // 预览播放 / 暂停
void GifOverlayClick();       // 覆盖层选区里点一下 = 播放/暂停
void GifOnOverlayClosed();    // 覆盖层关闭时的清理
void GifShutdown();
void GifPreviewPaint(HDC hdc, int x, int y, int w, int h);  // 屏幕坐标
bool GifPreviewReady();       // 预览帧是否已经解出来（没有就别往选区里画，会留黑）
void GifBarPlace();           // 选区/工具条动过之后，把参数行重新对齐
int  GifPhaseId();

// 无界面自检：录 1.5 秒 → 出 MP4 → 转 GIF → 解码校验，返回 0 表示通过
int RecSelfTest();

// 名字：<模板>.mp4 / .gif，取同一个基名
std::wstring RecBasePath();
