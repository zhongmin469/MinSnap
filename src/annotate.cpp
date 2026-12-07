// 标注：图元模型与绘制。几何图元走 GDI+ 抗锯齿，文字和马赛克走 GDI
// （文字要 ClearType，马赛克是整块像素搬运）。
#include "app.h"
#include <algorithm>
#include <cmath>
#include <objidl.h>   // WIN32_LEAN_AND_MEAN 下 GDI+ 需要 IStream/IUnknown
#include <gdiplus.h>

#pragma comment(lib, "gdiplus.lib")

using std::min;
using std::max;
using Gdiplus::REAL;

std::vector<Shape> g_shapes;
std::vector<Shape> g_redo;
ToolType g_tool = T_NONE;
Shape g_pending;
bool g_pendingActive = false;
COLORREF g_color = RGB(255, 82, 82);
int g_width = 3;
int g_fontH = 22;
COLORREF g_customColor = RGB(255, 82, 82);
COLORREF g_textBg = CLR_NONE;
int g_fontFace = 0;
int g_mosaicStyle = 0;
int g_arrowStyle = 0;

static inline POINT ToLocal(POINT v, POINT o) { return POINT{ v.x - o.x, v.y - o.y }; }

// GDI+ 初始化：覆盖层与工具栏共用，启动时初始化一次，
// 初始化失败时退化为懒初始化。
bool EnsureGdiPlus()
{
    static bool tried = false;
    static ULONG_PTR token = 0;
    if (!tried) {
        tried = true;
        Gdiplus::GdiplusStartupInput in;
        if (Gdiplus::GdiplusStartup(&token, &in, nullptr) != Gdiplus::Ok) token = 0;
    }
    return token != 0;
}

namespace aa {

using namespace Gdiplus;

inline Color C(COLORREF c) { return Color(255, GetRValue(c), GetGValue(c), GetBValue(c)); }

// 圆头圆角的抗锯齿画笔。Gdiplus::Pen 的拷贝构造是私有的，
// 工厂返回派生结构体：C++17 由返回值直接构造，不发生拷贝。
struct RoundPen : Pen {
    RoundPen(COLORREF c, int w) : Pen(C(c), (REAL)(w < 1 ? 1 : w))
    {
        SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        SetLineJoin(LineJoinRound);
    }
};
inline RoundPen MakePen(COLORREF c, int w) { return RoundPen(c, w); }

struct Canvas {
    Graphics g;
    explicit Canvas(HDC dc) : g(dc)
    {
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(PixelOffsetModeHalf);
    }
};

} // namespace aa

// 文本可用字体（第一个是默认）
static const wchar_t* kFontFaces[] = {
    L"Microsoft YaHei UI", L"宋体", L"楷体", L"Consolas", L"黑体"
};
int FontFaceCount() { return (int)(sizeof(kFontFaces) / sizeof(kFontFaces[0])); }
const wchar_t* FontFaceName(int face)
{
    if (face < 0 || face >= FontFaceCount()) face = 0;
    return kFontFaces[face];
}

// 字号缓存：按 (字号, 字体) 取；16/22/30/40 是常用档，之外按需新建
HFONT TextFont(int px, int face)
{
    struct Entry { int px; int face; HFONT f; };
    static Entry cache[24]{};
    if (px < 8) px = 8;
    if (face < 0 || face >= FontFaceCount()) face = 0;
    for (auto& e : cache) if (e.f && e.px == px && e.face == face) return e.f;
    // 找到空槽；满了就复用最后一个（先删旧的）
    Entry* slot = nullptr;
    for (auto& e : cache) if (!e.f) { slot = &e; break; }
    if (!slot) {
        slot = &cache[23];
        DeleteObject(slot->f);
    }
    slot->px = px;
    slot->face = face;
    slot->f = CreateFontW(-px, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                          DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                          CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, FontFaceName(face));
    return slot->f;
}

// 按字形墨迹居中：先把字符串转成路径，量出真实墨迹框，再平移让墨迹中心压在盒子中心。
// 纯路径填充没有 ClearType 的彩色毛边，小字也不发虚。
void DrawTextInkCentered(HDC hdc, const wchar_t* s, int fontPx, bool bold,
                         const RECT& box, COLORREF color, const wchar_t* face,
                         const RECT* clip)
{
    if (!EnsureGdiPlus() || !s || !*s) return;

    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    if (clip) {
        g.SetClip(Gdiplus::RectF((REAL)clip->left, (REAL)clip->top,
                                 (REAL)(clip->right - clip->left),
                                 (REAL)(clip->bottom - clip->top)));
    }

    Gdiplus::FontFamily fam(face);
    if (!fam.IsAvailable()) {
        Gdiplus::FontFamily fallback(L"Microsoft YaHei UI");
        return DrawTextInkCentered(hdc, s, fontPx, bold, box, color,
                                   L"Microsoft YaHei UI", clip);
    }

    Gdiplus::RectF layout((REAL)box.left, (REAL)box.top,
                          (REAL)(box.right - box.left), (REAL)(box.bottom - box.top));
    Gdiplus::StringFormat fmt;
    fmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap | Gdiplus::StringFormatFlagsNoClip);
    fmt.SetAlignment(Gdiplus::StringAlignmentNear);
    fmt.SetLineAlignment(Gdiplus::StringAlignmentNear);

    Gdiplus::GraphicsPath path;
    path.AddString(s, -1, &fam, bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular,
                   (REAL)fontPx, layout, &fmt);

    Gdiplus::RectF ink;
    if (path.GetBounds(&ink) != Gdiplus::Ok) return;
    if (ink.Width <= 0.0f || ink.Height <= 0.0f) return;

    Gdiplus::Matrix m;
    m.Translate((REAL)box.left + ((REAL)(box.right - box.left) - ink.Width) / 2 - ink.X,
                (REAL)box.top  + ((REAL)(box.bottom - box.top) - ink.Height) / 2 - ink.Y);
    path.Transform(&m);

    Gdiplus::SolidBrush br(Gdiplus::Color(255, GetRValue(color), GetGValue(color), GetBValue(color)));
    g.FillPath(&br, &path);
}

static RECT Normalize(POINT a, POINT b)
{
    RECT r{};
    r.left = std::min(a.x, b.x);
    r.top = std::min(a.y, b.y);
    r.right = std::max(a.x, b.x);
    r.bottom = std::max(a.y, b.y);
    return r;
}

// 当前可用的 GDI+ 裁剪区（本地坐标）；覆盖层把标注裁在选区内
static RECT g_clipLocal{};
static bool g_clipValid = false;
// 4 种风格：0 实心（鼠标指针那种） 1 细线 V 2 圆点 3 燕尾
void DrawArrowShape(HDC hdc, POINT a, POINT b, int width, COLORREF col, int style)
{
    if (!EnsureGdiPlus()) return;

    double dx = (double)b.x - a.x, dy = (double)b.y - a.y;
    double len = sqrt(dx * dx + dy * dy);
    if (len < 1.0) return;
    double ux = dx / len, uy = dy / len;
    double px = -uy, py = ux;

    int w = width < 1 ? 1 : width;
    double head = 12.0 + w * 2.2;  // 头长随线宽长
    double maxHead = len * 0.72;  // 很短的箭头别让头盖住整根杆
    if (head > maxHead) head = maxHead;
    if (head < 6.0) head = 6.0;

    double bx = b.x - ux * head, by = b.y - uy * head;  // 头根部
    double halfW = head * 0.44;

    aa::Canvas cv(hdc);
    if (g_clipValid) {
        cv.g.SetClip(Gdiplus::RectF((REAL)g_clipLocal.left, (REAL)g_clipLocal.top,
                                    (REAL)(g_clipLocal.right - g_clipLocal.left),
                                    (REAL)(g_clipLocal.bottom - g_clipLocal.top)));
    }
    auto pen = aa::MakePen(col, w);
    Gdiplus::SolidBrush br(aa::C(col));

    switch (style) {
    case 1: {   // 细线 V：两笔斜线，不收口
        double L = head * 0.95;
        cv.g.DrawLine(&pen, (REAL)a.x, (REAL)a.y,
                      (REAL)(b.x - ux * head * 0.45), (REAL)(b.y - uy * head * 0.45));
        cv.g.DrawLine(&pen, (REAL)b.x, (REAL)b.y,
                      (REAL)(b.x - ux * L + px * L * 0.6), (REAL)(b.y - uy * L + py * L * 0.6));
        cv.g.DrawLine(&pen, (REAL)b.x, (REAL)b.y,
                      (REAL)(b.x - ux * L - px * L * 0.6), (REAL)(b.y - uy * L - py * L * 0.6));
        break;
    }
    case 2: {   // 圆点：杆 + 端点实心圆
        double r = max(2.5, w * 1.15 + 1.5);
        cv.g.DrawLine(&pen, (REAL)a.x, (REAL)a.y,
                      (REAL)(b.x - ux * r * 0.9), (REAL)(b.y - uy * r * 0.9));
        cv.g.FillEllipse(&br, (REAL)(b.x - r), (REAL)(b.y - r), (REAL)(r * 2), (REAL)(r * 2));
        break;
    }
    case 3: {   // 燕尾：尾部内凹的实心箭头（像钢笔尖 / 纸飞机）
        cv.g.DrawLine(&pen, (REAL)a.x, (REAL)a.y,
                      (REAL)(bx + ux * head * 0.12), (REAL)(by + uy * head * 0.12));
        Gdiplus::PointF pts[4] = {
            Gdiplus::PointF((REAL)b.x, (REAL)b.y),
            Gdiplus::PointF((REAL)(bx + px * halfW * 1.25), (REAL)(by + py * halfW * 1.25)),
            Gdiplus::PointF((REAL)(bx + ux * head * 0.14),  (REAL)(by + uy * head * 0.14)),
            Gdiplus::PointF((REAL)(bx - px * halfW * 1.25), (REAL)(by - py * halfW * 1.25))
        };
        cv.g.FillPolygon(&br, pts, 4);
        break;
    }
    default: {  // 0 实心三角，最接近鼠标指针
        cv.g.DrawLine(&pen, (REAL)a.x, (REAL)a.y, (REAL)bx, (REAL)by);
        Gdiplus::PointF pts[3] = {
            Gdiplus::PointF((REAL)b.x, (REAL)b.y),
            Gdiplus::PointF((REAL)(bx + px * halfW), (REAL)(by + py * halfW)),
            Gdiplus::PointF((REAL)(bx - px * halfW), (REAL)(by - py * halfW))
        };
        cv.g.FillPolygon(&br, pts, 3);
        break;
    }
    }
}

// 盒式模糊（滑动窗口），三次近似高斯；px 为 BGRA
static void BlurBox(std::vector<BYTE>& px, int w, int h, int r)
{
    if (r < 1 || w < 2 || h < 2) return;
    std::vector<BYTE> tmp(px.size());
    for (int y = 0; y < h; ++y) {
        const BYTE* src = px.data() + (size_t)y * w * 4;
        BYTE* dst = tmp.data() + (size_t)y * w * 4;
        int sum[3] = { 0, 0, 0 };
        for (int x = -r; x <= r; ++x) {
            int xx = std::max(0, std::min(w - 1, x));
            for (int c = 0; c < 3; ++c) sum[c] += src[xx * 4 + c];
        }
        int cnt = 2 * r + 1;
        for (int x = 0; x < w; ++x) {
            for (int c = 0; c < 3; ++c) dst[x * 4 + c] = (BYTE)(sum[c] / cnt);
            dst[x * 4 + 3] = 255;
            int xa = std::max(0, std::min(w - 1, x + r + 1));
            int xs = std::max(0, std::min(w - 1, x - r));
            for (int c = 0; c < 3; ++c) sum[c] += src[xa * 4 + c] - src[xs * 4 + c];
        }
    }
    for (int x = 0; x < w; ++x) {
        int sum[3] = { 0, 0, 0 };
        for (int y = -r; y <= r; ++y) {
            int yy = std::max(0, std::min(h - 1, y));
            for (int c = 0; c < 3; ++c) sum[c] += tmp[((size_t)yy * w + x) * 4 + c];
        }
        int cnt = 2 * r + 1;
        for (int y = 0; y < h; ++y) {
            BYTE* dst = px.data() + ((size_t)y * w + x) * 4;
            for (int c = 0; c < 3; ++c) dst[c] = (BYTE)(sum[c] / cnt);
            int ya = std::max(0, std::min(h - 1, y + r + 1));
            int ys = std::max(0, std::min(h - 1, y - r));
            for (int c = 0; c < 3; ++c)
                sum[c] += tmp[((size_t)ya * w + x) * 4 + c] - tmp[((size_t)ys * w + x) * 4 + c];
        }
    }
}

// 把一块 BGRA 像素贴回绘制目标（马赛克 / 模糊共用）
static void BlitRegionBits(HDC hdc, POINT dst, const std::vector<BYTE>& px, int w, int h)
{
    static HDC sdc = nullptr;
    static HBITMAP sbmp = nullptr;
    static void* sbits = nullptr;
    static int sw = 0, sh = 0;
    if (!sdc) sdc = CreateCompatibleDC(hdc);
    if (!sbmp || sw != w || sh != h) {
        if (sbmp) DeleteObject(sbmp);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        sbmp = CreateDIBSection(hdc, &bi, DIB_RGB_COLORS, &sbits, nullptr, 0);
        sw = w; sh = h;
    }
    if (!sbmp || !sbits) return;
    memcpy(sbits, px.data(), px.size());
    HGDIOBJ ob = SelectObject(sdc, sbmp);
    BitBlt(hdc, dst.x, dst.y, w, h, sdc, 0, 0, SRCCOPY);
    SelectObject(sdc, ob);
}

// 把一块像素按 B×B 取块内平均色（马赛克 / 毛玻璃的量化步骤）
static void QuantizeBlocks(std::vector<BYTE>& px, int w, int h, int B)
{
    if (B < 2) return;
    for (int y = 0; y < h; y += B) {
        int ye = std::min(y + B, h);
        for (int x = 0; x < w; x += B) {
            int xe = std::min(x + B, w);
            int sum[3] = { 0, 0, 0 };
            int n = (xe - x) * (ye - y);
            for (int yy = y; yy < ye; ++yy) {
                const BYTE* q = px.data() + ((size_t)yy * w + x) * 4;
                for (int xx = x; xx < xe; ++xx, q += 4) {
                    sum[0] += q[0]; sum[1] += q[1]; sum[2] += q[2];
                }
            }
            BYTE c0 = (BYTE)(sum[0] / n), c1 = (BYTE)(sum[1] / n), c2 = (BYTE)(sum[2] / n);
            for (int yy = y; yy < ye; ++yy) {
                BYTE* q = px.data() + ((size_t)yy * w + x) * 4;
                for (int xx = x; xx < xe; ++xx, q += 4) { q[0] = c0; q[1] = c1; q[2] = c2; }
            }
        }
    }
}

// 马赛克类标注每帧都要重新抓屏 + 最多 3 遍模糊，是拖动时最重的一笔开销。
// 冻结的屏幕像素在一次截图会话内不变，所以「矩形 + 风格 + 强度」都没变时结果完全一致，
// 缓存上一次的成品像素直接贴回去（单槽，多标注时最坏退化成重算，不会涨内存）。
struct MosaicMemo {
    RECT key{};  // 去夹取之前的原始矩形，缓存键
    RECT rect{};  // 实际生效矩形（GrabRegionBits 夹到屏幕内的结果），用于贴图定位
    int style = -1;
    int width = -1;
    std::vector<BYTE> px;
    int w = 0, h = 0;
    bool ok = false;
} g_mosaicMemo;
// 缓存命中统计：下次 OpenOverlay 时把上一次会话的数据写进日志，用来盯性能回归
static int g_memoBuilds = 0;
static int g_memoHits = 0;
static double g_memoBuildMs = 0.0;

void ResetShapeMemo()
{
    g_mosaicMemo = MosaicMemo{};
}

// 关闭覆盖层时打一行：重建几次、命中几次、每次重建平均多少毫秒（性能回归就看它）
void LogShapeMemoStats()
{
    if (g_memoBuilds + g_memoHits == 0) return;
    LogF("mosaic memo: rebuild %d (avg %.2f ms) / hit %d",
         g_memoBuilds, g_memoBuilds ? g_memoBuildMs / g_memoBuilds : 0.0, g_memoHits);
    g_memoBuilds = g_memoHits = 0;
    g_memoBuildMs = 0.0;
}

void DrawShape(HDC hdc, const Shape& s, POINT origin)
{
    if (s.type == T_NONE) return;

    POINT a = ToLocal(s.a, origin);
    POINT b = ToLocal(s.b, origin);

    switch (s.type) {
    case T_RECT:
    case T_ELLIPSE:
    case T_LINE:
    case T_PEN: {
        if (s.type == T_PEN && s.pts.size() < 2) break;
        if (!EnsureGdiPlus()) break;

        aa::Canvas cv(hdc);
        if (g_clipValid) {
            cv.g.SetClip(Gdiplus::RectF((REAL)g_clipLocal.left, (REAL)g_clipLocal.top,
                                        (REAL)(g_clipLocal.right - g_clipLocal.left),
                                        (REAL)(g_clipLocal.bottom - g_clipLocal.top)));
        }
        auto pen = aa::MakePen(s.color, s.width);

        if (s.type == T_RECT || s.type == T_ELLIPSE) {
            // GDI+ 的 DrawRectangle/DrawEllipse 遇到负的宽高什么都不画，
            // 所以先归一化成左上角 + 正宽高，否则只有「左上往右下」拉才看得见形状。
            int x0 = a.x < b.x ? a.x : b.x;
            int y0 = a.y < b.y ? a.y : b.y;
            int x1 = a.x < b.x ? b.x : a.x;
            int y1 = a.y < b.y ? b.y : a.y;
            if (s.type == T_RECT) {
                cv.g.DrawRectangle(&pen, (REAL)x0, (REAL)y0, (REAL)(x1 - x0), (REAL)(y1 - y0));
            } else {
                cv.g.DrawEllipse(&pen, (REAL)x0, (REAL)y0, (REAL)(x1 - x0), (REAL)(y1 - y0));
            }
        } else if (s.type == T_LINE) {
            cv.g.DrawLine(&pen, (REAL)a.x, (REAL)a.y, (REAL)b.x, (REAL)b.y);
        } else {
            std::vector<Gdiplus::PointF> pts;
            pts.reserve(s.pts.size());
            for (auto& p : s.pts) {
                POINT q = ToLocal(p, origin);
                pts.push_back(Gdiplus::PointF((REAL)q.x, (REAL)q.y));
            }
            cv.g.DrawLines(&pen, pts.data(), (INT)pts.size());
        }
        break;
    }

    case T_ARROW:
        DrawArrowShape(hdc, a, b, s.width, s.color, s.arrow);
        break;

    case T_MOSAIC: {
        RECT key = Normalize(s.a, s.b);
        if (key.right <= key.left || key.bottom <= key.top) break;

        RECT r = key;  // GrabRegionBits 会把 r 夹到屏幕内
        bool hit = g_mosaicMemo.ok && g_mosaicMemo.style == s.style &&
                   g_mosaicMemo.width == s.width && EqualRect(&g_mosaicMemo.key, &key);
        if (!hit) {
            LARGE_INTEGER f{}, t0{};
            QueryPerformanceCounter(&t0);
            int w = 0, h = 0;
            std::vector<BYTE> px;
            if (!GrabRegionBits(r, px, w, h)) break;

            if (s.style == 0) {
                // 0 普通马赛克（微信式）：格内平均色，格边长 4 + 强度档（5..13px）
                QuantizeBlocks(px, w, h, 4 + s.width);
            } else if (s.style == 1) {
                // 1 加强高斯模糊：半径 3×档 + 3（6..30px），三次盒式近似高斯
                int rad = 3 * s.width + 3;
                BlurBox(px, w, h, rad);
                BlurBox(px, w, h, rad);
                BlurBox(px, w, h, rad);
            } else {
                // 2 毛玻璃：两遍模糊 -> 3px 量化出磨砂颗粒 -> 提亮 18% + 细噪点
                int rad = std::max(2, 2 * s.width + 2);
                BlurBox(px, w, h, rad);
                BlurBox(px, w, h, rad);
                QuantizeBlocks(px, w, h, 3);
                for (int y = 0; y < h; ++y) {
                    BYTE* q = px.data() + (size_t)y * w * 4;
                    for (int x = 0; x < w; ++x, q += 4) {
                        // xorshift32：打散线性哈希的斜纹，颗粒更自然
                        unsigned hs = 2463534242u ^ (unsigned)(x * 73856093) ^ (unsigned)(y * 19349663);
                        hs ^= hs << 13; hs ^= hs >> 17; hs ^= hs << 5;
                        int j = (int)(hs % 15) - 7;
                        for (int c = 0; c < 3; ++c) {
                            int v = q[c] + (255 - q[c]) * 18 / 100 + j;
                            q[c] = (BYTE)std::max(0, std::min(255, v));
                        }
                    }
                }
            }
            g_mosaicMemo.key = key;
            g_mosaicMemo.rect = r;
            g_mosaicMemo.style = s.style;
            g_mosaicMemo.width = s.width;
            g_mosaicMemo.w = w;
            g_mosaicMemo.h = h;
            g_mosaicMemo.px.swap(px);
            g_mosaicMemo.ok = true;

            LARGE_INTEGER t1{};
            QueryPerformanceCounter(&t1);
            QueryPerformanceFrequency(&f);
            g_memoBuildMs += (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
            ++g_memoBuilds;
        } else {
            ++g_memoHits;
        }
        BlitRegionBits(hdc, ToLocal(POINT{ g_mosaicMemo.rect.left, g_mosaicMemo.rect.top }, origin),
                       g_mosaicMemo.px, g_mosaicMemo.w, g_mosaicMemo.h);
        break;
    }
    case T_STEP: {
        // 红底圆标 + 白色粗体数字；直径随线宽档联动；编号由 RenumberSteps 实时写入 style
        if (!EnsureGdiPlus()) break;
        int D = StepDiameter(s.width);
        REAL d = (REAL)D;
        REAL x = (REAL)a.x - d / 2, y = (REAL)a.y - d / 2;
        {
            aa::Canvas cv(hdc);
            if (g_clipValid) {
                cv.g.SetClip(Gdiplus::RectF((REAL)g_clipLocal.left, (REAL)g_clipLocal.top,
                                            (REAL)(g_clipLocal.right - g_clipLocal.left),
                                            (REAL)(g_clipLocal.bottom - g_clipLocal.top)));
            }
            Gdiplus::SolidBrush white(Gdiplus::Color(255, 255, 255, 255));
            cv.g.FillEllipse(&white, x, y, d, d);
            const REAL inset = 2.0f;  // 2px 白描边
            Gdiplus::SolidBrush red(aa::C(STEP_RED));
            cv.g.FillEllipse(&red, x + inset, y + inset, d - 2 * inset, d - 2 * inset);
        }

        // 数字按墨迹居中（路径填充）：行高居中会偏上，ClearType 在小圆里还会发毛边
        wchar_t num[8]{};
        swprintf_s(num, L"%d", s.style < 1 ? 1 : s.style);
        int digits = (s.style >= 100) ? 3 : (s.style >= 10 ? 2 : 1);
        float k = (digits == 1) ? 0.60f : (digits == 2 ? 0.50f : 0.42f);  // 位数多了自动缩，别顶出圆外
        int fs = (int)(D * k + 0.5f);
        RECT nb{ (LONG)(x + 0.5f), (LONG)(y + 0.5f), (LONG)(x + d + 0.5f), (LONG)(y + d + 0.5f) };
        DrawTextInkCentered(hdc, num, fs, true, nb, RGB(255, 255, 255),
                            L"Microsoft YaHei UI", g_clipValid ? &g_clipLocal : nullptr);
        break;
    }
    case T_TEXT: {
        if (!s.text.empty()) {
            RECT box = Normalize(s.a, s.b);  // a/b 即文本框左上 / 右下
            RECT tr{ a.x, a.y, a.x + (box.right - box.left), a.y + (box.bottom - box.top) };
            // 底色：CLR_NONE 表示透明，直接漏出下面的截图
            if (s.bg != CLR_NONE) {
                HBRUSH bgb = CreateSolidBrush(s.bg);
                FillRect(hdc, &tr, bgb);
                DeleteObject(bgb);
            }

            SetBkMode(hdc, TRANSPARENT);
            HGDIOBJ oldFont = SelectObject(hdc, TextFont(s.fontH, s.fontFace));
            SetTextColor(hdc, s.color);
            // DT_EDITCONTROL 与多行 EDIT 的折行、行高一致，预览即最终效果
            DrawTextW(hdc, s.text.c_str(), -1, &tr,
                      DT_LEFT | DT_TOP | DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX);
            SelectObject(hdc, oldFont);
        }
        break;
    }

    default:
        break;
    }
}

void RenumberSteps()
{
    int n = 0;
    for (auto& s : g_shapes) if (s.type == T_STEP) s.style = ++n;
}

// 正在被输入框编辑的那条文字层：旧内容由 EDIT 自己显示，这里跳过，
// 否则删字 / 改字时下面还留着一份旧文字，看起来像“删不掉”
extern HWND g_edit;
extern int g_editShape;

void DrawShapes(HDC hdc, POINT origin, const RECT* clipLocal)
{
    g_clipValid = (clipLocal != nullptr);
    if (clipLocal) g_clipLocal = *clipLocal;

    RenumberSteps();
    if (g_pendingActive && g_pending.type == T_STEP) {
        int last = 0;
        for (auto& s : g_shapes) if (s.type == T_STEP) last = s.style;
        g_pending.style = last + 1;
    }
    for (int i = 0; i < (int)g_shapes.size(); ++i) {
        if (g_edit && i == g_editShape) continue;
        DrawShape(hdc, g_shapes[i], origin);
    }
    if (g_pendingActive) DrawShape(hdc, g_pending, origin);

    g_clipValid = false;
}

void UndoShape()
{
    if (g_shapes.empty()) return;
    g_redo.push_back(g_shapes.back());
    g_shapes.pop_back();
    RenumberSteps();
}

void RedoShape()
{
    if (g_redo.empty()) return;
    g_shapes.push_back(g_redo.back());
    g_redo.pop_back();
    RenumberSteps();
}
