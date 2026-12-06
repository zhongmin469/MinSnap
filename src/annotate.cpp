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
        const int B = s.width + 5;      // 线宽即模糊程度：2/5/8/11/14 -> 格子 7/10/13/16/19 px
        for (int y = r.top; y < r.bottom; y += B) {
            for (int x = r.left; x < r.right; x += B) {
                bool ok = false;
                COLORREF c = SamplePixel(POINT{ x + B / 2, y + B / 2 }, &ok);
                if (!ok) continue;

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
