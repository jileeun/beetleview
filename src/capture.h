// BeetleView screen capture: screen grabbing and the interactive selection overlay.
#pragma once

#include <windows.h>
#include <cstdint>
#include <vector>

namespace capture {

enum class Mode {
    FullScreen,    // all monitors
    ActiveWindow,  // foreground window
    WindowSelect,  // click a top-level window
    Region,        // drag a rectangle (click = window under cursor)
    FixedRegion,   // fixed-size rectangle follows the cursor
    Control,       // click a window control (child window)
    Freehand,      // draw an arbitrary shape
};

struct Options {
    bool includeCursor = false;
    int fixedW = 640;
    int fixedH = 480;
    HWND activeWindow = nullptr;  // ActiveWindow mode: window to capture (null = current foreground)
    bool forRecording = false;    // overlay hint text talks about recording instead of capturing
};

// 32-bit premultiplied BGRA, top-down rows.
struct Image {
    int width = 0;
    int height = 0;
    std::vector<uint32_t> pixels;
};

// What was captured, so "repeat last capture" can redo it without user interaction.
struct LastCapture {
    bool valid = false;
    Mode mode = Mode::FullScreen;
    RECT rect{};                 // screen coordinates
    std::vector<POINT> shape;    // freehand outline (screen coordinates)
};

// Runs a capture. Interactive modes show a full-screen overlay and run a modal loop.
// Returns false when cancelled or on failure.
bool Run(Mode mode, const Options& opt, Image& out, LastCapture& last);

// Lets the user pick an area without capturing it (used to choose what to record).
// FullScreen = the monitor under the cursor, ActiveWindow = opt.activeWindow / foreground window,
// Region / WindowSelect / FixedRegion = interactive overlay. Returns false when cancelled.
bool SelectArea(Mode mode, const Options& opt, RECT& screenRect);

// Redoes the previous capture (same area / mode) without interaction.
bool Repeat(const LastCapture& last, const Options& opt, Image& out);

}  // namespace capture
