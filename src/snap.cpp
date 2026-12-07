// 像素级边缘吸附
// ------------------------------------------------------------
// 窗口矩形 / 子控件 / UIA 元素只能给出"一整块"边界：
// 浏览器画布里的分栏、自绘控件的边框、圆角对话框的圆角，在 HWND 体系里
// 根本不存在。这里直接在冻结的画面上做判定，找光标附近真实的边界线，
// 让选区任何一边都能贴上去 —— 与具体是哪个软件无关。
//
// 判定用两条互补的规则，都是为了把"真边界"和"文字/图案"分开：
//   1) 两侧是两片不同颜色的区域：跨过这条线左右（上下）各看 3px，
//      整条取样带里都必须有明显色差 —— 文字笔画做不到这么整齐。
//   2) 一条稳定的细线：线本身的跳变在整条取样带里都够强（表格线、分隔线）。
#include "app.h"
#include <algorithm>

namespace {

inline int ColorDiff(const BYTE* a, const BYTE* b)
{
    return abs((int)a[0] - (int)b[0]) + abs((int)a[1] - (int)b[1]) +
           abs((int)a[2] - (int)b[2]);            // BGRA，0..765
}

// 单屏像素视图，越界一律夹到边缘（跨屏时不至于读飞）
struct PixMap {
    const BYTE* base   = nullptr;
    int         w      = 0, h = 0;
    int         stride = 0;
    int         left   = 0, top = 0;

    const BYTE* At(int x, int y) const
    {
        if (x < 0) x = 0;
        if (x >= w) x = w - 1;
        if (y < 0) y = 0;
        if (y >= h) y = h - 1;
        return base + (size_t)y * stride + (size_t)x * 4;
    }
};

bool MapAt(POINT v, PixMap& pm)
{
    int idx = MonitorIndexAt(v);
    if (idx < 0) return false;
    const MonitorGrab& m = g_mons[idx];
    if (!m.bits || m.w <= 8 || m.h <= 8) return false;
    pm.base   = (const BYTE*)m.bits;
    pm.w      = m.w;
    pm.h      = m.h;
    pm.stride = m.w * 4;
    pm.left   = m.rect.left;
    pm.top    = m.rect.top;
    return true;
}

// 一道边跨越两像素取两边较大差：细到 1px 的分隔线也不会被跳过
inline int EdgeDiffX(const PixMap& pm, int x, int y)
{
    int d1 = ColorDiff(pm.At(x - 1, y), pm.At(x, y));
    int d2 = ColorDiff(pm.At(x, y), pm.At(x + 1, y));
    return d1 > d2 ? d1 : d2;
}
inline int EdgeDiffY(const PixMap& pm, int x, int y)
{
    int d1 = ColorDiff(pm.At(x, y - 1), pm.At(x, y));
    int d2 = ColorDiff(pm.At(x, y), pm.At(x, y + 1));
    return d1 > d2 ? d1 : d2;
}

const int kCrossMin  = 30;    // 两侧色差下限（≈单通道 10）
const int kLineMin   = 55;    // 细线跳变下限

struct EdgeEval {
    int strength = 0;         // 0 = 这里没有边
};

// 竖直边：x 处是不是一条边；yC ± br 是取样带
EdgeEval EvalEdgeX(const PixMap& pm, int x, int yC, int br)
{
    EdgeEval e;
    int rows = 0, crossRows = 0, lineRows = 0;
    int minCross = 765, minLine = 765;

    for (int dy = -br; dy <= br; ++dy) {
        int y = yC + dy;
        ++rows;

        int dLine = EdgeDiffX(pm, x, y);
        if (dLine < minLine) minLine = dLine;
        if (dLine >= kLineMin) ++lineRows;

        int cross = ColorDiff(pm.At(x - 3, y), pm.At(x + 3, y));
        if (cross < minCross) minCross = cross;
        if (cross >= kCrossMin) ++crossRows;
    }
    if (rows <= 0) return e;

    // 线本身也得真的在这：否则跨在边上的相邻像素分数一样高，会差 2~3px
    double onLine = minLine >= 40 ? 1.0 : 0.35;

    int cover = crossRows * 100 / rows;
    if (cover >= 85)                       e.strength = (int)((200 + minCross) * onLine);
    else if (cover >= 70)                  e.strength = (int)((120 + minCross / 2) * onLine);
    else if (lineRows * 100 / rows >= 85)  e.strength = 100 + minLine;
    return e;
}

EdgeEval EvalEdgeY(const PixMap& pm, int y, int xC, int br)
{
    EdgeEval e;
    int cols = 0, crossCols = 0, lineCols = 0;
    int minCross = 765, minLine = 765;

    for (int dx = -br; dx <= br; ++dx) {
        int x = xC + dx;
        ++cols;

        int dLine = EdgeDiffY(pm, x, y);
        if (dLine < minLine) minLine = dLine;
        if (dLine >= kLineMin) ++lineCols;

        int cross = ColorDiff(pm.At(x, y - 3), pm.At(x, y + 3));
        if (cross < minCross) minCross = cross;
        if (cross >= kCrossMin) ++crossCols;
    }
    if (cols <= 0) return e;

    double onLine = minLine >= 40 ? 1.0 : 0.35;

    int cover = crossCols * 100 / cols;
    if (cover >= 85)                      e.strength = (int)((200 + minCross) * onLine);
    else if (cover >= 70)                 e.strength = (int)((120 + minCross / 2) * onLine);
    else if (lineCols * 100 / cols >= 85) e.strength = 100 + minLine;
    return e;
}

// 两轮取样：先长后短。长边优先，短边兜住圆角/圆形/按钮圆角这类小边
const int kBandLong  = 16;
const int kBandShort = 5;

}   // namespace

bool SnapEdgeX(int x, int yCenter, int tol, int& outX)
{
    PixMap pm;
    if (!MapAt(POINT{ x, yCenter }, pm)) return false;

    int lx = x - pm.left;
    int ly = yCenter - pm.top;
    double bestScore = 0.0;
    int    bestX     = -1;

    for (int pass = 0; pass < 2 && bestX < 0; ++pass) {
        int br = pass == 0 ? kBandLong : kBandShort;
        double weight = pass == 0 ? 1.0 : 0.9;
        for (int dx = -tol; dx <= tol; ++dx) {
            int cx = lx + dx;
            if (cx < 4 || cx >= pm.w - 4) continue;
            EdgeEval e = EvalEdgeX(pm, cx, ly, br);
            if (!e.strength) continue;
            double score = e.strength * weight / (1.0 + 0.05 * abs(dx));
            if (score > bestScore) { bestScore = score; bestX = cx; }
        }
    }

    if (bestX < 0) return false;
    outX = bestX + pm.left;
    return true;
}

bool SnapEdgeY(int y, int xCenter, int tol, int& outY)
{
    PixMap pm;
    if (!MapAt(POINT{ xCenter, y }, pm)) return false;

    int lx = xCenter - pm.left;
    int ly = y - pm.top;
    double bestScore = 0.0;
    int    bestY     = -1;

    for (int pass = 0; pass < 2 && bestY < 0; ++pass) {
        int br = pass == 0 ? kBandLong : kBandShort;
        double weight = pass == 0 ? 1.0 : 0.9;
        for (int dy = -tol; dy <= tol; ++dy) {
            int cy = ly + dy;
            if (cy < 4 || cy >= pm.h - 4) continue;
            EdgeEval e = EvalEdgeY(pm, cy, lx, br);
            if (!e.strength) continue;
            double score = e.strength * weight / (1.0 + 0.05 * abs(dy));
            if (score > bestScore) { bestScore = score; bestY = cy; }
        }
    }

    if (bestY < 0) return false;
    outY = bestY + pm.top;
    return true;
}

// 光标附近同时找竖直 + 水平两条边：两者都中就是角点（直角边、圆角对话框
// 的直边段、卡片边角都能一次吸住）
void SnapPointEdges(POINT p, int tol, bool allowX, bool allowY,
                    POINT& out, bool& gotX, bool& gotY)
{
    out  = p;
    gotX = false;
    gotY = false;

    int v = 0;
    if (allowX && SnapEdgeX(p.x, p.y, tol, v)) { out.x = v; gotX = true; }
    if (allowY && SnapEdgeY(p.y, gotX ? out.x : p.x, tol, v)) { out.y = v; gotY = true; }
}