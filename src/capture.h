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

// What to do with an area picked in Region mode (Options::chooseAction).
enum class Action { Image, Video, Gif };

struct Options {
    bool includeCursor = false;
    int fixedW = 640;
    int fixedH = 480;
    HWND activeWindow = nullptr;  // ActiveWindow mode: window to capture (null = current foreground)
    bool chooseAction = false;    // Region mode: adjust the area first, then pick image / video / GIF
    bool allowRecording = true;   // enables the video / GIF choices
    bool editInPlace = false;     // chooseAction + image: the caller edits it on the screen (see Choice)
    bool forRecording = false;    // overlay hint text talks about recording instead of capturing
};

// 32-bit premultiplied BGRA, top-down rows.
struct Image {
    int width = 0;
    int height = 0;
    std::vector<uint32_t> pixels;
};

struct Choice {
    Action action = Action::Image;
    RECT area{};                  // screen coordinates
    // Only for an image with Options::editInPlace:
    Image backdrop;               // the darkened screen around the area (whole virtual screen)
    HWND overlay = nullptr;       // still covers the screen, so it doesn't flash: destroy it once covered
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
// With opt.chooseAction the user may pick a recording instead: then `choice` says which one and where,
// and `out` / `last` are left alone.
bool Run(Mode mode, const Options& opt, Image& out, LastCapture& last, Choice* choice = nullptr);

// Lets the user pick an area without capturing it (used to choose what to record).
// FullScreen = the monitor under the cursor, ActiveWindow = opt.activeWindow / foreground window,
// Region / WindowSelect / FixedRegion = interactive overlay. Returns false when cancelled.
bool SelectArea(Mode mode, const Options& opt, RECT& screenRect);

// Redoes the previous capture (same area / mode) without interaction.
bool Repeat(const LastCapture& last, const Options& opt, Image& out);

}  // namespace capture
