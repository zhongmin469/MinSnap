// 标注：图元模型与绘制
#include "app.h"
#include <algorithm>
#include <cmath>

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

static inline POINT ToLocal(POINT v, POINT o) { return POINT{ v.x - o.x, v.y - o.y }; }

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
    slot->px   = px;
    slot->face = face;
    slot->f = CreateFontW(-px, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                          DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                          CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, FontFaceName(face));
    return slot->f;
}

static RECT Normalize(POINT a, POINT b)
{
    RECT r{};
    r.left   = std::min(a.x, b.x);
    r.top    = std::min(a.y, b.y);
    r.right  = std::max(a.x, b.x);
    r.bottom = std::max(a.y, b.y);
    return r;
}

static void DrawArrow(HDC hdc, POINT a, POINT b, int width)
{
    const double head = 14.0 + width * 2.0;
    double dx = (double)(b.x - a.x), dy = (double)(b.y - a.y);
    double len = sqrt(dx * dx + dy * dy);
    if (len < 1.0) return;

    double ux = dx / len, uy = dy / len;
    POINT tip{ b.x, b.y };
    POINT base{ (LONG)(b.x - ux * head), (LONG)(b.y - uy * head) };

    MoveToEx(hdc, a.x, a.y, nullptr);
    LineTo(hdc, base.x, base.y);

    double px = -uy, py = ux;
    double halfW = head * 0.55;
    POINT p1{ (LONG)(base.x + px * halfW), (LONG)(base.y + py * halfW) };
    POINT p2{ (LONG)(base.x - px * halfW), (LONG)(base.y - py * halfW) };

    POINT tri[3]{ tip, p1, p2 };
    Polygon(hdc, tri, 3);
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

void DrawShape(HDC hdc, const Shape& s, POINT origin)
{
    if (s.type == T_NONE) return;

    HPEN pen = CreatePen(PS_SOLID, s.width, s.color);
    HGDIOBJ oldPen = SelectObject(hdc, pen);
    HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    SetBkMode(hdc, TRANSPARENT);

    POINT a = ToLocal(s.a, origin);
    POINT b = ToLocal(s.b, origin);

    switch (s.type) {
    case T_RECT:
        Rectangle(hdc, a.x, a.y, b.x, b.y);
        break;

    case T_ELLIPSE:
        Ellipse(hdc, a.x, a.y, b.x, b.y);
        break;

    case T_LINE:
        MoveToEx(hdc, a.x, a.y, nullptr);
        LineTo(hdc, b.x, b.y);
        break;

    case T_ARROW: {
        SelectObject(hdc, GetStockObject(NULL_BRUSH));
        DrawArrow(hdc, a, b, s.width);
        break;
    }

    case T_PEN:
        if (s.pts.size() >= 2) {
            std::vector<POINT> local;
            local.reserve(s.pts.size());
            for (auto& p : s.pts) local.push_back(ToLocal(p, origin));
            Polyline(hdc, local.data(), (int)local.size());
        }
        break;

    case T_MOSAIC: {
        RECT r = Normalize(s.a, s.b);
        if (s.style == 1) {
            // 高斯模糊：取区域像素 -> 三次盒式模糊 -> 贴回
            int w = 0, h = 0;
            std::vector<BYTE> px;
            if (GrabRegionBits(r, px, w, h)) {
                int rad = std::max(1, s.width);
                BlurBox(px, w, h, rad);
                BlurBox(px, w, h, rad);
                BlurBox(px, w, h, rad);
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
                if (sbmp && sbits) {
                    memcpy(sbits, px.data(), px.size());
                    HGDIOBJ ob0 = SelectObject(sdc, sbmp);
                    POINT lo = ToLocal(POINT{ r.left, r.top }, origin);
                    BitBlt(hdc, lo.x, lo.y, w, h, sdc, 0, 0, SRCCOPY);
                    SelectObject(sdc, ob0);
                }
            }
            break;
        }
        // 0 传统马赛克 / 2 粗颗粒（格子翻倍）/ 3 噪点磨砂（块色加确定性抖动）
        const int B = (s.style == 2) ? (s.width + 5) * 2 : s.width + 5;
        for (int y = r.top; y < r.bottom; y += B) {
            for (int x = r.left; x < r.right; x += B) {
                bool ok = false;
                COLORREF c = SamplePixel(POINT{ x + B / 2, y + B / 2 }, &ok);
                if (!ok) continue;
                if (s.style == 3) {
                    unsigned hs = (unsigned)(x * 73856093) ^ (unsigned)(y * 19349663);
                    int j = (int)(hs % 37) - 18;
                    c = RGB(std::max(0, std::min(255, GetRValue(c) + j)),
                            std::max(0, std::min(255, GetGValue(c) + j)),
                            std::max(0, std::min(255, GetBValue(c) + j)));
                }
                POINT lo = ToLocal(POINT{ x, y }, origin);
                RECT q{ lo.x, lo.y,
                        lo.x + (int)std::min<LONG>(B, r.right - x),
                        lo.y + (int)std::min<LONG>(B, r.bottom - y) };
                SetDCBrushColor(hdc, c);
                FillRect(hdc, &q, (HBRUSH)GetStockObject(DC_BRUSH));
            }
        }
        break;
    }

    case T_TEXT: {
        if (!s.text.empty()) {
            RECT box = Normalize(s.a, s.b);          // a/b 即文本框左上 / 右下
            RECT tr{ a.x, a.y, a.x + (box.right - box.left), a.y + (box.bottom - box.top) };

            // 底色：CLR_NONE 表示透明，直接漏出下面的截图
            if (s.bg != CLR_NONE) {
                HBRUSH bgb = CreateSolidBrush(s.bg);
                FillRect(hdc, &tr, bgb);
                DeleteObject(bgb);
            }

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

    SelectObject(hdc, oldBrush);
    SelectObject(hdc, oldPen);
    DeleteObject(pen);
}

void DrawShapes(HDC hdc, POINT origin)
{
    for (auto& s : g_shapes) DrawShape(hdc, s, origin);
    if (g_pendingActive) DrawShape(hdc, g_pending, origin);
}

void UndoShape()
{
    if (g_shapes.empty()) return;
    g_redo.push_back(g_shapes.back());
    g_shapes.pop_back();
}

void RedoShape()
{
    if (g_redo.empty()) return;
    g_shapes.push_back(g_redo.back());
    g_redo.pop_back();
}
