// ============================================================
//  UI Automation 元素级命中
//
//  HWND 只能识别“子窗口”这一层：任务栏上的每个应用图标、聊天窗口里
//  的每一块内容，都是应用自己画出来的，在窗口体系里并不存在。
//  这类区域只有 UI Automation 能给出矩形。
//
//  做法：从光标下的顶层窗口起，用 RawViewWalker 逐层挑“包含该点、
//  面积最小”的子元素，得到一条从粗到细的元素链。整条链跑在工作线程
//  上（第一次跨进程调用要 60~80ms，之后 1~2ms），界面线程只读快照，
//  悬停判定不会被卡住。
// ============================================================
#include "app.h"
// NOMINMAX + WIN32_LEAN_AND_MEAN 下 windows.h 不带 rpcndr.h，
// 而 uiautomationcore.h 依赖那里的 `interface` 宏，先把 COM 头带上。
#include <objbase.h>
#include <oleauto.h>
#include <uiautomation.h>
#include <cstdio>
#include <cstring>

#pragma comment(lib, "uiautomationcore.lib")

static const int kMaxUia   = 8;    // 一条链最多留几层
static const int kMaxDepth = 10;   // 最多往下钻几层
static const int kMaxKids  = 300;  // 单层子元素扫描上限，防止超大列表拖慢

static CRITICAL_SECTION g_cs;
static bool   g_csReady  = false;
static HANDLE g_thread   = nullptr;
static volatile LONG g_run = 0;
static HWND   g_target   = nullptr;      // 界面线程写入：光标下的顶层窗口

static UiaItem g_items[kMaxUia];         // 工作线程写、界面线程读（锁内拷贝）
static int     g_count = 0;
static POINT   g_itemsPt{};
static LONG    g_gen = 0;

// 工作线程自己的去重状态
static HWND  g_lastTarget = nullptr;
static POINT g_lastPt{ -99999, -99999 };

static const wchar_t* TypeLabel(CONTROLTYPEID t)
{
    switch (t) {
    case UIA_ButtonControlTypeId:     return L"按钮";
    case UIA_TextControlTypeId:       return L"文本";
    case UIA_EditControlTypeId:       return L"输入框";
    case UIA_DocumentControlTypeId:   return L"文档";
    case UIA_PaneControlTypeId:       return L"面板";
    case UIA_GroupControlTypeId:      return L"分组";
    case UIA_ImageControlTypeId:      return L"图片";
    case UIA_ListItemControlTypeId:   return L"列表项";
    case UIA_TreeItemControlTypeId:   return L"树项";
    case UIA_TabItemControlTypeId:    return L"标签页";
    case UIA_ToolBarControlTypeId:    return L"工具条";
    case UIA_MenuItemControlTypeId:   return L"菜单项";
    case UIA_HyperlinkControlTypeId:  return L"链接";
    case UIA_WindowControlTypeId:     return L"窗口";
    case UIA_CustomControlTypeId:     return L"控件";
    case UIA_ScrollBarControlTypeId:  return L"滚动条";
    case UIA_SliderControlTypeId:     return L"滑块";
    case UIA_CheckBoxControlTypeId:   return L"复选框";
    case UIA_RadioButtonControlTypeId:return L"单选框";
    case UIA_ComboBoxControlTypeId:   return L"下拉框";
    case UIA_DataItemControlTypeId:   return L"数据项";
    case UIA_TabControlTypeId:        return L"标签";
    case UIA_ToolTipControlTypeId:    return L"提示";
    default:                          return L"";
    }
}

static void CopyLabel(wchar_t* dst, size_t cap, const wchar_t* src)
{
    dst[0] = 0;
    if (!src || !*src || cap < 2) return;
    size_t k = 0;
    for (const wchar_t* p = src; *p && k + 1 < cap; ++p) {
        wchar_t c = *p;
        if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
        dst[k++] = c;
    }
    while (k > 0 && dst[k - 1] == L' ') --k;
    // Chromium / Electron 的元素名常带 "App - " 后缀，只留可读部分
    if (k > 1 && dst[k - 1] == L'-') {
        --k;
        while (k > 0 && dst[k - 1] == L' ') --k;
    }
    dst[k] = 0;
}

// 从 root 开始逐层下降，把每一层的矩形都记下来（根 → 最细）
static void BuildChain(IUIAutomationTreeWalker* walker, IUIAutomationElement* root,
                       POINT pt, UiaItem* out, int& n)
{
    n = 0;
    IUIAutomationElement* cur = root;
    cur->AddRef();

    for (int depth = 0; depth < kMaxDepth; ++depth) {
        RECT cr{};
        if (FAILED(cur->get_CurrentBoundingRectangle(&cr)) || IsRectEmpty(&cr)) break;

        if (n < kMaxUia) {
            UiaItem& it = out[n++];
            it.r = cr;
            it.kind[0] = 0;
            it.name[0] = 0;
            CONTROLTYPEID t = 0;
            if (SUCCEEDED(cur->get_CurrentControlType(&t))) CopyLabel(it.kind, 12, TypeLabel(t));
            BSTR nm = nullptr;
            if (SUCCEEDED(cur->get_CurrentName(&nm)) && nm) {
                CopyLabel(it.name, 44, nm);
                SysFreeString(nm);
            }
        }

        // 选出包含该点、面积最小的子元素
        IUIAutomationElement* best = nullptr;
        double bestArea = 0;
        IUIAutomationElement* child = nullptr;
        if (FAILED(walker->GetFirstChildElement(cur, &child)) || !child) break;

        int seen = 0;
        while (child && seen < kMaxKids) {
            ++seen;
            RECT cc{};
            if (SUCCEEDED(child->get_CurrentBoundingRectangle(&cc)) && !IsRectEmpty(&cc) &&
                PtInRect(&cc, pt)) {
                double a = (double)(cc.right - cc.left) * (cc.bottom - cc.top);
                if (!best || a < bestArea) {
                    if (best) best->Release();
                    best = child;
                    best->AddRef();
                    bestArea = a;
                }
            }
            IUIAutomationElement* next = nullptr;
            walker->GetNextSiblingElement(child, &next);
            child->Release();
            child = next;
        }

        cur->Release();
        if (!best) break;
        cur = best;                      // 交接引用，继续往下
    }
    cur->Release();
}

static void Compute(IUIAutomation* uia, IUIAutomationTreeWalker* walker,
                    HWND target, POINT pt, UiaItem* out, int& n)
{
    n = 0;
    IUIAutomationElement* root = nullptr;
    if (FAILED(uia->ElementFromHandle(target, &root)) || !root) return;
    BuildChain(walker, root, pt, out, n);
    root->Release();
}

static DWORD WINAPI UiaMain(LPVOID)
{
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 0;

    IUIAutomation* uia = nullptr;
    IUIAutomationTreeWalker* walker = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER,
                                   __uuidof(IUIAutomation), (void**)&uia)) && uia) {
        uia->get_RawViewWalker(&walker);
    }
    if (!uia || !walker) {
        if (uia) uia->Release();
        CoUninitialize();
        return 0;
    }

    // 预热：第一次跨进程取元素要 60~80ms，先拿桌面空跑一次，免得第一下悬停卡顿
    {
        UiaItem tmp[kMaxUia];
        int tn = 0;
        Compute(uia, walker, GetDesktopWindow(), POINT{ 1, 1 }, tmp, tn);
    }

    while (InterlockedCompareExchange(&g_run, 1, 1) == 1) {
        HWND t = nullptr;
        EnterCriticalSection(&g_cs);
        t = g_target;
        LeaveCriticalSection(&g_cs);

        POINT p{};
        GetCursorPos(&p);
        if (t && IsWindow(t) &&
            (t != g_lastTarget || abs(p.x - g_lastPt.x) + abs(p.y - g_lastPt.y) >= 2)) {
            UiaItem buf[kMaxUia];
            int cnt = 0;
            Compute(uia, walker, t, p, buf, cnt);

            EnterCriticalSection(&g_cs);
            memcpy(g_items, buf, sizeof(buf));
            g_count   = cnt;
            g_itemsPt = p;
            ++g_gen;
            LeaveCriticalSection(&g_cs);

            g_lastTarget = t;
            g_lastPt     = p;
        }
        Sleep(16);
    }

    walker->Release();
    uia->Release();
    CoUninitialize();
    return 0;
}

// 线程常驻：CoInitialize + CoCreateInstance + 预热一共要 100ms 上下，
// 每次截图重来一遍会让第一下悬停变慢。这里只启动一次，之后“停”只是
// 清掉目标窗口，线程自己空转（每 16ms 一次 GetCursorPos，成本可忽略）。
void UiaStart()
{
    if (!g_csReady) {
        InitializeCriticalSection(&g_cs);
        g_csReady = true;
    }
    if (g_thread) {
        // 上一轮 Stop 没等到线程退出（跨进程调用卡住），先确认它到底走没走
        if (WaitForSingleObject(g_thread, 0) == WAIT_OBJECT_0) {
            CloseHandle(g_thread);
            g_thread = nullptr;
        } else {
            InterlockedExchange(&g_run, 1);
            g_lastTarget = nullptr;
            g_lastPt = POINT{ -99999, -99999 };
            return;
        }
    }
    InterlockedExchange(&g_run, 1);
    g_lastTarget = nullptr;
    g_lastPt = POINT{ -99999, -99999 };
    g_count = 0;
    g_thread = CreateThread(nullptr, 0, UiaMain, nullptr, 0, nullptr);
    LogF("uia: worker started");
}

void UiaStop()
{
    if (!g_thread) return;

    if (g_csReady) {
        EnterCriticalSection(&g_cs);
        g_target = nullptr;
        g_count  = 0;
        LeaveCriticalSection(&g_cs);
    }
    g_lastTarget = nullptr;
    g_lastPt = POINT{ -99999, -99999 };

    // 真的把线程收掉：UIA 客户端 + 跨进程对象合起来占 5~6 MB，
    // 托盘常驻期间没理由一直压着。截图开始时再拉起（约 100 ms，和抓屏并行）。
    InterlockedExchange(&g_run, 0);
    if (WaitForSingleObject(g_thread, 800) == WAIT_OBJECT_0) {
        CloseHandle(g_thread);
        g_thread = nullptr;
        LogF("uia: worker stopped");
    }
}

void UiaSetTarget(HWND h)
{
    if (!g_csReady) return;
    EnterCriticalSection(&g_cs);
    g_target = h;
    LeaveCriticalSection(&g_cs);
}

int UiaGet(POINT pt, UiaItem* out, int maxN)
{
    if (!g_csReady || !out || maxN <= 0) return 0;
    int n = 0;
    EnterCriticalSection(&g_cs);
    // 结果与当前鼠标点差 2px 以内才认，否则当作“还没算完”
    if (g_count > 0 && abs(pt.x - g_itemsPt.x) <= 2 && abs(pt.y - g_itemsPt.y) <= 2) {
        n = g_count < maxN ? g_count : maxN;
        memcpy(out, g_items, sizeof(UiaItem) * n);
    }
    LeaveCriticalSection(&g_cs);
    return n;
}