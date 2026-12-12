// BeetleView screen recorder: records a screen area to MP4 (H.264) or animated GIF.
// Shows a 3-2-1 countdown, a border around the area and a small control bar
// (time, file size, sound switches, timer, pause, stop). The bar and border are excluded from the recording.
#pragma once

#include <windows.h>
#include <string>

namespace recorder {

enum class Format { Mp4, Gif };

struct Options {
    Format format = Format::Mp4;
    int fps = 30;
    bool cursor = true;       // draw the mouse cursor
    bool clicks = true;       // ring around the cursor while a mouse button is down
    bool countdown = true;    // 3-2-1 before recording starts
    bool systemSound = true;  // MP4 only: record what the PC plays ...
    bool microphone = false;  // ... and the microphone
    int stopAfter = 0;        // seconds of recording after which it ends by itself (0 = only by hand)
};

struct Result {
    HRESULT hr = E_FAIL;      // S_OK, S_FALSE (an error stopped it early; what was recorded is saved),
                              // E_ABORT (cancelled / nothing recorded) or an error
    std::wstring path;
    double seconds = 0;       // recorded length (pauses excluded)
    Options opt;              // as chosen in the control bar before the recording started
    bool noSound = false;     // sound was wanted, but the PC can't encode it
    bool systemFailed = false, microphoneFailed = false;  // switched on, but the device never worked
};

// Upper estimate of an MP4's size in bytes per second (a still screen takes far less).
double Mp4BytesPerSecond(int w, int h, int fps);
std::wstring FormatBytes(double bytes);

// Starts a recording session of `area` (screen coordinates) into `path`.
// When the session ends for any reason (stop button, F9, error), `doneMsg` is posted to `notify`;
// the receiver must then call Finish(). Returns false if the session could not be started.
bool Begin(const RECT& area, const Options& opt, const std::wstring& path, HWND notify, UINT doneMsg);

bool Active();          // a session exists (countdown, recording or finishing)
void TogglePause();
void Stop();            // ends the session asynchronously (cancels during the countdown)

// Waits for the encoder to finish, closes the recording UI and returns the outcome.
// Returns false if there was no session.
bool Finish(Result& out);

// Largest frame the MP4 (H.264 level 5.1) encoder is expected to accept: up to 4096 px on a side
// and 4096 x 2304 pixels in total, so portrait 4K / 1440p monitors fit too.
constexpr int kMaxMp4Side = 4096;
constexpr long long kMaxMp4Pixels = 4096LL * 2304;
inline bool Mp4SizeOk(int w, int h) {
    w &= ~1;  // the recorder crops to even sizes
    h &= ~1;
    return w <= kMaxMp4Side && h <= kMaxMp4Side && static_cast<long long>(w) * h <= kMaxMp4Pixels;
}

// GIF frame delays are whole 1/100 s (minimum 2), so GIF recording is capped at 50 fps.
constexpr int kMaxGifFps = 50;

}  // namespace recorder
