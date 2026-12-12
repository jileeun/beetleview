// BeetleView screen capture: GDI screen grabbing + a full-screen selection overlay
// (region, fixed region, window, window control, freehand) with a magnifier. A region can be moved and
// resized before choosing what to do with it (image, video, GIF).

#ifndef UNICODE
#define UNICODE
#endif
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN

#include "capture.h"
#include "recorder.h"
#include "theme.h"

#include <windowsx.h>
#include <dwmapi.h>
#include <imm.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "imm32.lib")
#pragma comment(lib, "user32.lib")

namespace capture {
namespace {

const wchar_t* kOverlayClass = L"BeetleViewCaptureOverlay";
using theme::Gdi;
const COLORREF kAccent = Gdi(theme::kGold);
const COLORREF kRed = RGB(235, 60, 60);

// ---------------------------------------------------------------------------
// 32bpp top-down DIB section selected into its own memory DC.
// ---------------------------------------------------------------------------
struct Dib {
    HDC dc = nullptr;
    HBITMAP bmp = nullptr;
    HGDIOBJ old = nullptr;
    uint32_t* bits = nullptr;
    int w = 0, h = 0;

    bool Create(int width, int height) {
        Destroy();
        if (width <= 0 || height <= 0) return false;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = width;
        bi.bmiHeader.biHeight = -height;  // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        HDC screen = GetDC(nullptr);
        dc = CreateCompatibleDC(screen);
        void* p = nullptr;
        bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &p, nullptr, 0);
        ReleaseDC(nullptr, screen);
        if (!dc || !bmp) { Destroy(); return false; }
        old = SelectObject(dc, bmp);
        bits = static_cast<uint32_t*>(p);
        w = width;
        h = height;
        return true;
    }
    void Destroy() {
        if (dc && old) SelectObject(dc, old);
        if (bmp) DeleteObject(bmp);
        if (dc) DeleteDC(dc);
        dc = nullptr; bmp = nullptr; old = nullptr; bits = nullptr; w = h = 0;
    }
    ~Dib() { Destroy(); }
};

RECT VirtualScreen() {
    int x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    return { x, y, x + GetSystemMetrics(SM_CXVIRTUALSCREEN), y + GetSystemMetrics(SM_CYVIRTUALSCREEN) };
}

int Width(const RECT& r) { return r.right - r.left; }
int Height(const RECT& r) { return r.bottom - r.top; }

void DrawCursorImage(HDC dc, HCURSOR cursor, POINT screenPos, int originX, int originY) {
    ICONINFO ii{};
    if (!cursor || !GetIconInfo(cursor, &ii)) return;
    DrawIconEx(dc, screenPos.x - static_cast<int>(ii.xHotspot) - originX,
        screenPos.y - static_cast<int>(ii.yHotspot) - originY, cursor, 0, 0, 0, nullptr, DI_NORMAL);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
}

// Draws the current system cursor (shape and position).
void DrawCursor(HDC dc, int originX, int originY) {
    CURSORINFO ci{ sizeof(ci) };
    if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING)) return;
    DrawCursorImage(dc, ci.hCursor, ci.ptScreenPos, originX, originY);
}

// Copies the given screen rectangle into a DIB (opaque pixels).
bool Grab(Dib& d, const RECT& r, bool cursor) {
    if (!d.Create(Width(r), Height(r))) return false;
    HDC screen = GetDC(nullptr);
    BOOL ok = BitBlt(d.dc, 0, 0, d.w, d.h, screen, r.left, r.top, SRCCOPY | CAPTUREBLT);
    ReleaseDC(nullptr, screen);
    if (cursor) DrawCursor(d.dc, r.left, r.top);
    GdiFlush();
    const size_t n = static_cast<size_t>(d.w) * d.h;
    for (size_t i = 0; i < n; ++i) d.bits[i] |= 0xFF000000u;
    return ok != FALSE;
}

// Copies a sub-rectangle (DIB coordinates) of a DIB into an Image.
bool CopyOut(const Dib& d, RECT r, Image& out) {
    RECT bounds{ 0, 0, d.w, d.h };
    if (!IntersectRect(&r, &r, &bounds)) return false;
    out.width = Width(r);
    out.height = Height(r);
    out.pixels.resize(static_cast<size_t>(out.width) * out.height);
    for (int y = 0; y < out.height; ++y)
        memcpy(&out.pixels[static_cast<size_t>(y) * out.width], &d.bits[static_cast<size_t>(r.top + y) * d.w + r.left],
            static_cast<size_t>(out.width) * 4);
    return true;
}

// Draws a normal arrow cursor at screen position `pos` into an interactive capture
// (the live cursor is the overlay's crosshair, so its shape can't be used).
void DrawArrowCursor(Image& img, POINT origin, POINT pos) {
    Dib d;
    if (!d.Create(img.width, img.height)) return;
    memcpy(d.bits, img.pixels.data(), img.pixels.size() * 4);
    DrawCursorImage(d.dc, LoadCursorW(nullptr, IDC_ARROW), pos, origin.x, origin.y);
    GdiFlush();
    for (size_t i = 0; i < img.pixels.size(); ++i) img.pixels[i] = d.bits[i] | 0xFF000000u;
}

// Makes pixels outside the polygon fully transparent. `shape` and `origin` share a coordinate space.
void ApplyShapeMask(Image& img, const std::vector<POINT>& shape, POINT origin) {
    if (shape.size() < 3) return;
    Dib mask;
    if (!mask.Create(img.width, img.height)) return;
    std::vector<POINT> pts(shape);
    for (auto& p : pts) { p.x -= origin.x; p.y -= origin.y; }
    HRGN rgn = CreatePolygonRgn(pts.data(), static_cast<int>(pts.size()), WINDING);
    if (!rgn) return;
    FillRgn(mask.dc, rgn, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    DeleteObject(rgn);
    GdiFlush();
    for (size_t i = 0; i < img.pixels.size(); ++i)
        if ((mask.bits[i] & 0x00FFFFFFu) == 0) img.pixels[i] = 0;
}

RECT WindowBounds(HWND h) {
    RECT r{};
    if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) GetWindowRect(h, &r);
    return r;
}

struct WinInfo {
    HWND hwnd;
    RECT rect;  // screen coordinates
};

// Visible top-level windows in z-order (topmost first). Called before the overlay exists, so a
// visible BeetleView window (when "hide before capture" is off) is included and can be picked.
std::vector<WinInfo> ListWindows() {
    std::vector<WinInfo> list;
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* v = reinterpret_cast<std::vector<WinInfo>*>(lp);
        if (!IsWindowVisible(h) || IsIconic(h)) return TRUE;
        // Skip click-through / fully transparent overlays (GPU, game, recording overlays...).
        LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
        if (ex & WS_EX_TRANSPARENT) return TRUE;
        if (ex & WS_EX_LAYERED) {
            BYTE alpha = 255;
            DWORD flags = 0;
            if (GetLayeredWindowAttributes(h, nullptr, &alpha, &flags) && (flags & LWA_ALPHA) && alpha == 0) return TRUE;
        }
        BOOL cloaked = FALSE;
        DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
        if (cloaked) return TRUE;
        RECT r = WindowBounds(h);
        if (Width(r) <= 1 || Height(r) <= 1) return TRUE;
        v->push_back({ h, r });
        return TRUE;
    }, reinterpret_cast<LPARAM>(&list));
    return list;
}

const WinInfo* TopWindowAt(const std::vector<WinInfo>& list, POINT screenPt) {
    for (const auto& w : list)
        if (PtInRect(&w.rect, screenPt)) return &w;
    return nullptr;
}

// Deepest visible child window under the point (falls back to the top-level window).
RECT ControlAt(const std::vector<WinInfo>& list, POINT screenPt) {
    const WinInfo* top = TopWindowAt(list, screenPt);
    if (!top) return {};
    HWND h = top->hwnd;
    for (int depth = 0; depth < 32; ++depth) {
        POINT cp = screenPt;
        ScreenToClient(h, &cp);
        HWND c = ChildWindowFromPointEx(h, cp, CWP_SKIPINVISIBLE | CWP_SKIPDISABLED | CWP_SKIPTRANSPARENT);
        if (!c || c == h) break;
        h = c;
    }
    if (h == top->hwnd) return top->rect;
    RECT r{};
    GetWindowRect(h, &r);
    return r;
}

// ---------------------------------------------------------------------------
// Interactive overlay
// ---------------------------------------------------------------------------
// Parts of an area being adjusted (edges combine to corners).
enum : int { HIT_NONE = 0, HIT_LEFT = 1, HIT_TOP = 2, HIT_RIGHT = 4, HIT_BOTTOM = 8, HIT_MOVE = 16, HIT_BUTTON = 32 };
constexpr int kMinArea = 4;

struct ToolButton {
    const wchar_t* text;
    Action action;
    bool cancel;
};
const ToolButton kButtons[] = {
    { L"이미지 캡처 · 편집 (Enter)", Action::Image, false },
    { L"동영상 녹화 (V)", Action::Video, false },
    { L"GIF 녹화 (G)", Action::Gif, false },
    { L"취소 (Esc)", Action::Image, true },
};
constexpr int kButtonCount = static_cast<int>(sizeof(kButtons) / sizeof(kButtons[0]));

struct Overlay {
    Mode mode = Mode::Region;
    Options opt;
    RECT vs{};                       // virtual screen (screen coords)
    Dib screen, dim, back;
    std::vector<WinInfo> wins;
    HWND hwnd = nullptr;
    HFONT font = nullptr;
    float dpi = 1.0f;

    POINT cur{};                     // cursor, overlay coords
    bool pressed = false;            // left button went down on the overlay (ignore stray button-ups)
    bool dragging = false;
    bool moved = false;
    bool redraw = false;             // this drag replaces an area that was being adjusted (kept in grabSel)
    POINT anchor{};
    RECT sel{};                      // overlay coords
    std::vector<POINT> path;         // freehand, overlay coords

    // Adjusting the picked region (opt.chooseAction); `sel` is the area.
    bool adjusting = false;
    int grab = HIT_NONE;             // part being dragged
    RECT grabSel{};                  // area when the drag started
    bool clicked = false;            // the last press was a plain click inside the area (first half of a double-click)
    RECT buttons[kButtonCount]{};    // overlay coords, set by LayoutButtons
    RECT toolbar{};
    int hotButton = -1, downButton = -1;
    Action action = Action::Image;

    bool done = false;
    bool ok = false;
    RECT result{};                   // overlay coords
    std::vector<POINT> resultShape;  // overlay coords

    POINT ToScreen(POINT p) const { return { p.x + vs.left, p.y + vs.top }; }
    RECT ToOverlay(RECT r) const { OffsetRect(&r, -vs.left, -vs.top); return r; }
    RECT Bounds() const { return { 0, 0, screen.w, screen.h }; }

    // Rectangle currently highlighted under the cursor (empty if none).
    RECT HoverRect() const {
        RECT r{};
        POINT sp = ToScreen(cur);
        switch (mode) {
        case Mode::WindowSelect:
            if (auto* w = TopWindowAt(wins, sp)) r = ToOverlay(w->rect);
            break;
        case Mode::Region:
            if (!dragging && GetKeyState(VK_CONTROL) >= 0)
                if (auto* w = TopWindowAt(wins, sp)) r = ToOverlay(w->rect);
            break;
        case Mode::Control:
            r = ToOverlay(ControlAt(wins, sp));
            break;
        case Mode::FixedRegion: {
            int w = std::min(opt.fixedW, screen.w), h = std::min(opt.fixedH, screen.h);
            int x = std::clamp(static_cast<int>(cur.x), 0, screen.w - w);
            int y = std::clamp(static_cast<int>(cur.y), 0, screen.h - h);
            r = { x, y, x + w, y + h };
            break;
        }
        default:
            break;
        }
        RECT b = Bounds();
        IntersectRect(&r, &r, &b);
        return r;
    }

    RECT ActiveRect() const {
        if (adjusting) return sel;
        if (mode == Mode::Region && dragging && moved) return sel;
        if (mode == Mode::Freehand) return {};
        return HoverRect();
    }

    void Finish(const RECT& r) {
        RECT b = Bounds(), c{};
        if (!IntersectRect(&c, &r, &b) || Width(c) < 1 || Height(c) < 1) return;
        result = c;
        ok = true;
        done = true;
    }
    void Cancel() { done = true; ok = false; }

    // A region was picked: take it, or let the user adjust it first.
    void Pick(const RECT& r) {
        if (!opt.chooseAction) return Finish(r);
        RECT b = Bounds(), c{};
        if (!IntersectRect(&c, &r, &b) || Width(c) < 1 || Height(c) < 1) return;
        sel = c;
        adjusting = true;
        grab = HIT_NONE;
        hotButton = downButton = -1;
        LayoutButtons();
    }

    bool Enabled(int i) const {
        const ToolButton& b = kButtons[i];
        if (b.cancel || b.action == Action::Image) return true;
        if (!opt.allowRecording || Width(sel) < 16 || Height(sel) < 16) return false;
        return b.action == Action::Gif || recorder::Mp4SizeOk(Width(sel), Height(sel));
    }

    void Press(int i) {
        if (!Enabled(i)) return;
        if (kButtons[i].cancel) return Cancel();
        action = kButtons[i].action;
        Finish(sel);
    }

    // Toolbar just below the area, or above it, or inside its bottom edge when neither fits.
    void LayoutButtons() {
        HGDIOBJ old = SelectObject(back.dc, font);
        const int pad = static_cast<int>(12 * dpi), gap = static_cast<int>(4 * dpi), h = static_cast<int>(32 * dpi);
        int widths[kButtonCount], total = gap;
        for (int i = 0; i < kButtonCount; ++i) {
            SIZE sz{};
            GetTextExtentPoint32W(back.dc, kButtons[i].text, static_cast<int>(wcslen(kButtons[i].text)), &sz);
            widths[i] = sz.cx + pad * 2;
            total += widths[i] + gap;
        }
        SelectObject(back.dc, old);
        RECT scr = sel;
        OffsetRect(&scr, vs.left, vs.top);
        MONITORINFO mi{ sizeof(mi) };
        GetMonitorInfoW(MonitorFromRect(&scr, MONITOR_DEFAULTTONEAREST), &mi);
        const RECT m = ToOverlay(mi.rcMonitor);
        const int barH = h + gap * 2, dist = static_cast<int>(10 * dpi);
        const int lo = static_cast<int>(m.left), hi = std::max(lo, static_cast<int>(m.right) - total);
        const int x = std::clamp(static_cast<int>(sel.right) - total, lo, hi);
        int y = sel.bottom + dist;
        if (y + barH > m.bottom) y = sel.top - dist - barH;
        if (y < m.top) y = std::min(sel.bottom, m.bottom) - dist - barH;
        toolbar = { x, y, x + total, y + barH };
        int bx = x + gap;
        for (int i = 0; i < kButtonCount; ++i) {
            buttons[i] = { bx, y + gap, bx + widths[i], y + gap + h };
            bx += widths[i] + gap;
        }
    }

    int ButtonAt(POINT p) const {
        for (int i = 0; i < kButtonCount; ++i)
            if (PtInRect(&buttons[i], p)) return i;
        return -1;
    }

    int HitTest(POINT p) const {
        if (PtInRect(&toolbar, p)) return HIT_BUTTON;
        const int tol = static_cast<int>(7 * dpi);
        // In a small area keep the middle free for moving.
        const int tx = std::min(tol, Width(sel) / 4), ty = std::min(tol, Height(sel) / 4);
        if (p.x < sel.left - tol || p.x >= sel.right + tol || p.y < sel.top - tol || p.y >= sel.bottom + tol) return HIT_NONE;
        int hit = 0;
        if (p.x < sel.left + tx) hit |= HIT_LEFT;
        else if (p.x >= sel.right - tx) hit |= HIT_RIGHT;
        if (p.y < sel.top + ty) hit |= HIT_TOP;
        else if (p.y >= sel.bottom - ty) hit |= HIT_BOTTOM;
        return hit ? hit : HIT_MOVE;
    }

    // Moves or resizes `from` by (dx, dy), kept inside the screen.
    void Adjust(const RECT& from, int what, int dx, int dy) {
        RECT r = from;
        const RECT b = Bounds();
        const auto clamp = [](LONG v, LONG lo, LONG hi) { return std::clamp(v, lo, std::max(lo, hi)); };
        if (what == HIT_MOVE) {
            dx = clamp(dx, b.left - r.left, b.right - r.right);
            dy = clamp(dy, b.top - r.top, b.bottom - r.bottom);
            OffsetRect(&r, dx, dy);
        } else {
            if (what & HIT_LEFT) r.left = std::max(b.left, std::min(r.left + dx, r.right - kMinArea));
            if (what & HIT_RIGHT) r.right = std::min(b.right, std::max(r.right + dx, r.left + kMinArea));
            if (what & HIT_TOP) r.top = std::max(b.top, std::min(r.top + dy, r.bottom - kMinArea));
            if (what & HIT_BOTTOM) r.bottom = std::min(b.bottom, std::max(r.bottom + dy, r.top + kMinArea));
        }
        sel = r;
        LayoutButtons();
    }
};

HCURSOR AdjustCursor(int hit) {
    LPCWSTR id = IDC_CROSS;
    switch (hit) {
    case HIT_LEFT: case HIT_RIGHT: id = IDC_SIZEWE; break;
    case HIT_TOP: case HIT_BOTTOM: id = IDC_SIZENS; break;
    case HIT_LEFT | HIT_TOP: case HIT_RIGHT | HIT_BOTTOM: id = IDC_SIZENWSE; break;
    case HIT_RIGHT | HIT_TOP: case HIT_LEFT | HIT_BOTTOM: id = IDC_SIZENESW; break;
    case HIT_MOVE: id = IDC_SIZEALL; break;
    case HIT_BUTTON: id = IDC_ARROW; break;
    default: break;
    }
    return LoadCursorW(nullptr, id);
}

const wchar_t* HintText(Mode m, bool recording) {
    if (recording) {
        switch (m) {
        case Mode::Region: return L"녹화 영역  ·  드래그: 영역 선택   ·   클릭: 창 영역 (Ctrl: 창 감지 끄기)   ·   Esc / 우클릭: 취소";
        case Mode::FixedRegion: return L"녹화 영역  ·  클릭: 고정 영역 선택   ·   Enter: 확인   ·   Esc / 우클릭: 취소";
        case Mode::WindowSelect: return L"녹화 영역  ·  클릭: 창 영역 선택   ·   Enter: 확인   ·   Esc / 우클릭: 취소";
        default: break;
        }
    }
    switch (m) {
    case Mode::Region: return L"드래그: 영역 선택   ·   클릭: 창 캡처 (Ctrl: 창 감지 끄기)   ·   방향키: 1px 이동   ·   Esc / 우클릭: 취소";
    case Mode::FixedRegion: return L"클릭: 고정 영역 캡처   ·   방향키: 1px 이동   ·   Enter: 확인   ·   Esc / 우클릭: 취소";
    case Mode::WindowSelect: return L"클릭: 창 캡처   ·   Enter: 확인   ·   Esc / 우클릭: 취소";
    case Mode::Control: return L"클릭: 창 컨트롤 캡처   ·   Enter: 확인   ·   Esc / 우클릭: 취소";
    case Mode::Freehand: return L"드래그: 자유형으로 그리기   ·   Esc / 우클릭: 취소";
    default: return L"";
    }
}

void DrawLabel(Overlay& o, HDC dc, int x, int y, const std::wstring& s, bool center = false) {
    SIZE sz{};
    GetTextExtentPoint32W(dc, s.c_str(), static_cast<int>(s.size()), &sz);
    int padX = static_cast<int>(8 * o.dpi), padY = static_cast<int>(4 * o.dpi);
    int w = sz.cx + padX * 2, h = sz.cy + padY * 2;
    if (center) x -= w / 2;
    x = std::clamp(x, 0, std::max(0, o.screen.w - w));
    y = std::clamp(y, 0, std::max(0, o.screen.h - h));
    RECT box{ x, y, x + w, y + h };
    HBRUSH bg = CreateSolidBrush(Gdi(theme::kPearl));
    FillRect(dc, &box, bg);
    DeleteObject(bg);
    SetTextColor(dc, Gdi(theme::kInk));
    TextOutW(dc, x + padX, y + padY, s.c_str(), static_cast<int>(s.size()));
}

void DrawFrame(HDC dc, const RECT& r, COLORREF color, int thickness) {
    HBRUSH b = CreateSolidBrush(color);
    for (int i = 0; i < thickness; ++i) {
        RECT f{ r.left - i, r.top - i, r.right + i, r.bottom + i };
        FrameRect(dc, &f, b);
    }
    DeleteObject(b);
}

void DrawMagnifier(Overlay& o, HDC dc) {
    const int cells = 21;  // odd so the cursor pixel is centred
    const int zoom = std::max(6, static_cast<int>(std::lround(6 * o.dpi)));
    const int mag = cells * zoom;
    const int gap = static_cast<int>(24 * o.dpi);
    const int infoH = static_cast<int>(64 * o.dpi);
    int x = o.cur.x + gap, y = o.cur.y + gap;
    if (x + mag > o.screen.w) x = o.cur.x - gap - mag;
    if (y + mag + infoH > o.screen.h) y = o.cur.y - gap - mag - infoH;

    // Background for cells outside the screen, then only the part of the source inside the DIB.
    RECT magRect{ x, y, x + mag, y + mag };
    HBRUSH outside = CreateSolidBrush(RGB(32, 32, 32));
    FillRect(dc, &magRect, outside);
    DeleteObject(outside);
    RECT src{ o.cur.x - cells / 2, o.cur.y - cells / 2, o.cur.x - cells / 2 + cells, o.cur.y - cells / 2 + cells };
    RECT bounds = o.Bounds(), vis{};
    if (IntersectRect(&vis, &src, &bounds)) {
        SetStretchBltMode(dc, COLORONCOLOR);
        StretchBlt(dc, x + (vis.left - src.left) * zoom, y + (vis.top - src.top) * zoom, Width(vis) * zoom,
            Height(vis) * zoom, o.screen.dc, vis.left, vis.top, Width(vis), Height(vis), SRCCOPY);
    }

    // Grid lines
    HPEN grid = CreatePen(PS_SOLID, 1, RGB(70, 70, 70));
    HGDIOBJ oldPen = SelectObject(dc, grid);
    for (int i = 1; i < cells; ++i) {
        MoveToEx(dc, x + i * zoom, y, nullptr); LineTo(dc, x + i * zoom, y + mag);
        MoveToEx(dc, x, y + i * zoom, nullptr); LineTo(dc, x + mag, y + i * zoom);
    }
    SelectObject(dc, oldPen);
    DeleteObject(grid);
    int c0 = (cells / 2) * zoom;
    DrawFrame(dc, { x + c0, y + c0, x + c0 + zoom + 1, y + c0 + zoom + 1 }, RGB(255, 80, 80), 1);
    DrawFrame(dc, { x, y, x + mag, y + mag }, kAccent, 2);

    // Info: position and colour under cursor
    RECT info{ x - 1, y + mag + 1, x + mag + 1, y + mag + infoH };
    HBRUSH bg = CreateSolidBrush(Gdi(theme::kPearl));
    FillRect(dc, &info, bg);
    DeleteObject(bg);
    POINT sp = o.ToScreen(o.cur);
    uint32_t px = 0;
    if (o.cur.x >= 0 && o.cur.y >= 0 && o.cur.x < o.screen.w && o.cur.y < o.screen.h)
        px = o.screen.bits[static_cast<size_t>(o.cur.y) * o.screen.w + o.cur.x];
    int r = (px >> 16) & 0xFF, g = (px >> 8) & 0xFF, b = px & 0xFF;
    wchar_t l1[64], l2[64], l3[16];
    swprintf_s(l1, L"X %ld   Y %ld", sp.x, sp.y);
    swprintf_s(l2, L"RGB %d,%d,%d", r, g, b);
    swprintf_s(l3, L"#%02X%02X%02X", r, g, b);
    SetTextColor(dc, Gdi(theme::kInk));
    int lh = infoH / 3;
    TextOutW(dc, x + static_cast<int>(6 * o.dpi), info.top + static_cast<int>(3 * o.dpi), l1, static_cast<int>(wcslen(l1)));
    TextOutW(dc, x + static_cast<int>(6 * o.dpi), info.top + lh, l2, static_cast<int>(wcslen(l2)));
    TextOutW(dc, x + static_cast<int>(6 * o.dpi), info.top + lh * 2, l3, static_cast<int>(wcslen(l3)));
    RECT sw{ info.right - lh, info.top + lh * 2 + 2, info.right - 6, info.bottom - 4 };
    HBRUSH cb = CreateSolidBrush(RGB(r, g, b));
    FillRect(dc, &sw, cb);
    DeleteObject(cb);
}

// Resize handles of the area and the toolbar.
void DrawAdjustUi(Overlay& o, HDC dc) {
    const RECT& a = o.sel;
    const int hs = std::max(3, static_cast<int>(4 * o.dpi));
    const LONG xs[] = { a.left, (a.left + a.right) / 2, a.right }, ys[] = { a.top, (a.top + a.bottom) / 2, a.bottom };
    HBRUSH red = CreateSolidBrush(kRed);
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            if (i == 1 && j == 1) continue;
            if ((i == 1 && Width(a) < hs * 8) || (j == 1 && Height(a) < hs * 8)) continue;
            RECT h{ xs[i] - hs, ys[j] - hs, xs[i] + hs + 1, ys[j] + hs + 1 };
            FillRect(dc, &h, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
            FrameRect(dc, &h, red);
        }
    DeleteObject(red);

    if (o.grab != HIT_NONE) return;  // out of the way while dragging
    HBRUSH bg = CreateSolidBrush(Gdi(theme::kPearl));
    FillRect(dc, &o.toolbar, bg);
    DeleteObject(bg);
    DrawFrame(dc, o.toolbar, Gdi(theme::kGold), 1);
    for (int i = 0; i < kButtonCount; ++i) {
        const bool on = o.Enabled(i);
        const COLORREF c = !on ? Gdi(theme::kPanel) : o.hotButton == i ? Gdi(kButtons[i].cancel ? theme::kError : theme::kFern) : Gdi(theme::kButton);
        HBRUSH b = CreateSolidBrush(c);
        FillRect(dc, &o.buttons[i], b);
        DeleteObject(b);
        SetTextColor(dc, Gdi(!on ? theme::kDisabled : o.hotButton == i ? theme::kPearl : theme::kInk));
        RECT r = o.buttons[i];
        DrawTextW(dc, kButtons[i].text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
}

void Render(Overlay& o) {
    HDC dc = o.back.dc;
    BitBlt(dc, 0, 0, o.back.w, o.back.h, o.dim.dc, 0, 0, SRCCOPY);
    HGDIOBJ oldFont = SelectObject(dc, o.font);
    SetBkMode(dc, TRANSPARENT);

    RECT a = o.ActiveRect();
    if (Width(a) > 0 && Height(a) > 0) {
        BitBlt(dc, a.left, a.top, Width(a), Height(a), o.screen.dc, a.left, a.top, SRCCOPY);
        DrawFrame(dc, a, o.adjusting ? kRed : kAccent, 2);
        std::wstring s = std::to_wstring(Width(a)) + L" × " + std::to_wstring(Height(a));
        int ly = a.top - static_cast<int>(30 * o.dpi);
        if (ly < 0) ly = a.top + static_cast<int>(6 * o.dpi);
        DrawLabel(o, dc, a.left, ly, s);
    }

    if (o.mode == Mode::Freehand && o.path.size() > 1) {
        HPEN pen = CreatePen(PS_SOLID, std::max(2, static_cast<int>(2 * o.dpi)), kAccent);
        HGDIOBJ oldPen = SelectObject(dc, pen);
        Polyline(dc, o.path.data(), static_cast<int>(o.path.size()));
        SelectObject(dc, oldPen);
        DeleteObject(pen);
    }

    // Hint on the monitor under the cursor
    MONITORINFO mi{ sizeof(mi) };
    if (GetMonitorInfoW(MonitorFromPoint(o.ToScreen(o.cur), MONITOR_DEFAULTTONEAREST), &mi)) {
        RECT m = o.ToOverlay(mi.rcMonitor);
        DrawLabel(o, dc, (m.left + m.right) / 2, m.top + static_cast<int>(16 * o.dpi), o.adjusting ? L"모서리·변: 크기 조절   ·   안쪽: 이동   ·   바깥 드래그 / 우클릭: 다시 선택   ·   방향키: 이동 (Ctrl: 크기, Shift: 10px)"
                        : o.opt.chooseAction ? L"드래그: 영역 선택   ·   클릭: 창 영역 (Ctrl: 창 감지 끄기)   ·   방향키: 1px 이동   ·   Esc / 우클릭: 취소"
                                             : HintText(o.mode, o.opt.forRecording), true);
    }

    if (o.adjusting) DrawAdjustUi(o, dc);
    if (!o.adjusting || (o.grab != HIT_NONE && o.grab != HIT_MOVE)) DrawMagnifier(o, dc);
    SelectObject(dc, oldFont);
}

void MoveCursorBy(Overlay& o, int dx, int dy) {
    POINT p{};
    GetCursorPos(&p);
    SetCursorPos(p.x + dx, p.y + dy);
    (void)o;
}

LRESULT CALLBACK OverlayProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* o = reinterpret_cast<Overlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    if (!o) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        Render(*o);
        BitBlt(dc, 0, 0, o->back.w, o->back.h, o->back.dc, 0, 0, SRCCOPY);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEMOVE: {
        o->cur = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        if (o->adjusting) {
            if (o->grab != HIT_NONE) {
                o->Adjust(o->grabSel, o->grab, o->cur.x - o->anchor.x, o->cur.y - o->anchor.y);
            } else {
                const int hot = o->ButtonAt(o->cur);
                if (hot == o->hotButton) return 0;  // nothing changed: no need to redraw
                o->hotButton = hot;
            }
        } else if (o->dragging) {
            if (o->mode == Mode::Region) {
                if (std::abs(o->cur.x - o->anchor.x) > 2 || std::abs(o->cur.y - o->anchor.y) > 2) o->moved = true;
                // Dragging from x=400 to x=700 selects exactly 300 px; reaching the last
                // pixel row/column of the screen includes it.
                LONG right = std::max(o->anchor.x, o->cur.x), bottom = std::max(o->anchor.y, o->cur.y);
                if (right >= o->screen.w - 1) right = o->screen.w;
                if (bottom >= o->screen.h - 1) bottom = o->screen.h;
                o->sel = { std::min(o->anchor.x, o->cur.x), std::min(o->anchor.y, o->cur.y), right, bottom };
            } else if (o->mode == Mode::Freehand) {
                o->path.push_back(o->cur);
                o->moved = true;
            }
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_SETCURSOR:
        if (o->adjusting && LOWORD(lParam) == HTCLIENT) {
            POINT p{};
            GetCursorPos(&p);
            ScreenToClient(hwnd, &p);
            SetCursor(AdjustCursor(o->grab != HIT_NONE ? o->grab : o->HitTest(p)));
            return TRUE;
        }
        break;
    case WM_CAPTURECHANGED:
        o->grab = HIT_NONE;
        if (o->adjusting) InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDBLCLK:
        // Not when the first click picked the window or ended a drag: the user is about to adjust the area.
        if (o->adjusting && o->clicked && o->HitTest({ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) }) == HIT_MOVE) {
            o->Press(0);
            return 0;
        }
        [[fallthrough]];
    case WM_LBUTTONDOWN:
        o->cur = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        o->clicked = false;
        if (o->adjusting) {
            const int hit = o->HitTest(o->cur);
            if (hit == HIT_BUTTON) {
                o->downButton = o->ButtonAt(o->cur);
                return 0;
            }
            o->downButton = -1;
            if (hit != HIT_NONE) {
                SetCapture(hwnd);
                o->grab = hit;
                o->anchor = o->cur;
                o->grabSel = o->sel;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            o->grabSel = o->sel;  // dragging outside draws a new area; a plain click keeps this one
        }
        o->pressed = true;
        if (o->mode == Mode::Region || o->mode == Mode::Freehand) {
            o->dragging = true;
            o->moved = false;
            o->redraw = o->adjusting;
            o->adjusting = false;
            o->anchor = o->cur;
            o->sel = { o->cur.x, o->cur.y, o->cur.x + 1, o->cur.y + 1 };
            o->path.assign(1, o->cur);
            SetCapture(hwnd);
        }
        return 0;
    case WM_LBUTTONUP: {
        if (o->adjusting) {
            o->cur = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            const int b = o->ButtonAt(o->cur);
            o->clicked = o->grab == HIT_MOVE && EqualRect(&o->sel, &o->grabSel);
            const bool press = o->grab == HIT_NONE && b >= 0 && b == o->downButton;
            o->downButton = -1;
            o->hotButton = b;
            if (o->grab != HIT_NONE) ReleaseCapture();  // WM_CAPTURECHANGED ends the drag
            if (press) o->Press(b);
            return 0;
        }
        // A button held down in another app while the overlay appeared must not pick anything.
        if (!o->pressed) return 0;
        o->pressed = false;
        o->cur = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        bool wasDragging = o->dragging;
        o->dragging = false;
        ReleaseCapture();
        switch (o->mode) {
        case Mode::Region:
            if (wasDragging && o->moved && Width(o->sel) >= 2 && Height(o->sel) >= 2) {
                o->Pick(o->sel);
            } else if (o->redraw) {
                o->Pick(o->grabSel);
            } else {
                RECT h = o->HoverRect();  // simple click: the window under the cursor
                if (Width(h) > 0) o->Pick(h);
            }
            o->redraw = false;
            break;
        case Mode::Freehand:
            if (wasDragging) o->path.push_back(o->cur);  // include the release point
            if (wasDragging && o->path.size() >= 3) {
                RECT bb{ LONG_MAX, LONG_MAX, LONG_MIN, LONG_MIN };
                for (auto& p : o->path) {
                    bb.left = std::min(bb.left, p.x); bb.top = std::min(bb.top, p.y);
                    bb.right = std::max(bb.right, p.x + 1); bb.bottom = std::max(bb.bottom, p.y + 1);
                }
                if (Width(bb) >= 2 && Height(bb) >= 2) {
                    o->resultShape = o->path;
                    o->Finish(bb);
                }
            }
            o->path.clear();
            break;
        default: {
            RECT h = o->HoverRect();
            if (Width(h) > 0) o->Finish(h);
            break;
        }
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_RBUTTONUP:
        if (o->adjusting) {
            if (o->grab != HIT_NONE) {  // undo the drag
                o->sel = o->grabSel;
                o->LayoutButtons();
                ReleaseCapture();
            } else {
                o->adjusting = false;  // pick again
            }
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (o->dragging) {
            o->dragging = false;
            o->redraw = false;
            o->pressed = false;  // the pending left-button release must not capture anything
            o->path.clear();
            ReleaseCapture();
            InvalidateRect(hwnd, nullptr, FALSE);
        } else {
            o->Cancel();
        }
        return 0;
    case WM_KEYDOWN: {
        int step = (GetKeyState(VK_SHIFT) < 0) ? 10 : 1;
        if (o->adjusting) {
            if (o->grab != HIT_NONE && wParam != VK_ESCAPE) return 0;
            const bool held = (lParam & (1 << 30)) != 0;  // e.g. the Enter that picked the area
            if (held && (wParam == VK_RETURN || wParam == 'V' || wParam == 'G')) return 0;
            const int what = GetKeyState(VK_CONTROL) < 0 ? (HIT_RIGHT | HIT_BOTTOM) : static_cast<int>(HIT_MOVE);
            switch (wParam) {
            case VK_ESCAPE: o->Cancel(); break;
            case VK_LEFT: o->Adjust(o->sel, what, -step, 0); break;
            case VK_RIGHT: o->Adjust(o->sel, what, step, 0); break;
            case VK_UP: o->Adjust(o->sel, what, 0, -step); break;
            case VK_DOWN: o->Adjust(o->sel, what, 0, step); break;
            case VK_RETURN: o->Press(0); break;
            case 'V': o->Press(1); break;
            case 'G': o->Press(2); break;
            default: return 0;
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        switch (wParam) {
        case VK_ESCAPE: o->Cancel(); break;
        case VK_LEFT: MoveCursorBy(*o, -step, 0); break;
        case VK_RIGHT: MoveCursorBy(*o, step, 0); break;
        case VK_UP: MoveCursorBy(*o, 0, -step); break;
        case VK_DOWN: MoveCursorBy(*o, 0, step); break;
        case VK_RETURN: {
            RECT a = o->ActiveRect();
            if (Width(a) > 0 && !o->dragging) o->mode == Mode::Region ? o->Pick(a) : o->Finish(a);
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case VK_CONTROL: InvalidateRect(hwnd, nullptr, FALSE); break;
        default: break;
        }
        return 0;
    }
    case WM_KEYUP:
        if (wParam == VK_CONTROL) InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_TIMER:
        // Fallback when the overlay could not take keyboard focus: Esc still cancels.
        if (GetForegroundWindow() != hwnd && (GetAsyncKeyState(VK_ESCAPE) & 0x8000)) o->Cancel();
        return 0;
    case WM_CLOSE:
        o->Cancel();
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// `out` may be null: only select the area (result in last.rect).
bool RunOverlay(Mode mode, const Options& opt, Image* out, LastCapture& last, Choice* choice = nullptr) {
    static bool registered = false;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc{ sizeof(wc) };
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = OverlayProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
        wc.lpszClassName = kOverlayClass;
        registered = RegisterClassExW(&wc) != 0;
    }

    Overlay o;
    o.mode = mode;
    o.opt = opt;
    o.opt.chooseAction = opt.chooseAction && mode == Mode::Region && out && choice;
    o.vs = VirtualScreen();
    o.wins = ListWindows();
    // Frozen snapshot without the cursor; with "include cursor" an arrow is drawn into the result
    // at the position where the selection ends.
    if (!Grab(o.screen, o.vs, false)) return false;
    if (!o.dim.Create(o.screen.w, o.screen.h) || !o.back.Create(o.screen.w, o.screen.h)) return false;
    const size_t n = static_cast<size_t>(o.screen.w) * o.screen.h;
    for (size_t i = 0; i < n; ++i) o.dim.bits[i] = ((o.screen.bits[i] >> 1) & 0x007F7F7Fu) | 0xFF000000u;  // 50% darker

    o.dpi = GetDpiForSystem() / 96.0f;
    o.font = CreateFontW(-static_cast<int>(14 * o.dpi), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Malgun Gothic");

    POINT cp{};
    GetCursorPos(&cp);
    o.cur = { cp.x - o.vs.left, cp.y - o.vs.top };

    o.hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kOverlayClass, L"BeetleView Capture", WS_POPUP,
        o.vs.left, o.vs.top, o.screen.w, o.screen.h, nullptr, nullptr, inst, &o);
    if (!o.hwnd) {
        DeleteObject(o.font);
        return false;
    }
    ImmAssociateContext(o.hwnd, nullptr);  // letter shortcuts must work in Hangul mode too
    BOOL noAnim = TRUE;
    DwmSetWindowAttribute(o.hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &noAnim, sizeof(noAnim));
    ShowWindow(o.hwnd, SW_SHOW);
    if (!SetForegroundWindow(o.hwnd)) {
        // Foreground rights can lapse during the capture delay; borrow the foreground thread's input.
        DWORD fgThread = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
        DWORD me = GetCurrentThreadId();
        if (fgThread && fgThread != me && AttachThreadInput(me, fgThread, TRUE)) {
            BringWindowToTop(o.hwnd);
            SetForegroundWindow(o.hwnd);
            AttachThreadInput(me, fgThread, FALSE);
        }
    }
    SetFocus(o.hwnd);
    SetTimer(o.hwnd, 1, 50, nullptr);

    MSG m{};
    bool quit = false;
    while (!o.done) {
        BOOL r = GetMessageW(&m, nullptr, 0, 0);
        if (r <= 0) { quit = true; break; }
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    const bool keep = o.ok && o.opt.chooseAction && opt.editInPlace && o.action == Action::Image && !quit;
    if (keep) {  // a still picture from now on
        KillTimer(o.hwnd, 1);
        SetWindowLongPtrW(o.hwnd, GWLP_USERDATA, 0);
    } else {
        DestroyWindow(o.hwnd);
    }
    DeleteObject(o.font);
    if (quit) PostQuitMessage(static_cast<int>(m.wParam));
    if (!o.ok) return false;

    if (choice) {
        choice->action = o.action;
        choice->area = o.result;
        OffsetRect(&choice->area, o.vs.left, o.vs.top);
        if (o.action != Action::Image) return true;
    }
    if (out) {
        if (!CopyOut(o.screen, o.result, *out)) {
            if (keep) DestroyWindow(o.hwnd);
            return false;
        }
        if (keep) {
            CopyOut(o.dim, o.Bounds(), choice->backdrop);
            choice->overlay = o.hwnd;
        }
        if (opt.includeCursor) {
            // With the toolbar the mouse ends on a button: use where it was when the capture was started.
            POINT pos = cp;
            if (!o.opt.chooseAction) GetCursorPos(&pos);
            DrawArrowCursor(*out, o.ToScreen({ o.result.left, o.result.top }), pos);
        }
    }
    last.valid = true;
    last.mode = mode;
    last.rect = o.result;
    OffsetRect(&last.rect, o.vs.left, o.vs.top);
    last.shape.clear();
    if (!o.resultShape.empty() && out) {
        ApplyShapeMask(*out, o.resultShape, { o.result.left, o.result.top });
        for (auto p : o.resultShape) last.shape.push_back(o.ToScreen(p));
    }
    return true;
}

// Grabs `r` clipped to the virtual screen; `clipped` receives the area actually captured.
bool GrabRect(RECT r, bool cursor, Image& out, RECT* clipped = nullptr) {
    RECT vs = VirtualScreen();
    if (!IntersectRect(&r, &r, &vs)) return false;
    Dib d;
    if (!Grab(d, r, cursor)) return false;
    if (clipped) *clipped = r;
    return CopyOut(d, { 0, 0, d.w, d.h }, out);
}

}  // namespace

bool Run(Mode mode, const Options& opt, Image& out, LastCapture& last, Choice* choice) {
    switch (mode) {
    case Mode::FullScreen: {
        RECT vs = VirtualScreen();
        if (!GrabRect(vs, opt.includeCursor, out)) return false;
        last = LastCapture{ true, mode, vs, {} };
        return true;
    }
    case Mode::ActiveWindow: {
        HWND fg = (opt.activeWindow && IsWindow(opt.activeWindow)) ? opt.activeWindow : GetForegroundWindow();
        if (!fg) return false;
        fg = GetAncestor(fg, GA_ROOT);
        RECT r = WindowBounds(fg);
        if (!GrabRect(r, opt.includeCursor, out)) return false;
        last = LastCapture{ true, mode, r, {} };
        return true;
    }
    default:
        return RunOverlay(mode, opt, &out, last, choice);
    }
}

bool SelectArea(Mode mode, const Options& opt, RECT& screenRect) {
    switch (mode) {
    case Mode::FullScreen: {
        POINT pt{};
        GetCursorPos(&pt);
        MONITORINFO mi{ sizeof(mi) };
        if (!GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY), &mi)) return false;
        screenRect = mi.rcMonitor;
        return true;
    }
    case Mode::ActiveWindow: {
        HWND fg = (opt.activeWindow && IsWindow(opt.activeWindow)) ? opt.activeWindow : GetForegroundWindow();
        if (!fg) return false;
        RECT r = WindowBounds(GetAncestor(fg, GA_ROOT)), vs = VirtualScreen();
        if (!IntersectRect(&screenRect, &r, &vs)) return false;
        return true;
    }
    default: {
        LastCapture tmp;
        if (!RunOverlay(mode, opt, nullptr, tmp)) return false;
        screenRect = tmp.rect;
        return true;
    }
    }
}

bool Repeat(const LastCapture& last, const Options& opt, Image& out) {
    if (!last.valid) return false;
    if (last.mode == Mode::FullScreen || last.mode == Mode::ActiveWindow) {
        LastCapture tmp;
        return Run(last.mode, opt, out, tmp);
    }
    RECT got{};
    if (!GrabRect(last.rect, opt.includeCursor, out, &got)) return false;
    // The rect may have been clipped (monitor layout changed): mask relative to what was grabbed.
    if (!last.shape.empty()) ApplyShapeMask(out, last.shape, { got.left, got.top });
    return true;
}

}  // namespace capture
