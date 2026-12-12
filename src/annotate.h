// Annotations on top of an image: shapes, arrows, pen, highlighter, text and numbers.
// Holds the items with undo / redo and draws them; the editing UI lives in main.cpp.
// All coordinates and sizes are image pixels.
#pragma once

#include <windows.h>
#include <d2d1_1.h>
#include <dwrite.h>

#include <cstdint>
#include <string>
#include <vector>

namespace annotate {

enum class Tool { Select, Rect, Ellipse, Arrow, Line, Pen, Marker, Text, Number };
constexpr int kToolCount = 9;

struct Item {
    Tool type = Tool::Rect;
    std::vector<D2D1_POINT_2F> pts;  // Pen / Marker: the stroke. Text / Number: position. Others: two corners / ends.
    uint32_t color = 0xE53935;       // 0xRRGGBB
    float size = 4;                  // stroke width; font size for Text, diameter for Number
    std::wstring text;
    int number = 0;
};

class Doc {
public:
    const std::vector<Item>& Items() const { return cur_.items; }
    bool Empty() const { return cur_.items.empty(); }
    bool Dirty() const { return cur_.rev != savedRev_; }
    void MarkSaved() { savedRev_ = cur_.rev; }
    unsigned Rev() const { return cur_.rev; }  // identifies the content; 0 = untouched
    void Clear();

    // Records the state before a change. Call once, then change the returned items (a drag = one step).
    std::vector<Item>& Change();
    // The items without a new undo step, to continue the change that was recorded last.
    std::vector<Item>& Continue();
    void CancelChange();  // takes back the last Change() for good
    bool CanUndo() const { return !undo_.empty(); }
    bool CanRedo() const { return !redo_.empty(); }
    void Undo();
    void Redo();

private:
    struct State {
        std::vector<Item> items;
        unsigned rev = 0;  // identifies the content, so undoing back to the saved state is not "dirty"
    };
    State cur_;
    std::vector<State> undo_, redo_;
    unsigned nextRev_ = 1, savedRev_ = 0;
};

struct Gfx {
    ID2D1Factory* d2d;
    IDWriteFactory* dwrite;
};

void Draw(const Gfx& gfx, ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, const Item& item);
D2D1_RECT_F Bounds(const Gfx& gfx, const Item& item);
D2D1_SIZE_F TextSize(const Gfx& gfx, const std::wstring& text, float size);

// Index of the topmost item at `p` (within `tol`), or -1. Outlines win over the inside of a shape.
int HitTest(const Gfx& gfx, const std::vector<Item>& items, D2D1_POINT_2F p, float tol);

// Grips for resizing: corners of a rectangle / ellipse, ends of a line / arrow.
std::vector<D2D1_POINT_2F> Grips(const Item& item);
void MoveGrip(Item& item, int grip, D2D1_POINT_2F to);
void Offset(Item& item, float dx, float dy);

int NextNumber(const std::vector<Item>& items);

}  // namespace annotate
