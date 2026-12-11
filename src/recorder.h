// BeetleView screen recorder: records a screen area to MP4 (H.264) or animated GIF.
// Shows a 3-2-1 countdown, a border around the area and a small control bar
// (timer, pause, stop). The bar and border are excluded from the recording.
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
};

struct Result {
    HRESULT hr = E_FAIL;      // S_OK, E_ABORT (cancelled during countdown) or an error
    std::wstring path;
    double seconds = 0;       // recorded length (pauses excluded)
};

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

// Largest size the MP4 encoder is expected to accept.
constexpr int kMaxMp4Width = 4096;
constexpr int kMaxMp4Height = 2304;

}  // namespace recorder
