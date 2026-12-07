// 冻结画面上的像素级边缘吸附
//
// HWND / UIA 只能给出一整块边界，浏览器分栏、自绘控件边框、圆角对话框的圆角
// 在窗口体系里根本不存在。所以在抓下来的位图上直接找线：
//   1) 两侧是两片不同颜色，跨线 ±3px 有明显的整体色差（文字笔画做不到这么齐）；
//   2) 线本身是一条稳定的细跳变（表格线、分隔线）。
#include "app.h"
#include <algorithm>

namespace {

inline int ColorDiff(const BYTE* a, const BYTE* b)
{
    return abs((int)a[0] - (int)b[0]) + abs((int)a[1] - (int)b[1]) +
           abs((int)a[2] - (int)b[2]);  // BGRA，0..765
}

// 单屏像素视图，越界夹到边缘，跨屏时不会读飞
struct PixMap {
    const BYTE* base = nullptr;
    int w = 0;
    int h = 0;
    int stride = 0;
    int left = 0;
    int top = 0;

    const BYTE* At(int x, int y) const
    {
        x = std::clamp(x, 0, w - 1);
        y = std::clamp(y, 0, h - 1);
        return base + (size_t)y * stride + (size_t)x * 4;
    }
};

bool MapAt(POINT v, PixMap& pm)
{
    int idx = MonitorIndexAt(v);
    if (idx < 0) return false;
    const MonitorGrab& m = g_mons[idx];
    if (!m.bits || m.w <= 8 || m.h <= 8) return false;
    pm.base = (const BYTE*)m.bits;
    pm.w = m.w;
    pm.h = m.h;
    pm.stride = m.w * 4;
    pm.left = m.rect.left;
    pm.top = m.rect.top;
    return true;
}

// 同一个点按方向取像素：vertical 时 a 是 x、b 是 y
inline const BYTE* Px(const PixMap& pm, bool vertical, int a, int b)
{
    return vertical ? pm.At(a, b) : pm.At(b, a);
}

// 跨过一条边取两侧较大差，1px 的分隔线也不会被跳过
inline int EdgeDiff(const PixMap& pm, bool vertical, int a, int b)
{
    int d1 = ColorDiff(Px(pm, vertical, a - 1, b), Px(pm, vertical, a, b));
    int d2 = ColorDiff(Px(pm, vertical, a, b), Px(pm, vertical, a + 1, b));
    return d1 > d2 ? d1 : d2;
}

const int kCrossMin = 30;  // 两侧色差下限（约单通道 10）
const int kLineMin = 55;  // 细线跳变下限

struct EdgeEval {
    int strength = 0;  // 0 表示这里没有边
};
// a 处是不是一条边，b 是取样带中心，±br 取样
EdgeEval EvalEdge(const PixMap& pm, bool vertical, int a, int bCenter, int br)
{
    EdgeEval e;
    int rows = 0, crossRows = 0, lineRows = 0;
    int minCross = 765, minLine = 765;

    for (int d = -br; d <= br; ++d) {
        int b = bCenter + d;
        ++rows;

        int dLine = EdgeDiff(pm, vertical, a, b);
        if (dLine < minLine) minLine = dLine;
        if (dLine >= kLineMin) ++lineRows;

        int cross = ColorDiff(Px(pm, vertical, a - 3, b), Px(pm, vertical, a + 3, b));
        if (cross < minCross) minCross = cross;
        if (cross >= kCrossMin) ++crossRows;
    }
    if (rows <= 0) return e;  // 线本身得真的在这儿，否则压在边上的相邻像素分数一样高，结果会偏 2~3px
    double onLine = minLine >= 40 ? 1.0 : 0.35;

    int cover = crossRows * 100 / rows;
    if (cover >= 85) e.strength = (int)((200 + minCross) * onLine);
    else if (cover >= 70) e.strength = (int)((120 + minCross / 2) * onLine);
    else if (lineRows * 100 / rows >= 85) e.strength = 100 + minLine;
    return e;
}

// 取样带：先长后短。长带优先，短带兜住圆角、按钮圆角这种小边
const int kBandLong = 16;
const int kBandShort = 5;
// vertical = 找竖直边（a 是 x）；否则找水平边（a 是 y）。b 是沿线坐标。
bool FindEdge(bool vertical, int a, int b, int tol, int& out)
{
    POINT probe = vertical ? POINT{ a, b } : POINT{ b, a };
    PixMap pm;
    if (!MapAt(probe, pm)) return false;

    int la = a - (vertical ? pm.left : pm.top);
    int lb = b - (vertical ? pm.top : pm.left);
    int lim = vertical ? pm.w : pm.h;

    double bestScore = 0.0;
    int best = -1;

    for (int pass = 0; pass < 2 && best < 0; ++pass) {
        int br = pass == 0 ? kBandLong : kBandShort;
        double weight = pass == 0 ? 1.0 : 0.9;
        for (int d = -tol; d <= tol; ++d) {
            int ca = la + d;
            if (ca < 4 || ca >= lim - 4) continue;
            EdgeEval e = EvalEdge(pm, vertical, ca, lb, br);
            if (!e.strength) continue;
            double score = e.strength * weight / (1.0 + 0.05 * abs(d));
            if (score > bestScore) { bestScore = score; best = ca; }
        }
    }

    if (best < 0) return false;
    out = best + (vertical ? pm.left : pm.top);
    return true;
}

}   // namespace

bool SnapEdgeX(int x, int yCenter, int tol, int& outX)
{
    return FindEdge(true, x, yCenter, tol, outX);
}

bool SnapEdgeY(int y, int xCenter, int tol, int& outY)
{
    return FindEdge(false, y, xCenter, tol, outY);
}

// 光标附近同时找竖直和水平两条边，都中就落在角点上
void SnapPointEdges(POINT p, int tol, bool allowX, bool allowY,
                    POINT& out, bool& gotX, bool& gotY)
{
    out = p;
    gotX = false;
    gotY = false;

    int v = 0;
    if (allowX && SnapEdgeX(p.x, p.y, tol, v)) { out.x = v; gotX = true; }
    if (allowY && SnapEdgeY(p.y, gotX ? out.x : p.x, tol, v)) { out.y = v; gotY = true; }
}
