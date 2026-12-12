// BeetleView image annotations (see annotate.h).

#ifndef UNICODE
#define UNICODE
#endif
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN

#include "annotate.h"

#include <wrl/client.h>

#include <algorithm>
#include <cmath>

using Microsoft::WRL::ComPtr;

namespace annotate {
namespace {

constexpr size_t kMaxUndo = 100;

D2D1_RECT_F Box(const Item& it) {
    const auto &a = it.pts[0], &b = it.pts[1];
    return { std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y) };
}

bool HasBox(const Item& it) { return it.type == Tool::Rect || it.type == Tool::Ellipse; }
bool HasEnds(const Item& it) { return it.type == Tool::Line || it.type == Tool::Arrow; }
bool IsStroke(const Item& it) { return it.type == Tool::Pen || it.type == Tool::Marker; }

ComPtr<IDWriteTextLayout> Layout(const Gfx& gfx, const std::wstring& text, float size, bool centered) {
    ComPtr<IDWriteTextFormat> fmt;
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(gfx.dwrite->CreateTextFormat(L"Malgun Gothic", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, size, L"ko-kr", &fmt)))
        return nullptr;
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    if (centered) {
        fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
    if (FAILED(gfx.dwrite->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), fmt.Get(), 0, 0, &layout))) return nullptr;
    return layout;
}

ComPtr<ID2D1PathGeometry> Polyline(const Gfx& gfx, const std::vector<D2D1_POINT_2F>& pts, bool closed) {
    ComPtr<ID2D1PathGeometry> geo;
    ComPtr<ID2D1GeometrySink> sink;
    if (pts.empty() || FAILED(gfx.d2d->CreatePathGeometry(&geo)) || FAILED(geo->Open(&sink))) return nullptr;
    sink->BeginFigure(pts[0], closed ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
    if (pts.size() == 1) sink->AddLine({ pts[0].x + 0.01f, pts[0].y });  // a dot
    for (size_t i = 1; i < pts.size(); ++i) sink->AddLine(pts[i]);
    sink->EndFigure(closed ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
    if (FAILED(sink->Close())) return nullptr;
    return geo;
}

ComPtr<ID2D1StrokeStyle> RoundStroke(const Gfx& gfx) {
    ComPtr<ID2D1StrokeStyle> style;
    gfx.d2d->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                   D2D1_LINE_JOIN_ROUND), nullptr, 0, &style);
    return style;
}

float Distance(D2D1_POINT_2F p, D2D1_POINT_2F a, D2D1_POINT_2F b) {
    const float dx = b.x - a.x, dy = b.y - a.y, len2 = dx * dx + dy * dy;
    const float t = len2 > 0 ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / len2, 0.0f, 1.0f) : 0.0f;
    return std::hypot(p.x - (a.x + dx * t), p.y - (a.y + dy * t));
}

bool Inside(const D2D1_RECT_F& r, D2D1_POINT_2F p) { return p.x >= r.left && p.x <= r.right && p.y >= r.top && p.y <= r.bottom; }

bool OnOutline(const Gfx& gfx, const Item& it, D2D1_POINT_2F p, float tol) {
    const float d = tol + (it.type == Tool::Text || it.type == Tool::Number ? 0 : it.size / 2);
    if (IsStroke(it) || HasEnds(it)) {
        if (it.pts.size() == 1) return std::hypot(p.x - it.pts[0].x, p.y - it.pts[0].y) <= d;
        for (size_t i = 1; i < it.pts.size(); ++i)
            if (Distance(p, it.pts[i - 1], it.pts[i]) <= d) return true;
        return false;
    }
    if (it.type == Tool::Rect) {
        const D2D1_RECT_F r = Box(it);
        const D2D1_POINT_2F c[] = { { r.left, r.top }, { r.right, r.top }, { r.right, r.bottom }, { r.left, r.bottom } };
        for (int i = 0; i < 4; ++i)
            if (Distance(p, c[i], c[(i + 1) % 4]) <= d) return true;
        return false;
    }
    if (it.type == Tool::Ellipse) {
        const D2D1_RECT_F r = Box(it);
        ComPtr<ID2D1EllipseGeometry> geo;
        BOOL hit = FALSE;
        if (SUCCEEDED(gfx.d2d->CreateEllipseGeometry(D2D1::Ellipse({ (r.left + r.right) / 2, (r.top + r.bottom) / 2 },
                          (r.right - r.left) / 2, (r.bottom - r.top) / 2), &geo)))
            geo->StrokeContainsPoint(p, d * 2, nullptr, nullptr, &hit);
        return hit != FALSE;
    }
    return Inside(Bounds(gfx, it), p);
}

}  // namespace

// ---------------------------------------------------------------------------
// Doc
// ---------------------------------------------------------------------------
void Doc::Clear() { *this = Doc{}; }

std::vector<Item>& Doc::Change() {
    undo_.push_back(cur_);
    if (undo_.size() > kMaxUndo) undo_.erase(undo_.begin());
    redo_.clear();
    cur_.rev = nextRev_++;
    return cur_.items;
}

std::vector<Item>& Doc::Continue() {
    cur_.rev = nextRev_++;
    return cur_.items;
}

void Doc::CancelChange() {
    if (undo_.empty()) return;
    cur_ = std::move(undo_.back());
    undo_.pop_back();
}

void Doc::Undo() {
    if (undo_.empty()) return;
    redo_.push_back(std::move(cur_));
    cur_ = std::move(undo_.back());
    undo_.pop_back();
}

void Doc::Redo() {
    if (redo_.empty()) return;
    undo_.push_back(std::move(cur_));
    cur_ = std::move(redo_.back());
    redo_.pop_back();
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------
void Draw(const Gfx& gfx, ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, const Item& it) {
    if (it.pts.empty()) return;
    brush->SetColor(D2D1::ColorF(it.color, it.type == Tool::Marker ? 0.4f : 1.0f));
    switch (it.type) {
    case Tool::Rect:
        rt->DrawRectangle(Box(it), brush, it.size);
        break;
    case Tool::Ellipse: {
        const D2D1_RECT_F r = Box(it);
        rt->DrawEllipse(D2D1::Ellipse({ (r.left + r.right) / 2, (r.top + r.bottom) / 2 }, (r.right - r.left) / 2, (r.bottom - r.top) / 2),
            brush, it.size);
        break;
    }
    case Tool::Line:
        rt->DrawLine(it.pts[0], it.pts[1], brush, it.size, RoundStroke(gfx).Get());
        break;
    case Tool::Arrow: {
        const auto a = it.pts[0], b = it.pts[1];
        const float len = std::hypot(b.x - a.x, b.y - a.y);
        if (len < 0.5f) break;
        const float ux = (b.x - a.x) / len, uy = (b.y - a.y) / len;
        const float head = std::min(it.size * 4.5f + 4, len), half = head * 0.45f;
        const D2D1_POINT_2F base{ b.x - ux * head, b.y - uy * head };
        rt->DrawLine(a, { b.x - ux * head * 0.8f, b.y - uy * head * 0.8f }, brush, it.size, RoundStroke(gfx).Get());
        if (auto tri = Polyline(gfx, { b, { base.x - uy * half, base.y + ux * half }, { base.x + uy * half, base.y - ux * half } }, true))
            rt->FillGeometry(tri.Get(), brush);
        break;
    }
    case Tool::Pen:
    case Tool::Marker:
        if (auto geo = Polyline(gfx, it.pts, false)) rt->DrawGeometry(geo.Get(), brush, it.size, RoundStroke(gfx).Get());
        break;
    case Tool::Text:
        if (auto l = Layout(gfx, it.text, it.size, false)) rt->DrawTextLayout(it.pts[0], l.Get(), brush);
        break;
    case Tool::Number: {
        rt->FillEllipse(D2D1::Ellipse(it.pts[0], it.size / 2, it.size / 2), brush);
        const int lum = ((it.color >> 16) & 255) * 3 + ((it.color >> 8) & 255) * 6 + (it.color & 255);
        brush->SetColor(D2D1::ColorF(lum > 1600 ? 0x202020 : 0xFFFFFF));
        const std::wstring s = std::to_wstring(it.number);
        if (auto l = Layout(gfx, s, it.size * (s.size() > 2 ? 0.42f : 0.58f), true)) rt->DrawTextLayout(it.pts[0], l.Get(), brush);
        break;
    }
    default:
        break;
    }
}

D2D1_SIZE_F TextSize(const Gfx& gfx, const std::wstring& text, float size) {
    DWRITE_TEXT_METRICS m{};
    if (auto l = Layout(gfx, text, size, false)) l->GetMetrics(&m);
    return { m.widthIncludingTrailingWhitespace, m.height };
}

D2D1_RECT_F Bounds(const Gfx& gfx, const Item& it) {
    if (it.pts.empty()) return {};
    D2D1_RECT_F r{ it.pts[0].x, it.pts[0].y, it.pts[0].x, it.pts[0].y };
    if (it.type == Tool::Text) {
        const D2D1_SIZE_F s = TextSize(gfx, it.text, it.size);
        r.right += s.width;
        r.bottom += s.height;
        return r;
    }
    for (const auto& p : it.pts) {
        r.left = std::min(r.left, p.x); r.top = std::min(r.top, p.y);
        r.right = std::max(r.right, p.x); r.bottom = std::max(r.bottom, p.y);
    }
    const float m = it.size / 2;
    return { r.left - m, r.top - m, r.right + m, r.bottom + m };
}

// ---------------------------------------------------------------------------
// Editing
// ---------------------------------------------------------------------------
int HitTest(const Gfx& gfx, const std::vector<Item>& items, D2D1_POINT_2F p, float tol) {
    for (int i = static_cast<int>(items.size()) - 1; i >= 0; --i)
        if (OnOutline(gfx, items[i], p, tol)) return i;
    for (int i = static_cast<int>(items.size()) - 1; i >= 0; --i)
        if (HasBox(items[i]) && Inside(Box(items[i]), p)) return i;
    return -1;
}

std::vector<D2D1_POINT_2F> Grips(const Item& it) {
    if (HasEnds(it)) return it.pts;
    if (!HasBox(it)) return {};
    const auto a = it.pts[0], b = it.pts[1];
    return { a, { b.x, a.y }, b, { a.x, b.y } };
}

void MoveGrip(Item& it, int grip, D2D1_POINT_2F to) {
    if (HasEnds(it)) {
        it.pts[grip] = to;
        return;
    }
    (grip == 0 || grip == 3 ? it.pts[0] : it.pts[1]).x = to.x;
    (grip == 0 || grip == 1 ? it.pts[0] : it.pts[1]).y = to.y;
}

void Offset(Item& it, float dx, float dy) {
    for (auto& p : it.pts) { p.x += dx; p.y += dy; }
}

int NextNumber(const std::vector<Item>& items) {
    int n = 0;
    for (const auto& it : items)
        if (it.type == Tool::Number) n = std::max(n, it.number);
    return n + 1;
}

}  // namespace annotate
