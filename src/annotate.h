// Annotations on top of an image: shapes, arrows, pen, highlighter, text, numbers and mosaic.
// Holds the items with undo / redo and draws them; the editing UI lives in main.cpp.
// All coordinates and sizes are image pixels.
#pragma once

#include <windows.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace annotate {

enum class Tool { Select, Rect, Ellipse, Arrow, Line, Pen, Marker, Text, Number, Mosaic, Crop };  // Crop never becomes an item
constexpr int kToolCount = 11;

struct Item {
    Tool type = Tool::Rect;
    std::vector<D2D1_POINT_2F> pts;  // Pen / Marker: the stroke. Text / Number: position. Others: two corners / ends.
    uint32_t color = 0xE53935;       // 0xRRGGBB
    float size = 4;                  // stroke width; font size for Text, diameter for Number, block size for Mosaic
    std::wstring text;
    int number = 0;
};

class Doc {
public:
    const std::vector<Item>& Items() const { return cur_.items; }
    bool Empty() const { return cur_.items.empty(); }
    // A change made only to look at the image differently (turning it) is worth saving, but not worth asking about.
    void SetViewOnly() { cur_.viewOnly = true; }
    bool ViewOnly() const { return cur_.viewOnly; }
    bool Dirty() const { return cur_.rev != savedRev_ && !cur_.viewOnly; }
    void MarkSaved();
    unsigned Rev() const { return cur_.rev; }  // identifies the content; 0 = untouched
    void Clear();

    // Records the state before a change. Call once, then change the returned items (a drag = one step).
    std::vector<Item>& Change();
    // The items without a new undo step, to continue the change that was recorded last.
    std::vector<Item>& Continue();
    void CancelChange();  // takes back the last Change() for good
    // Cropping is part of the history too: the image after it (null = the original) and where its corner lies
    // in the original. Call after Change(), with the items already moved.
    void SetImage(IWICBitmap* image, POINT origin) { cur_.image = image; cur_.origin = origin; }
    IWICBitmap* Image() const { return cur_.image.Get(); }
    POINT Origin() const { return cur_.origin; }
    // Identifies the last crop in effect; 0 = none. Call MarkCropped() after Change().
    void MarkCropped() { cur_.cropRev = cur_.rev; }
    unsigned CropRev() const { return cur_.cropRev; }
    // Highest number marker that became part of the image, so that counting goes on after it.
    void SetLastNumber(int n) { cur_.lastNumber = n; }
    int LastNumber() const { return cur_.lastNumber; }
    bool CanUndo() const { return !undo_.empty(); }
    bool CanRedo() const { return !redo_.empty(); }
    void Undo();
    void Redo();

private:
    struct State {
        std::vector<Item> items;
        Microsoft::WRL::ComPtr<IWICBitmap> image;
        POINT origin{};
        bool viewOnly = false;
        int lastNumber = 0;
        unsigned cropRev = 0;
        unsigned rev = 0;  // identifies the content, so undoing back to the saved state is not "dirty"
    };
    State cur_;
    std::vector<State> undo_, redo_;
    unsigned nextRev_ = 1, savedRev_ = 0;
};

// Averaged blocks of the image below the annotations, for Mosaic. The blocks lie on a fixed grid from the
// image's corner, so moving or overlapping mosaics never reveals more than one set of averages per block size.
class Pixels {
public:
    struct Blocks {
        int size = 0, w = 0, h = 0;    // block size in image pixels, number of blocks
        std::vector<uint32_t> px;      // premultiplied BGRA
    };
    void SetImage(IWICBitmap* image);  // 32bpp PBGRA; keeps a reference until replaced (null = none)
    const Blocks* Get(int size);       // null if the image can't be read
    UINT Width() const { return w_; }
    UINT Height() const { return h_; }

private:
    Microsoft::WRL::ComPtr<IWICBitmap> image_;
    UINT w_ = 0, h_ = 0;
    std::map<int, Blocks> cache_;      // by block size
};

struct Gfx {
    ID2D1Factory* d2d;
    IDWriteFactory* dwrite;
    Pixels* pixels;
};

void Draw(const Gfx& gfx, ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, const Item& item);
D2D1_RECT_F Bounds(const Gfx& gfx, const Item& item);
D2D1_SIZE_F TextSize(const Gfx& gfx, const std::wstring& text, float size);

// Index of the topmost item at `p` (within `tol`), or -1. Outlines win over the inside of a shape.
int HitTest(const Gfx& gfx, const std::vector<Item>& items, D2D1_POINT_2F p, float tol);

// Grips for resizing: corners of a rectangle / ellipse / mosaic, ends of a line / arrow.
std::vector<D2D1_POINT_2F> Grips(const Item& item);
void MoveGrip(Item& item, int grip, D2D1_POINT_2F to);
void Offset(Item& item, float dx, float dy);

int NextNumber(const std::vector<Item>& items);

}  // namespace annotate
