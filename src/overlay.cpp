// 覆盖层：多显示器窗口、选区与标注交互、悬停命中、文字输入、生命周期
#include "ui_internal.h"
#include <windowsx.h>
#include <algorithm>
#include <dwmapi.h>
#include <cmath>
#include <cstdio>

using std::min;
using std::max;

#pragma comment(lib, "msimg32.lib")
#pragma comment(lib, "dwmapi.lib")
RECT g_sel{};
bool g_hasSel = false;
HWND g_toolbar = nullptr;
std::vector<HWND> g_overlays;

int g_dragMode = 0;  // 0 无 1 拉选区 2 移动选区 3 缩放 4 画标注 5 拉文本框 6 带标注移动 7 拖单层
int g_dragHandle = -1;
POINT g_dragStart{};
RECT g_selStart{};
// 吸附命中的参考线，绘制时画一条高亮线做反馈
bool g_snapV = false;
int g_snapVX = 0;
bool g_snapH = false;
int g_snapHY = 0;

int g_hoverBtn = -1;
bool g_tracking = false;
HWND g_activeOverlay = nullptr;  // 最近一次接收输入的覆盖层，工具栏用完要把焦点还回去

RECT g_hoverRect{};  // 悬停命中的窗口边界
bool g_haveHover = false;
static bool g_pressHover = false;  // 按下时是否命中窗口
static RECT g_pressHoverRect{};
HWND g_colorbar = nullptr;

HWND g_edit = nullptr;
static WNDPROC g_editProc = nullptr;
RECT g_editBox{};  // 正在编辑的文本框
int g_editIdx = -1;
int g_editFont = 22;  // 开框时的字号，中途改字号不影响已输入内容
int g_editShape = -1;  // 正在改的已有文字图层，-1 表示新建
int g_moveIdx = -1;  // Ctrl 拖动时选中的标注下标
RECT ShapeBox(const Shape& s);
// 上一帧放大镜占的区域，用来局部刷新
RECT g_magAll{};
bool g_magValid = false;
bool g_magSuppress = false;  // 模态对话框期间不画

double g_paintSum = 0.0;
int g_paintN = 0;

LARGE_INTEGER g_tHotkey{};
double g_capMs = 0.0;
bool g_firstPaint = false;

// 吸附源是冻结位图上的真实边界（见 snap.cpp），所以浏览器、任意软件、
// 自绘控件、圆角对话框都能吸；按住 Alt 临时关掉。
static const int SNAP_TOL = 10;  // 离边 10px 内开始吸

static void ClearSnapGuides()
{
    g_snapV = false;
    g_snapH = false;
}

static POINT SnapDragPoint(POINT p, bool allowX, bool allowY)
{
    ClearSnapGuides();
    if (GetKeyState(VK_MENU) & 0x8000) return p;

    POINT q = p;
    bool gotX = false, gotY = false;
    SnapPointEdges(p, SNAP_TOL, allowX, allowY, q, gotX, gotY);
    if (gotX) { g_snapV = true; g_snapVX = q.x; }
    if (gotY) { g_snapH = true; g_snapHY = q.y; }
    return q;
}

// 拖动整个选区时：让最近的一条边贴上画面上的边界线（整体位移，不改尺寸）
static void SnapMoveRect(RECT& r)
{
    ClearSnapGuides();
    if (GetKeyState(VK_MENU) & 0x8000) return;

    int yc = (r.top + r.bottom) / 2;
    int xc = (r.left + r.right) / 2;
    int v = 0;

    int bestDx = 0, bestAx = SNAP_TOL + 1, edgeX = 0;
    if (SnapEdgeX(r.left, yc, SNAP_TOL, v)) {
        int d = v - r.left;
        if (abs(d) < bestAx) { bestAx = abs(d); bestDx = d; edgeX = v; }
    }
    if (SnapEdgeX(r.right, yc, SNAP_TOL, v)) {
        int d = v - r.right;
        if (abs(d) < bestAx) { bestAx = abs(d); bestDx = d; edgeX = v; }
    }
    if (bestAx <= SNAP_TOL) {
        OffsetRect(&r, bestDx, 0);
        g_snapV = true;
        g_snapVX = edgeX;
    }

    int bestDy = 0, bestAy = SNAP_TOL + 1, edgeY = 0;
    if (SnapEdgeY(r.top, xc, SNAP_TOL, v)) {
        int d = v - r.top;
        if (abs(d) < bestAy) { bestAy = abs(d); bestDy = d; edgeY = v; }
    }
    if (SnapEdgeY(r.bottom, xc, SNAP_TOL, v)) {
        int d = v - r.bottom;
        if (abs(d) < bestAy) { bestAy = abs(d); bestDy = d; edgeY = v; }
    }
    if (bestAy <= SNAP_TOL) {
        OffsetRect(&r, 0, bestDy);
        g_snapH = true;
        g_snapHY = edgeY;
    }
}

static bool IsOwnWindow(HWND h)
{
    wchar_t cls[64]{};
    GetClassNameW(h, cls, 64);
    if (wcscmp(cls, kOverlayClass) == 0) return true;
    if (wcscmp(cls, kToolbarClass) == 0) return true;
    if (wcscmp(cls, L"SSCbarWnd") == 0) return true;
    return false;
}

// “整屏但对鼠标透明”的合成层：Windows.UI.Core.CoreWindow 且没有重定向位图
// （TextInputHost / ShellExperienceHost / SearchHost 这类 XAML 宿主）。
// 它们压在任务栏之上，用户看到的仍是任务栏，纯几何判断会把整屏当成目标。
static bool IsClickThroughLayer(HWND h)
{
    LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if (ex & WS_EX_TRANSPARENT) return true;
    if (!(ex & WS_EX_NOREDIRECTIONBITMAP)) return false;
    wchar_t cls[64]{};
    GetClassNameW(h, cls, 64);
    return wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0;
}

// 从 Z 序顶端往下找第一个“真的是光标下那块界面”的顶层窗口。
// 自己的覆盖层、鼠标透明合成层、桌面窗口都要跳过。
static HWND HitTestRootWindow(POINT pt)
{
    HWND h = GetTopWindow(nullptr);
    int guard = 0;
    while (h && guard++ < 4000) {
        if (IsWindowVisible(h) && !IsOwnWindow(h) && h != GetDesktopWindow() &&
            !IsClickThroughLayer(h)) {
            RECT r{};
            if (GetWindowRect(h, &r) && PtInRect(&r, pt)) {
                HWND root = GetAncestor(h, GA_ROOT);
                if (root && root != GetDesktopWindow() && !IsOwnWindow(root)) return root;
            }
        }
        h = GetWindow(h, GW_HWNDNEXT);
    }
    return nullptr;
}
static bool FrameOfWindow(HWND h, RECT& out)
{
    HWND root = GetAncestor(h, GA_ROOT);
    if (!root) root = h;

    RECT r{};
    if (SUCCEEDED(DwmGetWindowAttribute(root, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r))) &&
        !IsRectEmpty(&r)) {
        out = r;
        return true;
    }
    if (GetWindowRect(root, &r) && !IsRectEmpty(&r)) {
        out = r;
        return true;
    }
    return false;
}

// 悬停候选：窗口 → 子控件 → UIA 元素，一条链从粗到细，默认取最细那层，滚轮换层
static const int kMaxUiaHover = 8;
std::vector<HoverCand> g_cands;
int g_level = 0;
HWND g_hoverRoot = nullptr;

static void PushCand(RECT r, const wchar_t* kind, const wchar_t* name)
{
    if (r.right - r.left < 4 || r.bottom - r.top < 4) return;
    for (auto& c : g_cands) {
        if (abs((int)(c.r.left - r.left)) <= 2 && abs((int)(c.r.top - r.top)) <= 2 &&
            abs((int)(c.r.right - r.right)) <= 2 && abs((int)(c.r.bottom - r.bottom)) <= 2) {
            // 同一块：把更有信息量的标签补上
            if (!c.kind[0] && kind && kind[0]) wcsncpy_s(c.kind, kind, _TRUNCATE);
            if (!c.name[0] && name && name[0]) wcsncpy_s(c.name, name, _TRUNCATE);
            return;
        }
    }
    HoverCand c{};
    c.r = r;
    if (kind) wcsncpy_s(c.kind, kind, _TRUNCATE);
    if (name) wcsncpy_s(c.name, name, _TRUNCATE);
    g_cands.push_back(c);
}

static void SortCands()
{
    std::stable_sort(g_cands.begin(), g_cands.end(), [](const HoverCand& a, const HoverCand& b) {
        LONG aa = (a.r.right - a.r.left) * (a.r.bottom - a.r.top);
        LONG bb = (b.r.right - b.r.left) * (b.r.bottom - b.r.top);
        return aa > bb;
    });
}

// 按当前层级挑出要显示的矩形
static void ApplyHoverLevel()
{
    if (g_cands.empty()) { g_haveHover = false; return; }
    if (g_level < 0) g_level = 0;
    if (g_level >= (int)g_cands.size()) g_level = (int)g_cands.size() - 1;
    int i = (int)g_cands.size() - 1 - g_level;
    g_hoverRect = g_cands[i].r;
    g_haveHover = true;
}

static const HoverCand* HoverCandNowLocal()
{
    if (g_cands.empty()) return nullptr;
    int i = (int)g_cands.size() - 1 - g_level;
    if (i < 0 || i >= (int)g_cands.size()) i = (int)g_cands.size() - 1;
    return &g_cands[i];
}

// 重新判定光标下的目标，返回是否发生变化
static bool UpdateHover()
{
    POINT p{};
    GetCursorPos(&p);

    HWND rootWnd = HitTestRootWindow(p);
    HWND under = rootWnd;

    RECT r{};
    bool have = (under != nullptr) && FrameOfWindow(under, r);

    RECT oldRect = g_hoverRect;
    bool oldHave = g_haveHover;

    g_cands.clear();
    if (have) {
        r = ClampRect(r);
        PushCand(r, L"窗口", nullptr);
        // 逐层钻子窗口：工具条 / 输入框这类小控件也能吸附
        RECT root = r;
        LONG rootArea = (root.right - root.left) * (root.bottom - root.top);
        HWND cur = under;
        for (int depth = 0; depth < 8; ++depth) {
            POINT cp = p;
            ScreenToClient(cur, &cp);
            HWND child = ChildWindowFromPointEx(cur, cp,
                CWP_SKIPINVISIBLE | CWP_SKIPTRANSPARENT | CWP_SKIPDISABLED);
            if (!child || child == cur) break;
            RECT cr{};
            if (!GetWindowRect(child, &cr) || IsRectEmpty(&cr)) break;
            LONG area = (cr.right - cr.left) * (cr.bottom - cr.top);
            if (cr.right - cr.left >= 16 && cr.bottom - cr.top >= 16 && area * 10 < rootArea * 7)
                PushCand(ClampRect(cr), L"控件", nullptr);
            cur = child;
        }

        // 元素级：任务栏上的单个图标、聊天窗口里的每一块（HWND 体系里不存在）
        UiaSetTarget(rootWnd);
        UiaItem ui[kMaxUiaHover];
        int n = UiaGet(p, ui, kMaxUiaHover);
        for (int i = 0; i < n; ++i)
            PushCand(ClampRect(ui[i].r), ui[i].kind, ui[i].name);

        SortCands();
        if (rootWnd != g_hoverRoot) { g_level = 0; g_hoverRoot = rootWnd; }
        ApplyHoverLevel();
    } else {
        g_haveHover = false;
        g_hoverRoot = nullptr;
        g_level = 0;
    }

    bool changed = (g_haveHover != oldHave);
    if (g_haveHover && !EqualRect(&oldRect, &g_hoverRect)) changed = true;

    return changed;
}

static int HitHandle(RECT r, POINT p)
{
    // 整条边框都可抓：外侧 8px、内侧最多 4px；四角优先。
    // 小选区内侧容差按尺寸收缩，避免四角/对边互相吞并。
    const int kOut = 8;
    int w = r.right - r.left, h = r.bottom - r.top;
    int inX = std::min(4, w / 4), inY = std::min(4, h / 4);
    bool nearL = p.x >= r.left - kOut   && p.x <= r.left + inX;
    bool nearR = p.x >= r.right - inX   && p.x <= r.right + kOut;
    bool nearT = p.y >= r.top - kOut    && p.y <= r.top + inY;
    bool nearB = p.y >= r.bottom - inY  && p.y <= r.bottom + kOut;
    bool bandY = p.y >= r.top - kOut && p.y <= r.bottom + kOut;
    bool bandX = p.x >= r.left - kOut && p.x <= r.right + kOut;
    if (nearL && nearT) return 0;
    if (nearR && nearT) return 2;
    if (nearR && nearB) return 4;
    if (nearL && nearB) return 6;
    if (nearT && bandX) return 1;
    if (nearR && bandY) return 3;
    if (nearB && bandX) return 5;
    if (nearL && bandY) return 7;
    return -1;
}

static void ApplyResize(POINT p)
{
    RECT r = g_sel;
    switch (g_dragHandle) {
    case 0: r.left = p.x; r.top = p.y; break;
    case 1: r.top = p.y; break;
    case 2: r.right = p.x; r.top = p.y; break;
    case 3: r.right = p.x; break;
    case 4: r.right = p.x; r.bottom = p.y; break;
    case 5: r.bottom = p.y; break;
    case 6: r.left = p.x; r.bottom = p.y; break;
    case 7: r.left = p.x; break;
    default: break;
    }
    if (r.left > r.right) std::swap(r.left, r.right);
    if (r.top > r.bottom) std::swap(r.top, r.bottom);
    r = ClampRect(r);
    if (r.right - r.left < 2) r.right = r.left + 2;
    if (r.bottom - r.top < 2) r.bottom = r.top + 2;
    g_sel = r;
}

static RECT g_selSnap{ 0, 0, 0, 0 };
static std::vector<Shape> g_shapesSnap;
// 单层拖动时“上一帧画出去的位置”。必须按帧记录：拿拖拽起点的包围盒去作废，
// 来回拖或手抖时先前画过的那几条位置不在并集里，屏上就留下一串残影。
static RECT g_moveBox{ 0, 0, 0, 0 };

static void OffsetShape(Shape& s, int dx, int dy)
{
    s.a.x += dx; s.a.y += dy;
    s.b.x += dx; s.b.y += dy;
    for (auto& q : s.pts) { q.x += dx; q.y += dy; }
}

// 判断点在标注上（框选内部或线条附近）
static bool ShapeHit(const Shape& s, POINT p)
{
    int pad = std::max(4, s.width);
    if (s.type == T_STEP) {
        int r = StepDiameter(s.width) / 2 + pad;
        int dx = p.x - s.a.x, dy = p.y - s.a.y;
        return dx * dx + dy * dy <= r * r;
    }
    if (s.type == T_PEN) {
        for (auto& q : s.pts)
            if (abs(q.x - p.x) <= pad && abs(q.y - p.y) <= pad) return true;
        return false;
    }
    if (s.type == T_LINE || s.type == T_ARROW) {
        int x1 = s.a.x, y1 = s.a.y, x2 = s.b.x, y2 = s.b.y;
        int dx = x2 - x1, dy = y2 - y1;
        int len2 = dx * dx + dy * dy;
        if (!len2) return abs(p.x - x1) <= pad && abs(p.y - y1) <= pad;
        int t = ((p.x - x1) * dx + (p.y - y1) * dy) * 100 / len2;
        t = std::max(0, std::min(100, t));
        int px = x1 + dx * t / 100, py = y1 + dy * t / 100;
        return abs(p.x - px) <= pad && abs(p.y - py) <= pad;
    }
    RECT r = NormalizeRect(s.a, s.b);
    InflateRect(&r, pad, pad);
    return PtInRect(&r, p) != 0;
}

RECT ShapeBox(const Shape& s)
{
    if (s.type == T_STEP) {
        int r = StepDiameter(s.width) / 2;
        return RECT{ s.a.x - r, s.a.y - r, s.a.x + r, s.a.y + r };
    }
    RECT r = NormalizeRect(s.a, s.b);
    for (auto& q : s.pts) {
        r.left = std::min<LONG>(r.left, q.x);  r.top = std::min<LONG>(r.top, q.y);
        r.right = std::max<LONG>(r.right, q.x); r.bottom = std::max<LONG>(r.bottom, q.y);
    }
    return r;
}

// Shift 约束：矩形/椭圆 → 正方形/正圆；直线/箭头 → 水平或竖直
static POINT ShiftConstrain(const Shape& s, POINT q)
{
    if (!(GetKeyState(VK_SHIFT) & 0x8000)) return q;
    int dx = q.x - s.a.x, dy = q.y - s.a.y;
    if (s.type == T_RECT || s.type == T_ELLIPSE) {
        int m = std::max(abs(dx), abs(dy));
        q.x = s.a.x + (dx < 0 ? -m : m);
        q.y = s.a.y + (dy < 0 ? -m : m);
    } else if (s.type == T_LINE || s.type == T_ARROW) {
        if (abs(dx) >= abs(dy)) q.y = s.a.y;
        else q.x = s.a.x;
    }
    return q;
}

static void ClampToSel(RECT& r)
{
    r.left = std::max(r.left, g_sel.left);
    r.top = std::max(r.top, g_sel.top);
    r.right = std::min(r.right, g_sel.right);
    r.bottom = std::min(r.bottom, g_sel.bottom);
    if (r.right - r.left < 12) r.right = std::min<LONG>(g_sel.right, r.left + 12);
    if (r.bottom - r.top < 12) r.bottom = std::min<LONG>(g_sel.bottom, r.top + 12);
}

void CommitText()
{
    if (!g_edit) return;
    HWND h = g_edit;
    g_edit = nullptr;

    wchar_t buf[2048]{};
    GetWindowTextW(h, buf, 2048);

    RECT box = g_editBox;
    int fh = g_editFont;
    int sidx = g_editShape;

    DestroyWindow(h);
    g_editIdx = -1;
    g_editShape = -1;

    std::wstring t = buf;
    while (!t.empty() && (t.back() == L'\r' || t.back() == L'\n' || t.back() == L' ' || t.back() == L'\t'))
        t.pop_back();

    if (sidx >= 0 && sidx < (int)g_shapes.size()) {
        // 改的是已有文字图层：内容清空就当删掉这一层
        Shape& s = g_shapes[sidx];
        if (t.empty()) {
            g_shapes.erase(g_shapes.begin() + sidx);
            LogF("text layer %d removed (empty)", sidx);
        } else {
            s.text = t;
            s.a = POINT{ box.left,  box.top };
            s.b = POINT{ box.right, box.bottom };
            s.fontH = fh;
            s.fontFace = g_fontFace;
            s.bg = g_textBg;
            s.color = g_color;
            LogF("text layer %d edited: %d chars", sidx, (int)t.size());
        }
        g_redo.clear();
    } else if (!t.empty()) {
        Shape s;
        s.type = T_TEXT;
        s.color = g_color;
        s.fontH = fh;
        s.a = POINT{ box.left,  box.top };
        s.b = POINT{ box.right, box.bottom };
        s.text = t;
        s.fontFace = g_fontFace;
        s.bg = g_textBg;
        g_shapes.push_back(s);
        g_redo.clear();
        LogF("text: %d chars, font %d, box %ldx%ld", (int)t.size(), fh,
             box.right - box.left, box.bottom - box.top);
    }
    RefreshOverlays();
    UpdateToolbar();
}
void CancelText()
{
    if (!g_edit) return;
    HWND h = g_edit;
    g_edit = nullptr;
    g_editIdx = -1;
    g_editShape = -1;
    DestroyWindow(h);
    RefreshOverlays();
}

// 透明底输入框：把冻结画面贴回输入框，充当它的背景。
// EDIT 在透明底模式下不擦背景（BkMode TRANSPARENT + HOLLOW_BRUSH），删字、改字只
// 失效新字形那一小块、不擦底，旧字形就留在屏幕上，看着像“删不掉”。注意不能拿
// GetDC 直接往上画：那样写进去的像素会被随后的 WM_PAINT 整块盖掉，只剩 WM_ERASEBKGND
// 这条真正参与绘制的路可走。传入的 dc 已被系统裁到更新区，整块贴也只会落在该擦的地方。
static bool PaintEditBg(HWND h, HDC dc)
{
    if (g_textBg != CLR_NONE) return false;
    if (g_editIdx < 0 || g_editIdx >= (int)g_mons.size()) return false;
    const MonitorGrab& mg = g_mons[g_editIdx];
    if (!mg.dc || !dc) return false;

    RECT wr{};
    GetWindowRect(h, &wr);
    BitBlt(dc, 0, 0, wr.right - wr.left, wr.bottom - wr.top, mg.dc,
           wr.left - mg.rect.left, wr.top - mg.rect.top, SRCCOPY);
    return true;
}

// 这些消息会改动 EDIT 里的文字。改完必须整块带 ERASE 标记失效一次，
// 否则 EDIT 只增量重画新字形，旧字形没人擦。
static bool EditTextChanged(UINT m)
{
    switch (m) {
    case WM_CHAR: case WM_KEYDOWN: case WM_PASTE: case WM_CUT: case WM_CLEAR:
    case WM_UNDO: case WM_IME_CHAR: case WM_IME_COMPOSITION:
        return true;
    default:
        return false;
    }
}

static LRESULT CALLBACK EditProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_KEYDOWN) {
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if (w == VK_ESCAPE) { CancelText(); return 0; }
        if (w == VK_RETURN && ctrl) { CommitText(); return 0; }   // 普通 Enter 换行
    }
    // 透明底：输入框背景直接贴冻结画面，不用黑底
    if (m == WM_ERASEBKGND) {
        if (PaintEditBg(h, (HDC)w)) return 1;
        if (g_textBg == CLR_NONE) return 1;
    }
    // 焦点跑到自己的工具栏 / 色板上（改字号、改颜色）时不算结束输入
    if (m == WM_KILLFOCUS) {
        HWND nf = (HWND)l;
        DWORD pid = 0;
        if (nf) GetWindowThreadProcessId(nf, &pid);
        // nf==NULL：点到工具栏/色板这类不激活窗口，焦点被系统清空，不算结束输入
        if (nf && pid != GetCurrentProcessId()) CommitText();
    }
    LRESULT r = CallWindowProcW(g_editProc, h, m, w, l);
    // 文字改完之后再整块刷一次：底图重贴 + 当前文字重画，删掉的字才不会留在屏幕上
    if (EditTextChanged(m) && g_textBg == CLR_NONE && g_edit == h && IsWindow(h))
        InvalidateRect(h, nullptr, TRUE);
    return r;
}

// 在 boxVirt 处开一个多行输入框（内缩 2px，边框由父窗口绘制）
// base 非空 = 正在改一条已有的文字图层（shapeIdx 是它在 g_shapes 里的下标）
static void StartTextEditOn(HWND owner, RECT boxVirt, const Shape* base, int shapeIdx)
{
    CommitText();
    int idx = (int)GetWindowLongPtrW(owner, GWLP_USERDATA);
    if (idx < 0 || idx >= (int)g_mons.size()) return;
    const MonitorGrab& m = g_mons[idx];

    ClampToSel(boxVirt);
    g_editBox = boxVirt;
    g_editIdx = idx;
    g_editShape = base ? shapeIdx : -1;
    if (base) {
        g_editFont = base->fontH;
        g_fontFace = base->fontFace;
        g_color = base->color;
        g_textBg = base->bg;
    } else {
        g_editFont = g_fontH;
    }

    int lx = boxVirt.left - m.rect.left + 2;
    int ly = boxVirt.top - m.rect.top + 2;
    int lw = (boxVirt.right - boxVirt.left) - 4;
    int lh = (boxVirt.bottom - boxVirt.top) - 4;
    if (lw < 16) lw = 16;
    if (lh < 16) lh = 16;

    g_edit = CreateWindowExW(0, L"EDIT", L"",
                             WS_CHILD | WS_VISIBLE | ES_LEFT | ES_MULTILINE |
                             ES_AUTOVSCROLL | ES_NOHIDESEL | ES_WANTRETURN,
                             lx, ly, lw, lh, owner, (HMENU)1001,
                             GetModuleHandleW(nullptr), nullptr);
    if (!g_edit) { g_editIdx = -1; g_editShape = -1; return; }

    SendMessageW(g_edit, WM_SETFONT, (WPARAM)TextFont(g_editFont, g_fontFace), TRUE);
    SendMessageW(g_edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(2, 2));
    SendMessageW(g_edit, EM_SETLIMITTEXT, 2000, 0);
    if (base && !base->text.empty()) {
        SetWindowTextW(g_edit, base->text.c_str());
        SendMessageW(g_edit, EM_SETSEL, (WPARAM)base->text.size(), -1);  // 光标落到末尾，接着往下改
    }
    g_editProc = (WNDPROC)SetWindowLongPtrW(g_edit, GWLP_WNDPROC, (LONG_PTR)EditProc);
    SetFocus(g_edit);
    InvalidateRect(owner, nullptr, FALSE);
    if (base)
        LogF("text edit layer %d: box %ldx%ld font %d", shapeIdx,
             boxVirt.right - boxVirt.left, boxVirt.bottom - boxVirt.top, g_editFont);
    else
        LogF("text edit: box %ldx%ld font %d",
             boxVirt.right - boxVirt.left, boxVirt.bottom - boxVirt.top, g_editFont);
}

void StartTextEdit(HWND owner, RECT boxVirt)
{
    StartTextEditOn(owner, boxVirt, nullptr, -1);
}

// 另存为：覆盖层是 TOPMOST，保存框必须指定 owner 且临时把覆盖层降级，否则会被压在下面看不见
bool SaveInteractive(HWND owner)
{
    HideToolbar();
    g_magSuppress = true;  // 模态期间不画放大镜，免得贴在对话框上面
    RefreshOverlays();  // 对话框以覆盖层为 owner，会插在 owner 之上，冻结画面不用撤 topmost
    bool ok = SaveSelectionAs(owner);

    if (owner && IsWindow(owner)) SetForegroundWindow(owner);
    g_magSuppress = false;
    RefreshOverlays();
    UpdateToolbar();
    // 另存为会临时把 shell 命名空间加载进来，收尾把工作集还回去
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
    LogMem("after save dialog");
    return ok;
}

// 右键 = 重新拉选区：清掉选区与所有标注，回到刚进截图时的状态（画面仍冻结）。
// 没选区时右键才是“退出”。
static void ResetToSelecting(const char* why)
{
    if (g_edit) CancelText();
    HidePicker();
    HideFontList();
    HideTip();

    g_shapes.clear();
    g_redo.clear();
    g_pendingActive = false;
    g_hasSel = false;
    g_tool = T_NONE;
    g_dragMode = 0;
    g_dragHandle = -1;
    g_haveHover = false;
    g_hoverRect = RECT{ 0, 0, 0, 0 };
    ClearSnapGuides();

    LogF("reselect: %s", why);
    HideToolbar();
    RefreshOverlays();
}

// ---- 拖拽流畅度采样（只统计，不影响逻辑）：位移/缩放时记处理耗时与两次事件间隔 ----
namespace {
struct DragPerf { int n = 0; double sum = 0, max = 0, gapSum = 0, gapMax = 0, last = 0, t0 = 0; };
DragPerf g_dp;
// 拖拽期间的绘制采样：paint 耗时直接决定松手/拖动时的"连不连贯"
bool g_dpActive = false;
double g_dpPaintSum = 0, g_dpPaintMax = 0;
int g_dpPaintN = 0;

double QpcMs()
{
    static LARGE_INTEGER freq{};
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)freq.QuadPart;
}

void DragPerfBegin()
{
    g_dp = DragPerf();
    g_dp.last = QpcMs();
    g_dp.t0 = g_dp.last;
    g_dpActive = true;
    g_dpPaintSum = 0; g_dpPaintMax = 0; g_dpPaintN = 0;
}

void DragPerfTick(double startMs)
{
    double now = QpcMs();
    double dur = now - startMs;
    double gap = now - g_dp.last;
    g_dp.last = now;
    ++g_dp.n;
    g_dp.sum += dur;
    if (dur > g_dp.max) g_dp.max = dur;
    if (g_dp.n > 1) {
        g_dp.gapSum += gap;
        if (gap > g_dp.gapMax) g_dp.gapMax = gap;
    }
}

void DragPerfEnd(const char* tag)
{
    g_dpActive = false;
    if (g_dp.n <= 0) return;
    double total = QpcMs() - g_dp.t0;
    LogF("drag perf[%s] n=%d %.0fms handler avg=%.2f max=%.2f | gap avg=%.1f max=%.1f | %.0f fps"
         " | paint n=%d avg=%.2f max=%.2f",
         tag, g_dp.n, total, g_dp.sum / g_dp.n, g_dp.max,
         g_dp.n > 1 ? g_dp.gapSum / (g_dp.n - 1) : 0.0, g_dp.gapMax,
         total > 0 ? g_dp.n * 1000.0 / total : 0.0,
         g_dpPaintN, g_dpPaintN ? g_dpPaintSum / g_dpPaintN : 0.0, g_dpPaintMax);
    g_dp = DragPerf();
}
}  // namespace

// 按下：先处理各种点一下就结束的情形，再决定这次拖拽是什么类型
static LRESULT OnMouseDown(HWND hwnd)
{

        // GIF 模式：待录制时选区仍可拖动 / 缩放（跟截图一样），录完才变成"点一下播放"
        if (g_gifMode && GifPhaseId() != 0) {
            POINT s;
            GetCursorPos(&s);
            if (PtInRect(&g_sel, s)) GifOverlayClick();
            SetFocus(hwnd);
            return 0;
        }

        // 输入字号期间，点击画面仅结束输入，不新建标注
        if (g_sizeTyping) {
            g_sizeTyping = false;
            if (g_colorbar && IsWindow(g_colorbar)) InvalidateRect(g_colorbar, nullptr, FALSE);
            return 0;
        }

        // 输入文字期间，点击仅结束输入，不触发新动作
        if (g_edit) {
            CommitText();
            SetFocus(hwnd);
            return 0;
        }

        // 吸管模式：点击屏幕任意位置取色，然后重开取色面板
        if (g_eyedrop) {
            POINT s;
            GetCursorPos(&s);
            g_eyedrop = false;
            bool ok = false;
            COLORREF c = SamplePixel(s, &ok);
            if (ok) {
                ApplyPickColor(c);
                SyncPickFromColor(c);
            }
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            ShowPicker(g_pickTarget);
            return 0;
        }
        if (PickerVisible()) {
            HidePicker();  // 点回覆盖层：先收起取色面板
            return 0;
        }
        if (FontListVisible()) {
            HideFontList();
            return 0;
        }

        SetFocus(hwnd);
        g_activeOverlay = hwnd;

        // 只有真正开始拖动时才捕获鼠标。“点一下就完成”的动作（步骤序号、
        // 点已有文字图层再编辑）如果也捕获，WM_LBUTTONUP 会因为 g_dragMode==0
        // 提前 return，捕获永远不释放 —— 之后所有鼠标消息都被吞到覆盖层上，
        // 工具栏就再也点不动了。
        auto beginDrag = [hwnd](int mode) {
            g_dragMode = mode;
            SetCapture(hwnd);
            if (mode == 2 || mode == 3 || mode == 6) DragPerfBegin();
        };
        POINT p;
        GetCursorPos(&p);
        p = ClampPoint(p);

        if (!g_hasSel) {
            g_pressHover = g_haveHover;
            g_pressHoverRect = g_hoverRect;
            beginDrag(1);
            g_dragStart = p;
            g_sel = ClampRect(RECT{ p.x, p.y, p.x + 2, p.y + 2 });
            g_hasSel = true;
            HideToolbar();
        } else if (g_tool == T_MOVE) {
            // 移动工具：整体平移选区连同所有标注
            bool inSel = PtInRect(&g_sel, p) != 0;
            if (inSel || HitHandle(g_sel, p) >= 0) {
                beginDrag(6);
                g_dragStart = p;
                g_selSnap = g_sel;
                g_shapesSnap = g_shapes;
            }
        } else if (g_tool != T_NONE) {
            int h = HitHandle(g_sel, p);
            if (h >= 0 && !(GetKeyState(VK_CONTROL) & 0x8000)) {
                // 工具激活时，边框 / 四角拖拽仍然是调整选区
                beginDrag(3);
                g_dragHandle = h;
            } else if (PtInRect(&g_sel, p)) {
                // Ctrl + 左键：选中并拖动单个已有标注（再点一次切换到下层的对象）
                if (GetKeyState(VK_CONTROL) & 0x8000) {
                    int pick = -1;
                    for (int i = (int)g_shapes.size() - 1; i >= 0; --i) {
                        if (!ShapeHit(g_shapes[i], p)) continue;
                        if (i == g_moveIdx) continue;  // 跳过上次选中的，实现轮选
                        pick = i;
                        break;
                    }
                    if (pick < 0) {
                        for (int i = (int)g_shapes.size() - 1; i >= 0; --i)
                            if (ShapeHit(g_shapes[i], p)) { pick = i; break; }
                    }
                    if (pick >= 0) {
                        g_moveIdx = pick;
                        beginDrag(7);
                        g_dragStart = p;
                        g_shapesSnap = g_shapes;
                        g_moveBox = ShapeBox(g_shapes[pick]);
                        LogF("layer pick %d/%d", pick + 1, (int)g_shapes.size());
                        RefreshOverlays();
                        return 0;
                    }
                }
                if (g_tool == T_STEP) {
                    // 步骤序号：单击落点，不拖拽；编号由 RenumberSteps 按顺序重排
                    Shape sh;
                    sh.type = T_STEP;
                    sh.a = sh.b = p;
                    sh.width = g_width;
                    g_shapes.push_back(sh);
                    g_redo.clear();
                    LogF("step badge at (%d,%d)", p.x, p.y);
                    RefreshOverlays();
                    return 0;
                }
                if (g_tool == T_TEXT) {
                    // 点在已有文字图层上：直接接着改这一条，不必重新拉框
                    int hit = -1;
                    for (int i = (int)g_shapes.size() - 1; i >= 0; --i) {
                        if (g_shapes[i].type == T_TEXT && ShapeHit(g_shapes[i], p)) { hit = i; break; }
                    }
                    if (hit >= 0) {
                        RECT box = NormalizeRect(g_shapes[hit].a, g_shapes[hit].b);
                        g_moveIdx = hit;
                        Shape base = g_shapes[hit];  // 先拷贝：CommitText 里可能改动容器
                        g_dragMode = 0;
                        StartTextEditOn(hwnd, box, &base, hit);
                        RefreshOverlays();
                        UpdateToolbar();
                        return 0;
                    }
                    // 文本：按下后拖出文本框，松手才进输入
                    beginDrag(5);
                    g_pending.type = T_TEXT;
                    g_pending.a = p;
                    g_pending.b = p;
                    g_pending.color = g_color;
                    g_pending.fontH = g_fontH;
                    g_pending.width = g_width;
                    g_pending.pts.clear();
                    g_pendingActive = true;
                } else {
                    beginDrag(4);
                    g_pending.type = g_tool;
                    g_pending.a = p;
                    g_pending.b = p;
                    g_pending.color = g_color;
                    g_pending.width = g_width;
                    g_pending.style = g_mosaicStyle;
                    g_pending.arrow = g_arrowStyle;
                    g_pending.pts.clear();
                    g_pending.pts.push_back(p);
                    g_pendingActive = true;
                }
            } else {
                beginDrag(1);
                g_dragStart = p;
                g_sel = RECT{ p.x, p.y, p.x + 1, p.y + 1 };
            }
        } else {
            int h = HitHandle(g_sel, p);
            if (h >= 0) {
                beginDrag(3);
                g_dragHandle = h;
            } else if (PtInRect(&g_sel, p)) {
                beginDrag(2);
                g_dragStart = p;
                g_selStart = g_sel;
            } else {
                beginDrag(1);
                g_dragStart = p;
                g_sel = RECT{ p.x, p.y, p.x + 1, p.y + 1 };
            }
        }
        RefreshOverlays();
        return 0;
}

// 拖动：按 g_dragMode 分支处理，只刷改动区域
static LRESULT OnMouseMove(HWND hwnd)
{
        double tMove = QpcMs();
        POINT p;
        GetCursorPos(&p);

        if (g_dragMode == 1) {
            RECT was = g_sel;
            POINT q = SnapDragPoint(ClampPoint(p), true, true);
            RECT r = NormalizeRect(g_dragStart, q);
            g_sel = ClampRect(r);
            if (g_sel.right - g_sel.left < 2) g_sel.right = g_sel.left + 2;
            if (g_sel.bottom - g_sel.top < 2) g_sel.bottom = g_sel.top + 2;
            InvalidateUnion(was, g_sel, 40);
            UpdateToolbar();
            GifBarPlace();      // GIF 参数行跟着工具条/选区一起走
        } else if (g_dragMode == 2) {
            RECT was = g_sel;
            int dx = p.x - g_dragStart.x;
            int dy = p.y - g_dragStart.y;
            RECT r = g_selStart;
            OffsetRect(&r, dx, dy);
            if (r.left < g_vrect.left) OffsetRect(&r, g_vrect.left - r.left, 0);
            if (r.top < g_vrect.top) OffsetRect(&r, 0, g_vrect.top - r.top);
            if (r.right > g_vrect.right) OffsetRect(&r, g_vrect.right - r.right, 0);
            if (r.bottom > g_vrect.bottom) OffsetRect(&r, 0, g_vrect.bottom - r.bottom);
            SnapMoveRect(r);  // 整块移动时贴着画面上的边
            g_sel = r;
            if (g_shapes.empty()) InvalidateMoveUnion(was, g_sel);  // 没有标注：只刷移动的那几条窄带
            else InvalidateUnion(was, g_sel, 40);
            UpdateToolbar();
            GifBarPlace();
        } else if (g_dragMode == 3) {
            // 只吸"正在动的那几条边"：竖边拖只改 x，横边拖只改 y，四角两边都吸
            int hh = g_dragHandle;
            bool moveX = (hh == 0 || hh == 2 || hh == 3 || hh == 4 || hh == 6 || hh == 7);
            bool moveY = (hh == 0 || hh == 1 || hh == 2 || hh == 4 || hh == 5 || hh == 6);
            RECT was = g_sel;
            ApplyResize(SnapDragPoint(ClampPoint(p), moveX, moveY));
            if (g_shapes.empty()) InvalidateMoveUnion(was, g_sel);
            else InvalidateUnion(was, g_sel, 40);
            UpdateToolbar();
            GifBarPlace();
        } else if (g_dragMode == 4) {
            RECT was = ShapeBox(g_pending);
            POINT q = ClampPoint(p);
            if (g_pending.type == T_PEN) {
                if (g_pending.pts.empty() ||
                    abs(q.x - g_pending.pts.back().x) + abs(q.y - g_pending.pts.back().y) >= 2)
                    g_pending.pts.push_back(q);
            }
            q = ShiftConstrain(g_pending, q);
            g_pending.b = q;
            InvalidateUnion(was, ShapeBox(g_pending), 24);
        } else if (g_dragMode == 6) {
            RECT was = g_sel;
            int dx = p.x - g_dragStart.x, dy = p.y - g_dragStart.y;
            RECT r = g_selSnap;
            OffsetRect(&r, dx, dy);
            if (r.left < g_vrect.left) { dx += g_vrect.left - r.left;  OffsetRect(&r, g_vrect.left - r.left, 0); }
            if (r.top < g_vrect.top) { dy += g_vrect.top - r.top;    OffsetRect(&r, 0, g_vrect.top - r.top); }
            if (r.right > g_vrect.right) { dx -= r.right - g_vrect.right; OffsetRect(&r, g_vrect.right - r.right, 0); }
            if (r.bottom > g_vrect.bottom) { dy -= r.bottom - g_vrect.bottom; OffsetRect(&r, 0, g_vrect.bottom - r.bottom); }
            // 吸附可能微调整块位置：位移量要跟着重算，标注才不会跟选区脱开
            int oldLeft = r.left, oldTop = r.top;
            SnapMoveRect(r);
            dx += r.left - oldLeft;
            dy += r.top - oldTop;
            g_sel = r;
            g_shapes = g_shapesSnap;
            for (auto& s : g_shapes) OffsetShape(s, dx, dy);
            if (g_shapes.empty()) InvalidateMoveUnion(was, g_sel);
            else InvalidateUnion(was, g_sel, 40);
            UpdateToolbar();
            GifBarPlace();
        } else if (g_dragMode == 7) {
            if (g_moveIdx >= 0 && g_moveIdx < (int)g_shapesSnap.size() && g_moveIdx < (int)g_shapes.size()) {
                Shape s = g_shapesSnap[g_moveIdx];
                RECT was = g_moveBox;  // 上一帧落在屏上的位置
                int dx = p.x - g_dragStart.x, dy = p.y - g_dragStart.y;
                RECT bb = ShapeBox(s);
                if (bb.left + dx < g_sel.left) dx = g_sel.left - bb.left;
                if (bb.top + dy < g_sel.top) dy = g_sel.top - bb.top;
                if (bb.right + dx > g_sel.right) dx = g_sel.right - bb.right;
                if (bb.bottom + dy > g_sel.bottom) dy = g_sel.bottom - bb.bottom;
                OffsetShape(s, dx, dy);
                g_shapes[g_moveIdx] = s;
                RECT now = ShapeBox(s);
                if (!EqualRect(&was, &now)) {
                    g_moveBox = now;
                    // 余量要盖住笔画外扩（线宽一半）、抗锯齿和那圈虚线选框
                    InvalidateUnion(was, now, std::max(24, s.width + 12));
                }
            }
        } else if (g_dragMode == 5) {
            RECT was = ShapeBox(g_pending);
            POINT q = ClampPoint(p);
            q.x = std::max(g_sel.left, std::min<LONG>(q.x, g_sel.right));
            q.y = std::max(g_sel.top,  std::min<LONG>(q.y, g_sel.bottom));
            g_pending.b = q;
            InvalidateUnion(was, ShapeBox(g_pending), 24);
        } else {
            bool hoverChanged = false;
            if (!g_hasSel) hoverChanged = UpdateHover();
            if (hoverChanged) RefreshOverlays();  // 悬停窗口变了才整屏刷
            else RefreshCursorVisual();  // 否则只刷放大镜那一小块
        }
        // 放大镜跟着光标浮动，位置在图元脏矩形之外：拖动时只作废图元那几块，
        // 放大镜的旧位置（含像素网格和取色标签）就会沿轨迹留下来，看起来就是拖影。
        if (g_dragMode != 0) RefreshCursorVisual();
        if (g_dragMode == 2 || g_dragMode == 3 || g_dragMode == 6) DragPerfTick(tMove);
        return 0;
}

// 松手：吸附收尾、落图元，或把文本框交给输入
static LRESULT OnMouseUp(HWND hwnd)
{
        if (!g_dragMode) {
            // 兜底：任何路径下都不该留着悬空的鼠标捕获
            if (GetCapture() == hwnd) ReleaseCapture();
            return 0;
        }
        ReleaseCapture();
        POINT p;
        GetCursorPos(&p);
        if (g_dragMode == 2 || g_dragMode == 3 || g_dragMode == 6)
            DragPerfEnd(g_dragMode == 3 ? "resize" : (g_dragMode == 2 ? "move" : "move+shapes"));

        if (g_dragMode == 1) {
            // 松手时同样执行吸附，避免末次坐标覆盖拖拽中的吸附结果
            POINT q = SnapDragPoint(ClampPoint(p), true, true);
            RECT r = ClampRect(NormalizeRect(g_dragStart, q));
            if (r.right - r.left < 4 || r.bottom - r.top < 4) {
                if (g_pressHover) {
                    g_sel = ClampRect(g_pressHoverRect);  // 单击 → 采纳窗口
                    g_hasSel = true;
                    LogF("adopt window %ld,%ld %ldx%ld", g_sel.left, g_sel.top,
                         g_sel.right - g_sel.left, g_sel.bottom - g_sel.top);
                } else {
                    g_hasSel = false;
                }
            } else {
                g_sel = r;
                g_hasSel = true;
            }
            g_pressHover = false;
        } else if (g_dragMode == 4) {
            POINT q = ClampPoint(p);
            q = ShiftConstrain(g_pending, q);
            g_pending.b = q;
            if (g_pending.type == T_PEN) g_pending.pts.push_back(q);
            bool ok = true;
            if (g_pending.type == T_PEN) ok = g_pending.pts.size() >= 2;
            else ok = (abs(g_pending.b.x - g_pending.a.x) > 2 || abs(g_pending.b.y - g_pending.a.y) > 2);
            if (ok) {
                g_shapes.push_back(g_pending);
                g_redo.clear();
            }
            g_pendingActive = false;
        } else if (g_dragMode == 5) {
            POINT q = ClampPoint(p);
            q.x = std::max(g_sel.left, std::min<LONG>(q.x, g_sel.right));
            q.y = std::max(g_sel.top,  std::min<LONG>(q.y, g_sel.bottom));
            g_pending.b = q;

            RECT box = NormalizeRect(g_pending.a, g_pending.b);
            // 只点了一下没拖：给一个默认大小的文本框
            if (box.right - box.left < 40 || box.bottom - box.top < 18) {
                box.left = std::min<LONG>(g_pending.a.x, g_sel.right - 12);
                box.top = std::min<LONG>(g_pending.a.y, g_sel.bottom - 12);
                box.right = box.left + 260;
                box.bottom = box.top + (int)(g_fontH * 2.4) + 6;
                ClampToSel(box);
            }
            g_pendingActive = false;
            g_dragMode = 0;
            g_dragHandle = -1;
            StartTextEdit(hwnd, box);
            RefreshOverlays();
            UpdateToolbar();
            return 0;
        }

        LogF("sel %ld,%ld %ldx%ld%s", g_sel.left, g_sel.top,
             g_sel.right - g_sel.left, g_sel.bottom - g_sel.top,
             (g_snapV || g_snapH) ? " snap" : "");
        g_dragMode = 0;
        g_dragHandle = -1;
        ClearSnapGuides();
        RefreshOverlays();
        UpdateToolbar();
        return 0;
}

static LRESULT CALLBACK OverlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    int idx = (int)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (idx < 0 || idx >= (int)g_mons.size()) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        double t0 = NowMs();
        HDC hdc = BeginPaint(hwnd, &ps);
        const MonitorGrab& m = g_mons[idx];
        if (g_closingTrace) {
            RECT tr = ps.rcPaint;
            LogF("[close-trace] paint idx=%d sel=%d rc=(%ld,%ld,%ld,%ld) open=%d pins=%d",
                 idx, (int)g_hasSel, tr.left, tr.top, tr.right, tr.bottom,
                 (int)g_overlayOpen, PinCount());
        }
        if (m.bufDc) {
            // 全画在离屏缓冲里，最后一次 BitBlt 上屏：光标拖动时不再逐图元闪烁
            RECT r = ps.rcPaint;
            if (IsRectEmpty(&r)) r = RECT{ 0, 0, m.w, m.h };
            bool full = (r.left <= 0 && r.top <= 0 && r.right >= m.w && r.bottom >= m.h);
            DrawOverlay(m.bufDc, idx, full ? nullptr : &r);
            r.left = std::max<LONG>(0, r.left);
            r.top = std::max<LONG>(0, r.top);
            r.right = std::min<LONG>(m.w, r.right);
            r.bottom = std::min<LONG>(m.h, r.bottom);
            if (r.right > r.left && r.bottom > r.top)
                BitBlt(hdc, r.left, r.top, r.right - r.left, r.bottom - r.top,
                       m.bufDc, r.left, r.top, SRCCOPY);
        } else {
            DrawOverlay(hdc, idx, nullptr);
        }
        EndPaint(hwnd, &ps);
        g_paintSum += NowMs() - t0;
        ++g_paintN;
        if (g_dpActive) {
            double d = NowMs() - t0;
            g_dpPaintSum += d;
            if (d > g_dpPaintMax) g_dpPaintMax = d;
            ++g_dpPaintN;
        }

        if (g_firstPaint) {
            g_firstPaint = false;
            DwmFlush();
            LogF("hotkey->visible %.1f ms (capture %.1f ms)", MsSince(g_tHotkey), g_capMs);
        }
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_TIMER:
        // 光标不动时也要跟：UIA 元素树是异步算的，晚到一步就让选区自动变精细
        if (wp == HOVER_TIMER && g_overlayOpen && !g_hasSel && g_dragMode == 0 && !g_edit) {
            if (UpdateHover()) RefreshOverlays();
        }
        return 0;

    case WM_SETCURSOR: {
        static const wchar_t* kResizeCur[8] = {
            IDC_SIZENWSE, IDC_SIZENS, IDC_SIZENESW, IDC_SIZEWE,
            IDC_SIZENWSE, IDC_SIZENS, IDC_SIZENESW, IDC_SIZEWE
        };
        if (g_eyedrop) SetCursor(LoadCursorW(nullptr, IDC_CROSS));
        else if (g_dragMode == 3 && g_dragHandle >= 0) SetCursor(LoadCursorW(nullptr, kResizeCur[g_dragHandle]));
        else if (g_dragMode == 2 || g_dragMode == 6 || g_dragMode == 7) SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
        // GIF 预览态：选区里点一下就是播放 / 暂停，光标给手型
        // （之前这里是"可移动"的四向箭头，但点下去并不会移动选区，光标和实际行为对不上）
        else if (g_gifMode && (GifPhaseId() == 3 || GifPhaseId() == 4) && g_hasSel) {
            POINT pt; GetCursorPos(&pt);
            if (PtInRect(&g_sel, pt)) SetCursor(LoadCursorW(nullptr, IDC_HAND));
            else SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        }
        else if (g_tool == T_MOVE && g_hasSel) SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
        else if (g_hasSel && !g_edit) {
            POINT pt; GetCursorPos(&pt);
            int h = HitHandle(g_sel, pt);
            if (h >= 0) SetCursor(LoadCursorW(nullptr, kResizeCur[h]));
            else if (g_tool == T_NONE && PtInRect(&g_sel, pt)) SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
            else SetCursor(LoadCursorW(nullptr, IDC_CROSS));
        }
        else SetCursor(LoadCursorW(nullptr, IDC_CROSS));
        return TRUE;
    }

    case WM_MOUSEWHEEL: {
        // 悬停时滚轮换层：任务栏那一条 / 单个图标、整块聊天区 / 其中某一条
        if (g_hasSel || g_cands.size() < 2) return 0;
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        int lvl = g_level + (delta > 0 ? 1 : -1);
        if (lvl < 0) lvl = 0;
        if (lvl > (int)g_cands.size() - 1) lvl = (int)g_cands.size() - 1;
        if (lvl != g_level) {
            g_level = lvl;
            ApplyHoverLevel();
            const HoverCand* hc = HoverCandNowLocal();
            if (hc) LogF("hover level %d/%d -> %ldx%ld", g_level + 1, (int)g_cands.size(),
                         hc->r.right - hc->r.left, hc->r.bottom - hc->r.top);
            RefreshOverlays();
        }
        return 0;
    }

    case WM_LBUTTONDOWN:
        return OnMouseDown(hwnd);

    case WM_MOUSEMOVE:
        return OnMouseMove(hwnd);

    case WM_LBUTTONUP:
        return OnMouseUp(hwnd);

    case WM_RBUTTONUP:
        if (g_recMode) {                    // 录制模式右键 = 退回截图标注模式
            RecLeaveMode();
            return 0;
        }
        if (g_hasSel) {                     // 已有选区：右键重新拉选区，不退出
            ResetToSelecting("right click");
            return 0;
        }
        PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"cancel by right click");
        return 0;

    case WM_CHAR:
        if (g_sizeTyping) {
            if (SizeTypingKey((wchar_t)wp)) return 0;
            if (wp >= 32) return 0;
        }
        break;

    case WM_KEYDOWN: {
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if (g_edit) CommitText();  // 焦点被清空后仍能靠键盘收尾

        // GIF 模式：参数行上的动作都有键盘等价键，标注快捷键全部让位
        if (g_gifMode) {
            int ph = GifPhaseId();
            if (wp == VK_ESCAPE) { GifCancel(); return 0; }
            if (wp == VK_RETURN) {
                if (ph == 1 || ph == 2) GifStart();
                else if (ph == 3 || ph == 4) GifFinish();
                return 0;
            }
            if (wp == VK_SPACE) {
                if (ph == 2) GifTogglePause();
                else GifTogglePlay();
                return 0;
            }
            if (wp == 'R' && !ctrl) { GifRerecord(); return 0; }
            if (ctrl && wp == 'S') { GifSaveAs(); return 0; }
            if (ctrl && wp == 'C') { GifCopy(); return 0; }
            return 0;  // 其余键吞掉
        }

        // 录制模式：只认开始 / 退出 / 参数切换 / 方向键微调，标注快捷键全部让位
        if (g_recMode) {
            if (wp == VK_ESCAPE || wp == 'G') { RecLeaveMode(); return 0; }
            if (wp == VK_RETURN) { RecStartCountdown(); return 0; }
            if (wp >= '1' && wp <= '4') {
                static const int kFps[4] = { 10, 15, 20, 25 };
                g_cfg.recFps = kFps[wp - '1'];
                SaveSettings();
                UpdateToolbar();
                return 0;
            }
            if (wp == VK_OEM_4 || wp == VK_OEM_6) {
                static const int kSc[4] = { 100, 75, 50, 0 };
                int cur = 0;
                for (int i = 0; i < 4; ++i) if (kSc[i] == g_cfg.recScale) cur = i;
                int nxt = (cur + (wp == VK_OEM_6 ? 1 : 3)) % 4;
                g_cfg.recScale = kSc[nxt];
                SaveSettings();
                UpdateToolbar();
                return 0;
            }
            if (wp < VK_LEFT || wp > VK_DOWN) return 0;  // 其余键吞掉，方向键继续走下面的微调
        }


        // 字号输入态：Enter/Esc 收尾，别的键（含撤销、工具快捷键）先别触发
        if (g_sizeTyping) {
            if (wp == VK_RETURN || wp == VK_ESCAPE || wp == VK_TAB) {
                g_sizeTyping = false;
                if (g_colorbar && IsWindow(g_colorbar)) InvalidateRect(g_colorbar, nullptr, FALSE);
                return 0;
            }
            if (wp == VK_BACK) { SizeTypingKey(8); return 0; }
            return 0;
        }

        if (wp == VK_ESCAPE) {
            if (PickerVisible()) { HidePicker(); return 0; }
            if (FontListVisible()) { HideFontList(); return 0; }
            if (g_tool != T_NONE) { SetTool(T_NONE); UpdateToolbar(); return 0; }
            PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"cancel by Esc");
            return 0;
        }
        if (wp == VK_RETURN) {
            PerformAfterAction();  // 按设置：复制 / 保存 / 贴图 / 仅关闭
            PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"after enter");
            return 0;
        }
        // 工具条「GIF」按钮的键盘等价键，跟按钮提示 <G> 一致
        if (wp == 'G' && g_hasSel && !g_edit) { GifEnterMode(); return 0; }
        if (ctrl && (wp == 'C')) {
            double t0 = NowMs();
            bool ok = CopySelectionToClipboard();
            LogF("clipboard %s in %.1f ms", ok ? "ok" : "FAILED", NowMs() - t0);
            PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"after copy");
            return 0;
        }
        if (ctrl && (wp == 'S')) {
            bool ok = SaveInteractive(hwnd);
            LogF("save %s", ok ? "ok" : "cancel/fail");
            if (ok) PostMessageW(g_msg, MWM_CLOSE_OVERLAY, 0, (LPARAM)"after save");
            return 0;
        }
        if (ctrl && (wp == 'Z')) { UndoShape(); RefreshOverlays(); return 0; }
        if (ctrl && (wp == 'Y')) { RedoShape(); RefreshOverlays(); return 0; }

        // 工具快捷键（和悬停提示里写的一致）
        if (!ctrl) {
            ToolType t = T_NONE;
            switch (wp) {
            case 'R': t = T_RECT;    break;
            case 'O': t = T_ELLIPSE; break;
            case 'A': t = T_ARROW;   break;
            case 'L': t = T_LINE;    break;
            case 'P': t = T_PEN;     break;
            case 'T': t = T_TEXT;    break;
            case 'M': t = T_MOSAIC;  break;
            case 'N': t = T_STEP;    break;
            case 'V': t = T_MOVE;    break;
            default: break;
            }
            if (t != T_NONE) {
                if (g_hasSel) { SetTool(t); UpdateToolbar(); }
                return 0;
            }
        }

        if (g_hasSel && (wp == VK_LEFT || wp == VK_RIGHT || wp == VK_UP || wp == VK_DOWN)) {
            int step = shift ? 10 : 1;
            RECT r = g_sel;
            if (wp == VK_LEFT) { if (r.left - step >= g_vrect.left) OffsetRect(&r, -step, 0); }
            if (wp == VK_RIGHT) { if (r.right + step <= g_vrect.right) OffsetRect(&r, step, 0); }
            if (wp == VK_UP) { if (r.top - step >= g_vrect.top) OffsetRect(&r, 0, -step); }
            if (wp == VK_DOWN) { if (r.bottom + step <= g_vrect.bottom) OffsetRect(&r, 0, step); }
            g_sel = r;
            RefreshOverlays();
            UpdateToolbar();
            return 0;
        }
        return 0;
    }

    case WM_CTLCOLOREDIT: {
        HDC hdc = (HDC)wp;  // 输入时就按选的颜色显示，所见即所得。
        // 旧逻辑把偏暗颜色改为白色，选黑色也会变白，导致配色失效。
        SetTextColor(hdc, g_color);
        if (g_textBg == CLR_NONE) {
            SetBkMode(hdc, TRANSPARENT);
            // 透明底：只画字
            return (LRESULT)GetStockObject(HOLLOW_BRUSH);
        }
        SetBkColor(hdc, g_textBg);
        static HBRUSH br = nullptr;
        static COLORREF brc = 0xFFFFFFFF;
        if (!br || brc != g_textBg) {
            if (br) DeleteObject(br);
            br = CreateSolidBrush(g_textBg);
            brc = g_textBg;
        }
        return (LRESULT)br;
    }

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

//  生命周期
static void EnsureClasses()
{
    static bool done = false;
    if (done) return;
    done = true;

    HINSTANCE inst = GetModuleHandleW(nullptr);
    RegisterOverlayClass(inst);
    RegisterToolbarClasses(inst);
    RegisterPanelClasses(inst);
    RegisterPickerClass(inst);
    CreateUiFonts();
}

void RegisterOverlayClass(HINSTANCE inst)
{
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = OverlayProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    wc.lpszClassName = kOverlayClass;
    RegisterClassExW(&wc);
}

void RefreshOverlays()
{
    for (auto h : g_overlays) {
        if (IsWindow(h)) InvalidateRect(h, nullptr, FALSE);
    }
}

void SetTool(ToolType t)
{
    // 点同一个工具：展开 / 收起下方的颜色面板；切换工具：重新展开
    if (t == g_tool && t != T_NONE && t != T_MOVE) g_cbarOpen = !g_cbarOpen;
    else g_cbarOpen = (t != T_MOVE);
    if (t != g_tool) { HidePicker(); HideFontList(); }
    if (g_sizeTyping && t != T_TEXT) g_sizeTyping = false;  // 换到别的工具就退出字号输入
    g_tool = t;
    if (g_toolbar) InvalidateRect(g_toolbar, nullptr, FALSE);
    if (g_colorbar && IsWindow(g_colorbar)) InvalidateRect(g_colorbar, nullptr, FALSE);
    if (g_hasSel) UpdateToolbar();
    RefreshOverlays();
}

void HideToolbar()
{
    if (g_toolbar && IsWindow(g_toolbar)) ShowWindow(g_toolbar, SW_HIDE);
    if (g_colorbar && IsWindow(g_colorbar)) ShowWindow(g_colorbar, SW_HIDE);
    // 面板的展开状态不能跨轮次残留：留着 true，下一次迟到的 UpdateToolbar 就会把色板又点亮
    g_cbarOpen = false;
    if (g_toolbar && IsWindow(g_toolbar)) KillTimer(g_toolbar, TIP_TIMER);
    HideTip();
    HidePicker();
    HideFontList();
    g_hoverBtn = -1;
}

void HideOrphanToolbar()
{
    if (g_overlayOpen) return;   // 覆盖层还在，工具条就是活的，别动
    HideToolbar();
}

void UpdateToolbar()
{
    if (!g_hasSel) {
        HideToolbar();
        return;
    }
    // 覆盖层已经收起（贴图 / × / √ 之后）：迟到的 UpdateToolbar 不许把工具条和色板重新点亮。
    // 之前"贴图后色板还在、按 Esc 也去不掉"就是这里没有闸门。
    if (!g_overlayOpen) {
        HideToolbar();
        return;
    }

    // 从零拉新选区时不追光标：工具栏在松手后才出来，拖的时候不抢画面
    if (g_dragMode == 1 && !(g_toolbar && IsWindowVisible(g_toolbar))) return;

    HideFontList();
    EnsureClasses();
    if (!g_toolbar) {
        g_toolbar = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                    kToolbarClass, L"",
                                    WS_POPUP, 0, 0, ToolbarWidth(), ToolbarHeight(),
                                    g_activeOverlay, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!g_toolbar) return;
    }

    int w = ToolbarWidth();
    int h = ToolbarHeight();
    int x = g_sel.right - w;
    int y = g_sel.bottom + 10;

    POINT anchor{ g_sel.right - 1, g_sel.bottom - 1 };
    int mi = MonitorIndexAt(anchor);
    if (mi < 0) mi = 0;
    RECT mr = g_mons[mi].rect;

    if (y + h > mr.bottom) y = g_sel.top - 10 - h;
    if (y < mr.top) y = std::min<LONG>(mr.bottom - h, g_sel.bottom + 10);
    if (x < mr.left) x = mr.left + 8;
    if (x + w > mr.right) x = mr.right - w - 8;  // 工具栏常显：拖动选区 / 缩放 / 整体移动时跟着选区走（不再原地不动），
    // 位置没变就不重设窗口、不重绘，避免多余的重画
    RECT cur{};
    bool shown = IsWindowVisible(g_toolbar) != FALSE && GetWindowRect(g_toolbar, &cur) != FALSE;
    bool moved = !shown || cur.left != x || cur.top != y ||
                 cur.right - cur.left != w || cur.bottom - cur.top != h;
    bool zTouched = false;  // 这一轮是否真的动过窗口 z 序
    if (moved) {
        // SWP_NOZORDER：工具条本来就是覆盖层的 owner，z 序天然在它上面。
        // 每帧再 HWND_TOP 一次等于每帧重排 topmost 层，会让底下的覆盖层被反复重合成，
        // 拖选区时的顿挫感就是这么来的
        SetWindowPos(g_toolbar, HWND_TOP, x, y, w, h,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOZORDER);
        InvalidateRect(g_toolbar, nullptr, FALSE);
        zTouched = true;
    }

    // 工具激活且面板展开时，工具栏下方浮出颜色 / 线宽面板
    if (!g_colorbar) {
        g_colorbar = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                     L"SSCbarWnd", L"", WS_POPUP, 0, 0, CbarWidth(), CbarHeight(),
                                     g_activeOverlay, nullptr, GetModuleHandleW(nullptr), nullptr);
    }
    if (g_colorbar) {
        bool want = !g_gifMode && (g_tool != T_NONE && g_tool != T_MOVE && g_cbarOpen);
        if (!want) {
            ShowWindow(g_colorbar, SW_HIDE);
            HidePicker();
        } else {
            int cw = CbarWidth(), ch = CbarHeight();
            int cx = x;
            int cy = y + h + 3;
            if (cy + ch > mr.bottom) cy = y - 3 - ch;
            if (cy < mr.top) cy = std::min<LONG>(mr.bottom - ch, y + h + 3);
            if (cx + cw > mr.right) cx = mr.right - cw - 8;
            if (cx < mr.left) cx = mr.left + 8;

            RECT cc{};
            bool cshown = IsWindowVisible(g_colorbar) != FALSE && GetWindowRect(g_colorbar, &cc) != FALSE;
            bool cmoved = !cshown || cc.left != cx || cc.top != cy ||
                          cc.right - cc.left != cw || cc.bottom - cc.top != ch;
            if (cmoved) {
                SetWindowPos(g_colorbar, HWND_TOP, cx, cy, cw, ch, SWP_NOACTIVATE | SWP_SHOWWINDOW);
                InvalidateRect(g_colorbar, nullptr, FALSE);
                zTouched = true;
            }

            // 字号为自绘控件，无原生输入框；切换工具时退出输入态
            if (g_sizeTyping && g_tool != T_TEXT) g_sizeTyping = false;
        }
    }

    // 工具条 / 色板真的重排过才需要重码 z 序（平时鼠标移动不动 z 序，避免多余的重合成）
    if (zTouched) EnforcePanelZOrder();
}

bool g_capPreDimmed = false;
bool g_capDimmed = false;
bool g_closingTrace = false;
bool g_closingPaint = false;

void OpenOverlay()
{
    if (g_overlayOpen) return;

    g_recMode = false;
    EnsureClasses();
    QueryPerformanceCounter(&g_tHotkey);  // UIA 工作线程按需拉起：CoCreate + 首次跨进程调用约 100ms，
    // 在抓屏前启动，与抓屏并行，不增加可见延迟
    UiaStart();

    if (!CaptureAllMonitors()) return;
    g_capMs = MsSince(g_tHotkey);

    if (!g_capPreDimmed)
        BuildDimCache();  // 压暗副本只算一次，之后整屏贴图
    else
        LogF("open: pre-dimmed capture, skip dim cache");
    g_capDimmed = g_capPreDimmed;   // 记下"这一屏底图自带压暗"，关覆盖层前要反算回去

    if (!g_mons.empty() && g_mons[0].bits) {
        POINT q{ 600 - g_mons[0].rect.left, 500 - g_mons[0].rect.top };
        if (q.x > 0 && q.y > 0 && q.x < g_mons[0].w && q.y < g_mons[0].h) {
            BYTE* p = (BYTE*)g_mons[0].bits + ((size_t)q.y * g_mons[0].w + q.x) * 4;
            LogF("dbg capture px@600,500 = %02X%02X%02X", p[2], p[1], p[0]);
        }
    }

    g_shapes.clear();
    g_redo.clear();
    g_pendingActive = false;
    ResetShapeMemo();  // 冻结画面换了，马赛克缓存必须作废
    g_width = 3;  // 每次截图默认线宽 3px
    g_mosaicStyle = 0;  // 默认传统马赛克
    g_hasSel = false;
    // GIF 录完回场：把上一次的选区原样带回来，免得用户重新框一次
    if (g_gifPendingSel) {
        g_sel = g_gifSelRect;
        g_hasSel = true;
        // 备注：遮罩已用 WDA_EXCLUDEFROMCAPTURE 对抓屏隐身，抓到的底图里选区就是真实桌面，
        // 不需要再靠预览帧补洞（之前那段补丁会把正确像素再盖一遍）。
    }
    g_tool = T_NONE;
    g_dragMode = 0;
    g_dragHandle = -1;
    g_haveHover = false;
    g_hoverRect = RECT{ 0, 0, 0, 0 };
    g_magValid = false;
    g_paintSum = 0.0;
    g_paintN = 0;

    POINT cur{};
    GetCursorPos(&cur);
    int activeIdx = MonitorIndexAt(cur);
    if (activeIdx < 0) activeIdx = 0;

    HWND active = nullptr;

    bool canReuse = (g_overlays.size() == g_mons.size());
    if (canReuse) {
        for (auto h : g_overlays) {
            if (!IsWindow(h)) { canReuse = false; break; }
        }
    }

    if (canReuse) {
        for (int i = 0; i < (int)g_mons.size(); ++i) {
            RECT r = g_mons[i].rect;
            SetWindowLongPtrW(g_overlays[i], GWLP_USERDATA, (LONG_PTR)i);
            SetWindowPos(g_overlays[i], HWND_TOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top,
                         SWP_NOACTIVATE | SWP_NOZORDER);
            if (i == activeIdx) active = g_overlays[i];
        }
        LogF("overlay windows reused (%d)", (int)g_overlays.size());
    } else {
        for (auto h : g_overlays) {
            if (IsWindow(h)) DestroyWindow(h);
        }
        g_overlays.clear();
        g_toolbar = nullptr;
        g_colorbar = nullptr;

        for (int i = 0; i < (int)g_mons.size(); ++i) {
            RECT r = g_mons[i].rect;
            HWND h = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kOverlayClass, L"",
                                     WS_POPUP, r.left, r.top, r.right - r.left, r.bottom - r.top,
                                     nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            if (!h) continue;
            SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)i);
            g_overlays.push_back(h);
            if (i == activeIdx) active = h;
        }
        LogF("overlay windows created (%d)", (int)g_overlays.size());
    }

    if (g_overlays.empty()) {
        FreeMonitors();
        return;
    }

    g_overlayOpen = true;
    g_firstPaint = true;

    g_cands.clear();
    g_level = 0;
    g_hoverRoot = nullptr;

    for (auto h : g_overlays) ShowWindow(h, SW_SHOWNOACTIVATE);
    if (active) SetTimer(active, HOVER_TIMER, 40, nullptr);
    if (active) {
        SetForegroundWindow(active);
        SetFocus(active);
        g_activeOverlay = active;
    }
    for (auto h : g_overlays) UpdateWindow(h);

    LogF("open: %d monitor(s)", (int)g_mons.size());
}

// 冻结画面是在 GIF 录制遮罩还亮着的时候抓的，像素整体偏暗（0.56 倍）。
// 退出 GIF 模式时把它换成一张干净的：藏起来抓一张、重建压暗层、再显示回来。
// 只有用户真的退出 GIF（点 ×）才走这里，录完停手那一下不走，所以不影响"不许闪"。
void OverlayRecaptureBg()
{
    if (!g_overlayOpen) return;
    // 抓屏前必须先把自己的工具条藏掉，否则它会被拍进冻结画面，
    // 之后工具条挪到新位置，屏幕上就留下一块"幽灵工具条"（看起来像工具栏的阴影）
    HideToolbar();
    for (auto h : g_overlays)
        if (IsWindow(h)) ShowWindow(h, SW_HIDE);

    if (CaptureAllMonitors()) BuildDimCache();
    else LogF("recapture: capture failed");

    for (auto h : g_overlays)
        if (IsWindow(h)) {
            ShowWindow(h, SW_SHOWNOACTIVATE);
            UpdateWindow(h);
        }
    RefreshOverlays();
    LogF("recapture: background refreshed");
}

// 把"录制遮罩还亮着时抓到的压暗底图"就地反算回正常亮度：
// 压暗是 dim = bg * 143 / 255（overlay_paint.cpp 的 kDimKeep），可逆 → bg = dim * 255 / 143。
// 好处是全程不隐藏窗口、不重新抓屏，屏幕上不会有"突然变亮再变暗"的亮帧。
// 注意两点：
//  1) 只有记录选区所在那块显示器被遮罩压暗过，别的显示器抓的就是干净画面，不能动；
//  2) 遮罩是"整屏压暗 + 选区抠空"，所以选区内部本来就是干净像素，反算时不能碰，
//     否则选区内容会被提亮 1.78 倍。选区外那 3 圈边框像素（白/深）也用邻近像素补掉。
bool OverlayUndimBaked()
{
    if (!g_overlayOpen || !g_hasSel) return false;
    if (g_mons.empty()) return false;

    double t0 = NowMs();
    int done = 0;

    POINT sc{ (g_sel.left + g_sel.right) / 2, (g_sel.top + g_sel.bottom) / 2 };
    int maskMon = MonitorIndexAt(sc);   // 遮罩只盖记录选区所在的那一块
    for (int mi = 0; mi < (int)g_mons.size(); ++mi) {
        if (mi != maskMon) continue;     // 没被遮罩压暗过的显示器保持原样
        MonitorGrab& m = g_mons[mi];
        if (!m.bits || m.w <= 0 || m.h <= 0) continue;

        BYTE lut[256];
        for (int v = 0; v < 256; ++v) {
            int t = (v * 255 + 71) / 143;   // 反算并按四舍五入
            lut[v] = (BYTE)(t > 255 ? 255 : t);
        }

        int l = g_sel.left - m.rect.left;
        int t = g_sel.top - m.rect.top;
        int r = g_sel.right - m.rect.left;
        int b = g_sel.bottom - m.rect.top;
        if (l < 0) l = 0;
        if (t < 0) t = 0;
        if (r > m.w) r = m.w;
        if (b > m.h) b = m.h;

        BYTE* px = (BYTE*)m.bits;
        bool hole = (r > l && b > t);

        // 选区外围 3px 边框圈：这些像素是遮罩画的白/深线，反算会变成白框，必须跳过
        const int RB = 3;
        int gl = l - RB, gt = t - RB, gr = r + RB, gb = b + RB;
        if (gl < 0) gl = 0;
        if (gt < 0) gt = 0;
        if (gr > m.w) gr = m.w;
        if (gb > m.h) gb = m.h;

        for (int y = 0; y < m.h; ++y) {
            BYTE* row = px + (size_t)y * m.w * 4;
            bool inYSkip = hole && y >= gt && y < gb;
            if (!inYSkip) {
                for (int x = 0; x < m.w; ++x) {
                    BYTE* q = row + (size_t)x * 4;
                    q[0] = lut[q[0]];
                    q[1] = lut[q[1]];
                    q[2] = lut[q[2]];
                }
            } else {
                // 上下整段照常反算，只有左右两侧加选区本身要跳过
                for (int x = 0; x < gl; ++x) {
                    BYTE* q = row + (size_t)x * 4;
                    q[0] = lut[q[0]];
                    q[1] = lut[q[1]];
                    q[2] = lut[q[2]];
                }
                for (int x = gr; x < m.w; ++x) {
                    BYTE* q = row + (size_t)x * 4;
                    q[0] = lut[q[0]];
                    q[1] = lut[q[1]];
                    q[2] = lut[q[2]];
                }
            }
        }

        // 边框圈用"圈外一圈的像素"往外扩，3px 宽，几乎看不出来
        if (hole) {
            auto srcAt = [&](int x, int y) -> BYTE* {
                if (x < 0) x = 0;
                if (y < 0) y = 0;
                if (x > m.w - 1) x = m.w - 1;
                if (y > m.h - 1) y = m.h - 1;
                return px + ((size_t)y * m.w + x) * 4;
            };
            for (int y = gt; y < gb; ++y) {
                BYTE* row = px + (size_t)y * m.w * 4;
                int sy = (y < t) ? (t - RB - 1) : (y >= b ? b + RB : y);
                for (int x = gl; x < gr; ++x) {
                    if (x >= l && x < r && y >= t && y < b) continue;   // 选区内不动
                    int sx = x;
                    if (x < l) sx = l - RB - 1;
                    else if (x >= r) sx = r + RB;
                    BYTE* s = srcAt(sx, sy);
                    BYTE* q = row + (size_t)x * 4;
                    q[0] = s[0];
                    q[1] = s[1];
                    q[2] = s[2];
                }
            }
        }
        done++;
    }

    if (done > 0) BuildDimCache();
    LogF("undim baked: %d monitor(s) %.1f ms", done, NowMs() - t0);
    return done > 0;
}

// 关闭前的收尾漆屏：让覆盖层直接画真实桌面（去压暗、去框线/标签/控制点）。
// 隐藏覆盖层、贴图出场都发生在这一帧之后，屏幕上不会再出现"压暗 + 选区没点亮"的中间帧。
static void ClosePaintPlain(double tc)
{
    if (!g_overlayOpen || g_mons.empty() || g_overlays.empty()) return;
    if (g_hasSel && g_capDimmed) {
        // 这一轮的抓屏是在"已压暗的屏幕"上取的，先反算回真实亮度，否则漆屏会铺出压暗画面
        if (!OverlayUndimBaked()) OverlayRecaptureBg();
        g_capDimmed = false;
    }
    g_closingPaint = true;
    for (auto h : g_overlays) {
        if (IsWindow(h))
            RedrawWindow(h, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_NOCHILDREN);
    }
    LogF("[close-trace] +%.1f plain repaint", NowMs() - tc);
}

void CloseOverlay(const char* why)
{
    double tc = NowMs();
    g_closingTrace = true;
    LogF("[close-trace] begin (%s)", why);
    g_recMode = false;
    // 先把工具条/参数行收掉（这一步只影响那一条窄带），再把覆盖层同步刷成"最终画面"。
    HideToolbar();
    LogF("[close-trace] +%.1f toolbar hidden", NowMs() - tc);
    // 去压暗、去框线/标签/控制点：之后不管是隐藏覆盖层还是贴图出图，
    // 屏幕上那一帧已经和最终结果一样，不会再有亮度跳变。
    ClosePaintPlain(tc);
    GifOnOverlayClosed();  // GIF 模式下的采集、预览一并收掉
    if (g_edit) {
        HWND h = g_edit;
        g_edit = nullptr;
        DestroyWindow(h);
    }
    HideToolbar();
    // 贴图就位必须紧贴覆盖层隐藏：两步在同一个消息里做完，合成器只看到最终一帧
    PinShowPending();
    LogF("[close-trace] +%.1f pin shown", NowMs() - tc);

    for (auto h : g_overlays) {
        if (IsWindow(h)) {
            KillTimer(h, HOVER_TIMER);
            ShowWindow(h, SW_HIDE);  // 复用：只隐藏
        }
    }
    LogF("[close-trace] +%.1f overlays hidden", NowMs() - tc);

    UiaStop();
    g_cands.clear();
    g_level = 0;
    g_hoverRoot = nullptr;

    g_overlayOpen = false;
    g_hasSel = false;
    g_dragMode = 0;
    g_pendingActive = false;
    g_activeOverlay = nullptr;
    g_shapes.clear();
    g_redo.clear();
    g_magValid = false;
    g_editIdx = -1;

    if (g_paintN > 0)
        LogF("paint avg %.2f ms over %d frames", g_paintSum / g_paintN, g_paintN);
    LogShapeMemoStats();

    FreeMonitors();
    // 抓屏与 UIA 释放后把常驻页交回系统：托盘程序不该留一笔“高水位”工作集
    SetProcessWorkingSetSizeEx(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1, 0);
    LogF("close (%s)", why);
    LogMem("after close");
    g_closingTrace = false;
    g_closingPaint = false;
}

const HoverCand* HoverCandNow()
{
    return HoverCandNowLocal();
}
