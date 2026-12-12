// BeetleView screen recorder.
// A worker thread grabs the area with GDI at the chosen frame rate and feeds either a
// Media Foundation sink writer (H.264 MP4) or a WIC GIF encoder. The UI thread owns the
// countdown, the border around the area and the control bar.

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN

#include "recorder.h"
#include "theme.h"

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <shellscalingapi.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <thread>
#include <vector>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shcore.lib")

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

extern "C" __declspec(dllimport) unsigned int __stdcall timeBeginPeriod(unsigned int);
extern "C" __declspec(dllimport) unsigned int __stdcall timeEndPeriod(unsigned int);

namespace recorder {
namespace {

using Microsoft::WRL::ComPtr;

#define RHR(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) return hr_; } while (0)

const wchar_t* kBarClass = L"BeetleViewRecBar";
const wchar_t* kBorderClass = L"BeetleViewRecBorder";
const wchar_t* kCountClass = L"BeetleViewRecCountdown";
constexpr int HK_STOP = 1, HK_PAUSE = 2;
constexpr UINT_PTR TIMER_TICK = 1, TIMER_COUNT = 2;
constexpr COLORREF kKey = RGB(255, 0, 255);  // transparent colour of the border window

int Width(const RECT& r) { return r.right - r.left; }
int Height(const RECT& r) { return r.bottom - r.top; }

// ---------------------------------------------------------------------------
// Frame grabber: 32bpp top-down DIB, screen -> DIB with cursor and click ring.
// ---------------------------------------------------------------------------
struct Grabber {
    HDC screen = nullptr, mem = nullptr;
    HBITMAP bmp = nullptr;
    HGDIOBJ old = nullptr;
    uint32_t* bits = nullptr;
    int w = 0, h = 0;
    HPEN penLeft = nullptr, penRight = nullptr;
    int ring = 16;

    bool Create(int width, int height, float dpi) {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = width;
        bi.bmiHeader.biHeight = -height;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        screen = GetDC(nullptr);
        mem = CreateCompatibleDC(screen);
        void* p = nullptr;
        bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &p, nullptr, 0);
        if (!mem || !bmp) return false;
        old = SelectObject(mem, bmp);
        bits = static_cast<uint32_t*>(p);
        w = width;
        h = height;
        int pw = std::max(2, static_cast<int>(3 * dpi));
        ring = static_cast<int>(16 * dpi);
        penLeft = CreatePen(PS_SOLID, pw, RGB(255, 200, 0));
        penRight = CreatePen(PS_SOLID, pw, RGB(80, 170, 255));
        return true;
    }
    ~Grabber() {
        if (mem && old) SelectObject(mem, old);
        if (bmp) DeleteObject(bmp);
        if (mem) DeleteDC(mem);
        if (screen) ReleaseDC(nullptr, screen);
        if (penLeft) DeleteObject(penLeft);
        if (penRight) DeleteObject(penRight);
    }

    void Grab(const RECT& area, bool cursor, bool clicks) {
        // No CAPTUREBLT: with it the mouse cursor flickers on every grab. Layered windows are
        // still included under DWM composition.
        BitBlt(mem, 0, 0, w, h, screen, area.left, area.top, SRCCOPY);
        CURSORINFO ci{ sizeof(ci) };
        if ((cursor || clicks) && GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING)) {
            const int x = ci.ptScreenPos.x - area.left, y = ci.ptScreenPos.y - area.top;
            if (clicks) {
                // Physical buttons; with swapped buttons the logical primary is the right one.
                const bool swapped = GetSystemMetrics(SM_SWAPBUTTON) != 0;
                bool left = (GetAsyncKeyState(swapped ? VK_RBUTTON : VK_LBUTTON) & 0x8000) != 0;
                bool right = (GetAsyncKeyState(swapped ? VK_LBUTTON : VK_RBUTTON) & 0x8000) != 0;
                if (left || right) {
                    HGDIOBJ op = SelectObject(mem, left ? penLeft : penRight);
                    HGDIOBJ ob = SelectObject(mem, GetStockObject(NULL_BRUSH));
                    Ellipse(mem, x - ring, y - ring, x + ring, y + ring);
                    SelectObject(mem, ob);
                    SelectObject(mem, op);
                }
            }
            ICONINFO ii{};
            if (cursor && GetIconInfo(ci.hCursor, &ii)) {
                DrawIconEx(mem, x - static_cast<int>(ii.xHotspot), y - static_cast<int>(ii.yHotspot), ci.hCursor, 0, 0, 0,
                    nullptr, DI_NORMAL);
                if (ii.hbmMask) DeleteObject(ii.hbmMask);
                if (ii.hbmColor) DeleteObject(ii.hbmColor);
            }
        }
        GdiFlush();
    }
};

// ---------------------------------------------------------------------------
// MP4 (H.264) via the Media Foundation sink writer. Input RGB32 top-down.
// ---------------------------------------------------------------------------
struct Mp4Writer {
    ComPtr<IMFSinkWriter> w;
    DWORD stream = 0;
    UINT W = 0, H = 0;
    LONGLONG frameDur = 0, last = -1;

    HRESULT Open(const std::wstring& path, UINT width, UINT height, UINT fps, bool hardware) {
        W = width;
        H = height;
        frameDur = 10000000LL / fps;
        ComPtr<IMFAttributes> attr;
        RHR(MFCreateAttributes(&attr, 1));
        attr->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, hardware ? TRUE : FALSE);
        RHR(MFCreateSinkWriterFromURL(path.c_str(), nullptr, attr.Get(), &w));

        // ~0.12 bits per pixel per frame: crisp text without huge files.
        double bps = static_cast<double>(W) * H * fps * 0.12;
        UINT32 bitrate = static_cast<UINT32>(std::clamp(bps, 1.0e6, 40.0e6));
        ComPtr<IMFMediaType> out, in;
        RHR(MFCreateMediaType(&out));
        out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        out->SetUINT32(MF_MT_AVG_BITRATE, bitrate);
        out->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(out.Get(), MF_MT_FRAME_SIZE, W, H);
        MFSetAttributeRatio(out.Get(), MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(out.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        RHR(w->AddStream(out.Get(), &stream));

        RHR(MFCreateMediaType(&in));
        in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(in.Get(), MF_MT_FRAME_SIZE, W, H);
        MFSetAttributeRatio(in.Get(), MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(in.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        in->SetUINT32(MF_MT_DEFAULT_STRIDE, W * 4);  // positive stride = top-down rows
        RHR(w->SetInputMediaType(stream, in.Get(), nullptr));
        return w->BeginWriting();
    }

    // `px` has rows of `srcWidth` pixels (>= W: odd sizes are cropped to even for H.264).
    HRESULT Write(const uint32_t* px, int srcWidth, LONGLONG t) {
        if (t <= last) t = last + 1;
        last = t;
        const DWORD size = W * H * 4;
        ComPtr<IMFMediaBuffer> buf;
        RHR(MFCreateMemoryBuffer(size, &buf));
        BYTE* p = nullptr;
        RHR(buf->Lock(&p, nullptr, nullptr));
        for (UINT y = 0; y < H; ++y) memcpy(p + static_cast<size_t>(y) * W * 4, px + static_cast<size_t>(y) * srcWidth, W * 4);
        buf->Unlock();
        RHR(buf->SetCurrentLength(size));
        ComPtr<IMFSample> s;
        RHR(MFCreateSample(&s));
        RHR(s->AddBuffer(buf.Get()));
        RHR(s->SetSampleTime(t));
        RHR(s->SetSampleDuration(frameDur));
        return w->WriteSample(stream, s.Get());
    }

    HRESULT Close() { return w ? w->Finalize() : S_OK; }

    // Drops an unfinished file: shut the media sink down first so it releases the file handle
    // (it may still hold it through queued work), then the file can be deleted or reopened.
    void Abandon() {
        if (!w) return;
        ComPtr<IMFMediaSink> sink;
        if (SUCCEEDED(w->GetServiceForStream(static_cast<DWORD>(MF_SINK_WRITER_MEDIASINK), GUID_NULL, IID_PPV_ARGS(&sink)))) sink->Shutdown();
        w.Reset();
    }
};

// ---------------------------------------------------------------------------
// Animated GIF via WIC. A frame is written when the next differing frame arrives,
// so its delay is known exactly; identical frames just extend the previous delay.
// ---------------------------------------------------------------------------
struct GifWriter {
    ComPtr<IWICImagingFactory> f;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> enc;
    UINT W = 0, H = 0;
    std::vector<uint32_t> pending;
    bool hasPending = false;
    LONGLONG writtenCs = 0;  // total delay written so far, in 1/100 s

    HRESULT Open(const std::wstring& path, UINT width, UINT height) {
        W = width;
        H = height;
        RHR(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)));
        RHR(f->CreateStream(&stream));
        RHR(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE));
        RHR(f->CreateEncoder(GUID_ContainerFormatGif, nullptr, &enc));
        RHR(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache));
        // Loop forever (NETSCAPE2.0 application extension).
        ComPtr<IWICMetadataQueryWriter> meta;
        if (SUCCEEDED(enc->GetMetadataQueryWriter(&meta))) {
            static UCHAR app[] = { 'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E', '2', '.', '0' };
            static UCHAR data[] = { 3, 1, 0, 0, 0 };
            PROPVARIANT v{};
            v.vt = VT_UI1 | VT_VECTOR;
            v.caub.cElems = sizeof(app);
            v.caub.pElems = app;
            meta->SetMetadataByName(L"/appext/application", &v);
            v.caub.cElems = sizeof(data);
            v.caub.pElems = data;
            meta->SetMetadataByName(L"/appext/data", &v);
        }
        return S_OK;
    }

    HRESULT WriteFrame(const uint32_t* px, LONGLONG endT) {
        LONGLONG endCs = (endT + 50000) / 100000;
        USHORT delay = static_cast<USHORT>(std::clamp<LONGLONG>(endCs - writtenCs, 2, 65535));
        writtenCs += delay;

        ComPtr<IWICBitmap> bmp;
        RHR(f->CreateBitmapFromMemory(W, H, GUID_WICPixelFormat32bppBGR, W * 4, W * H * 4,
            reinterpret_cast<BYTE*>(const_cast<uint32_t*>(px)), &bmp));
        ComPtr<IWICPalette> pal;
        RHR(f->CreatePalette(&pal));
        RHR(pal->InitializeFromBitmap(bmp.Get(), 256, FALSE));
        ComPtr<IWICFormatConverter> conv;
        RHR(f->CreateFormatConverter(&conv));
        RHR(conv->Initialize(bmp.Get(), GUID_WICPixelFormat8bppIndexed, WICBitmapDitherTypeNone, pal.Get(), 0,
            WICBitmapPaletteTypeCustom));

        ComPtr<IWICBitmapFrameEncode> frame;
        RHR(enc->CreateNewFrame(&frame, nullptr));
        RHR(frame->Initialize(nullptr));
        RHR(frame->SetSize(W, H));
        WICPixelFormatGUID pf = GUID_WICPixelFormat8bppIndexed;
        RHR(frame->SetPixelFormat(&pf));
        RHR(frame->SetPalette(pal.Get()));
        ComPtr<IWICMetadataQueryWriter> meta;
        if (SUCCEEDED(frame->GetMetadataQueryWriter(&meta))) {
            PROPVARIANT v{};
            v.vt = VT_UI2;
            v.uiVal = delay;
            meta->SetMetadataByName(L"/grctlext/Delay", &v);
        }
        RHR(frame->WriteSource(conv.Get(), nullptr));
        return frame->Commit();
    }

    HRESULT Add(const uint32_t* px, LONGLONG t) {
        const size_t n = static_cast<size_t>(W) * H;
        if (hasPending && memcmp(pending.data(), px, n * 4) == 0) return S_OK;  // unchanged screen
        if (hasPending) RHR(WriteFrame(pending.data(), t));
        pending.assign(px, px + n);
        hasPending = true;
        return S_OK;
    }

    HRESULT Close(LONGLONG endT) {
        if (hasPending) RHR(WriteFrame(pending.data(), endT));
        RHR(enc->Commit());
        stream.Reset();
        return S_OK;
    }

    void Abandon() {
        enc.Reset();
        stream.Reset();
    }
};

// ---------------------------------------------------------------------------
// Session
// ---------------------------------------------------------------------------
enum class State { Countdown, Recording, Stopping };

struct Session {
    RECT area{};
    Options opt;
    std::wstring path;
    HWND notify = nullptr;
    UINT doneMsg = 0;
    float dpi = 1.0f;

    HWND bar = nullptr, border = nullptr, count = nullptr;
    HFONT font = nullptr, bigFont = nullptr;
    int countLeft = 0;
    int hover = -1;  // button index under the mouse
    bool hotkeys = false;  // F9 / Shift+F9 registered
    State state = State::Countdown;

    std::thread worker;
    HANDLE stopEvt = nullptr, goEvt = nullptr;
    std::atomic<bool> paused{ false };
    std::atomic<long long> recordedMs{ 0 };
    std::atomic<bool> live{ false };  // first frame written (encoder start-up can take a few seconds)
    HRESULT hr = S_OK;     // set by the worker before it posts doneMsg
    double seconds = 0;
};

Session* s = nullptr;

LONGLONG Qpc() {
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    return v.QuadPart;
}

void Worker(Session* ss) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool comOk = SUCCEEDED(hr);
    timeBeginPeriod(1);

    const RECT area = ss->area;
    const bool mp4 = ss->opt.format == Format::Mp4;
    // GIF delays are whole 1/100 s with a 2/100 s floor, so GIF tops out at 50 fps.
    const int fps = std::clamp(ss->opt.fps, 1, mp4 ? 60 : kMaxGifFps);
    Grabber grab;
    Mp4Writer mw;
    GifWriter gw;
    LONGLONG endT = 0;
    bool usedHardware = false;

    hr = grab.Create(Width(area), Height(area), ss->dpi) ? S_OK : E_OUTOFMEMORY;
    if (SUCCEEDED(hr)) {
        if (mp4) {
            const UINT w = static_cast<UINT>(Width(area)) & ~1u, h = static_cast<UINT>(Height(area)) & ~1u;
            hr = mw.Open(ss->path, w, h, fps, true);
            if (FAILED(hr)) {  // some hardware encoders reject the size: retry with the software encoder
                mw.Abandon();
                DeleteFileW(ss->path.c_str());
                hr = mw.Open(ss->path, w, h, fps, false);
            } else {
                usedHardware = true;
            }
        } else {
            hr = gw.Open(ss->path, Width(area), Height(area));
        }
    }
    if (SUCCEEDED(hr)) {  // wait for the countdown (or a cancel)
        HANDLE hs[2] = { ss->stopEvt, ss->goEvt };
        if (WaitForMultipleObjects(2, hs, FALSE, INFINITE) == WAIT_OBJECT_0) hr = E_ABORT;
    }

    if (SUCCEEDED(hr)) {
        LARGE_INTEGER fq;
        QueryPerformanceFrequency(&fq);
        const LONGLONG freq = fq.QuadPart, interval = freq / fps;
        const LONGLONG start = Qpc();
        LONGLONG next = start, pausedTotal = 0, pauseStart = 0, lastT = -1;
        bool wasPaused = false;
        for (;;) {
            if (WaitForSingleObject(ss->stopEvt, 0) == WAIT_OBJECT_0) break;
            LONGLONG now = Qpc();
            if (ss->paused) {
                if (!wasPaused) {
                    wasPaused = true;
                    pauseStart = now;
                }
                WaitForSingleObject(ss->stopEvt, 20);
                continue;
            }
            if (wasPaused) {
                wasPaused = false;
                pausedTotal += now - pauseStart;
                next = now;
            }
            const LONGLONG t = (now - start - pausedTotal) * 10000000LL / freq;
            grab.Grab(area, ss->opt.cursor, ss->opt.clicks);
            hr = mp4 ? mw.Write(grab.bits, grab.w, t) : gw.Add(grab.bits, t);
            if (FAILED(hr) && mp4 && usedHardware && lastT < 0) {
                // A hardware encoder may accept the media type but fail on the first frame:
                // start over with the software encoder.
                usedHardware = false;
                mw.Abandon();
                mw = Mp4Writer{};
                DeleteFileW(ss->path.c_str());
                hr = mw.Open(ss->path, static_cast<UINT>(Width(area)) & ~1u, static_cast<UINT>(Height(area)) & ~1u, fps, false);
                if (SUCCEEDED(hr)) hr = mw.Write(grab.bits, grab.w, t);
            }
            if (FAILED(hr)) break;
            lastT = t;
            ss->recordedMs = t / 10000;
            ss->live = true;

            next += interval;
            now = Qpc();
            if (next <= now) {
                next = now;  // falling behind: drop frames rather than speed up time
            } else {
                DWORD ms = static_cast<DWORD>((next - now) * 1000 / freq);
                if (ms) WaitForSingleObject(ss->stopEvt, ms);
            }
        }
        endT = std::max<LONGLONG>(lastT, 0) + 10000000LL / fps;
        if (lastT < 0) {
            // Stopped before the first frame (e.g. paused while the encoder started): nothing to keep.
            // A real failure (first write / encoder fallback) keeps its error code.
            if (SUCCEEDED(hr)) hr = E_ABORT;
        } else if (SUCCEEDED(hr)) {
            hr = mp4 ? mw.Close() : gw.Close(endT);
        } else {
            // A write failed after frames were recorded: keep what we have (S_FALSE = partial).
            HRESULT closeHr = mp4 ? mw.Close() : gw.Close(endT);
            hr = SUCCEEDED(closeHr) ? S_FALSE : hr;
        }
    }

    if (FAILED(hr)) {  // cancelled or failed: don't leave a broken file behind
        mw.Abandon();
        gw.Abandon();
        DeleteFileW(ss->path.c_str());
    }
    ss->seconds = endT / 1e7;
    ss->hr = hr;
    mw = Mp4Writer{};  // release COM objects before CoUninitialize
    gw = GifWriter{};
    timeEndPeriod(1);
    if (comOk) CoUninitialize();
    PostMessageW(ss->notify, ss->doneMsg, 0, 0);
}

// ---------------------------------------------------------------------------
// Control bar
// ---------------------------------------------------------------------------
int Px(float v) { return static_cast<int>(v * (s ? s->dpi : 1.0f)); }

// Button rectangles (client coords): [0] = pause/resume or cancel, [1] = stop (absent in countdown).
int Buttons(RECT out[2]) {
    RECT rc;
    GetClientRect(s->bar, &rc);
    const int bh = Px(26), top = (rc.bottom - bh) / 2, gap = Px(6);
    out[1] = { rc.right - Px(8) - Px(76), top, rc.right - Px(8), top + bh };
    out[0] = { out[1].left - gap - Px(104), top, out[1].left - gap, top + bh };
    if (s->state == State::Countdown) {
        out[0] = out[1];
        return 1;
    }
    return s->state == State::Recording ? 2 : 0;
}

int ButtonAt(POINT p) {
    RECT b[2];
    int n = Buttons(b);
    for (int i = 0; i < n; ++i)
        if (PtInRect(&b[i], p)) return i;
    return -1;
}

std::wstring Clock(long long ms) {
    long long sec = ms / 1000;
    wchar_t buf[32];
    swprintf_s(buf, L"%02lld:%02lld:%02lld", sec / 3600, (sec / 60) % 60, sec % 60);
    return buf;
}

void PaintBar(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC wdc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    HDC dc = CreateCompatibleDC(wdc);
    HBITMAP bmp = CreateCompatibleBitmap(wdc, rc.right, rc.bottom);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    HGDIOBJ oldFont = SelectObject(dc, s->font);
    SetBkMode(dc, TRANSPARENT);

    HBRUSH bg = CreateSolidBrush(theme::Gdi(theme::kPanel));
    FillRect(dc, &rc, bg);
    DeleteObject(bg);

    // Status: dot + text
    const bool paused = s->paused;
    COLORREF dot = s->state == State::Countdown ? RGB(160, 160, 160) : paused ? RGB(255, 190, 0) : RGB(235, 60, 60);
    HBRUSH db = CreateSolidBrush(dot);
    HGDIOBJ ob = SelectObject(dc, db);
    HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
    const int d = Px(12), cy = rc.bottom / 2;
    Ellipse(dc, Px(12), cy - d / 2, Px(12) + d, cy + d / 2);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(db);

    std::wstring status;
    switch (s->state) {
    case State::Countdown: status = std::to_wstring(s->countLeft) + L"초 후 녹화 시작"; break;
    case State::Recording:
        status = !s->live ? std::wstring(L"준비 중...") : (paused ? L"일시정지  " : L"REC  ") + Clock(s->recordedMs);
        break;
    case State::Stopping: status = L"저장 중..."; break;
    }
    SetTextColor(dc, theme::Gdi(theme::kInk));
    RECT tr{ Px(32), 0, rc.right, rc.bottom };
    DrawTextW(dc, status.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    RECT b[2];
    int n = Buttons(b);
    for (int i = 0; i < n; ++i) {
        const bool stop = s->state == State::Countdown || i == 1;
        COLORREF c = stop ? (s->hover == i ? RGB(200, 60, 60) : RGB(170, 45, 45)) : theme::Gdi(s->hover == i ? theme::kButtonHot : theme::kButton);
        SetTextColor(dc, theme::Gdi(stop ? theme::kPearl : theme::kInk));
        HBRUSH bb = CreateSolidBrush(c);
        FillRect(dc, &b[i], bb);
        DeleteObject(bb);
        // Key hints only when F9 / Shift+F9 could be registered (another app may own them).
        const bool k = s->hotkeys;
        const wchar_t* label = s->state == State::Countdown ? (k ? L"취소  F9" : L"취소")
                             : i == 1 ? (k ? L"중지  F9" : L"중지")
                             : paused ? (k ? L"계속  ⇧F9" : L"계속")
                                      : (k ? L"일시정지  ⇧F9" : L"일시정지");
        DrawTextW(dc, label, -1, &b[i], DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    BitBlt(wdc, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldFont);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(hwnd, &ps);
}

void RefreshUi() {
    if (!s) return;
    if (s->bar) InvalidateRect(s->bar, nullptr, FALSE);
    if (s->border) InvalidateRect(s->border, nullptr, FALSE);
}

void StartRecordingNow() {
    if (s->state != State::Countdown) return;  // cancelled meanwhile
    if (s->count) {
        DestroyWindow(s->count);
        s->count = nullptr;
    }
    KillTimer(s->bar, TIMER_COUNT);
    s->state = State::Recording;
    SetEvent(s->goEvt);
    RefreshUi();
}

LRESULT CALLBACK BarProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (!s) return DefWindowProcW(hwnd, msg, wParam, lParam);
    switch (msg) {
    case WM_PAINT:
        PaintBar(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_NCHITTEST: {  // drag the bar by anything that isn't a button
        POINT p{ static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)) };
        ScreenToClient(hwnd, &p);
        return ButtonAt(p) >= 0 ? HTCLIENT : HTCAPTION;
    }
    case WM_MOUSEMOVE: {
        POINT p{ static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)) };
        int h = ButtonAt(p);
        if (h != s->hover) {
            s->hover = h;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&tme);
        return 0;
    }
    case WM_MOUSELEAVE:
        s->hover = -1;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_LBUTTONUP: {
        POINT p{ static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)) };
        int b = ButtonAt(p);
        if (b < 0) return 0;
        if (s->state == State::Countdown || b == 1) Stop();
        else TogglePause();
        return 0;
    }
    case WM_HOTKEY:
        if (wParam == HK_STOP) Stop();
        else if (wParam == HK_PAUSE) TogglePause();
        return 0;
    case WM_TIMER:
        if (wParam == TIMER_COUNT) {
            if (--s->countLeft <= 0) StartRecordingNow();
            else {
                if (s->count) InvalidateRect(s->count, nullptr, FALSE);
                RefreshUi();
            }
        } else {
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;  // keep the recorded app focused
    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

// Coloured frame just outside the area; the inside is transparent (colour key) and click-through.
LRESULT CALLBACK BorderProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_PAINT && s) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        COLORREF c = s->state == State::Countdown ? RGB(160, 160, 160) : s->paused ? RGB(255, 190, 0) : RGB(235, 60, 60);
        HBRUSH frame = CreateSolidBrush(c), key = CreateSolidBrush(kKey);
        FillRect(dc, &rc, frame);
        const int t = std::max(2, Px(3));
        RECT in{ t, t, rc.right - t, rc.bottom - t };
        FillRect(dc, &in, key);
        DeleteObject(frame);
        DeleteObject(key);
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK CountProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_PAINT && s) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        HBRUSH bg = CreateSolidBrush(theme::Gdi(theme::kBack));
        FillRect(dc, &rc, bg);
        DeleteObject(bg);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, theme::Gdi(theme::kFern));
        HGDIOBJ of = SelectObject(dc, s->bigFont);
        std::wstring n = std::to_wstring(std::max(1, s->countLeft));
        DrawTextW(dc, n.c_str(), -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, of);
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void RegisterClasses() {
    static bool done = false;
    if (done) return;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = BarProc;
    wc.lpszClassName = kBarClass;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = BorderProc;
    wc.lpszClassName = kBorderClass;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = CountProc;
    wc.lpszClassName = kCountClass;
    RegisterClassExW(&wc);
    done = true;
}

void ExcludeFromCapture(HWND h) {
    SetWindowDisplayAffinity(h, WDA_EXCLUDEFROMCAPTURE);  // Windows 10 2004+; otherwise ignored
}

// Bar goes just below the area, or above it, or inside its top-right corner when neither fits.
POINT BarPosition(int w, int h) {
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(MonitorFromRect(&s->area, MONITOR_DEFAULTTONEAREST), &mi);
    const RECT& work = mi.rcWork;
    const int gap = Px(8);
    const int lo = static_cast<int>(work.left), hi = std::max(lo, static_cast<int>(work.right) - w);  // bar may be wider than the screen
    int x = std::clamp(static_cast<int>(s->area.right) - w, lo, hi);
    int y = s->area.bottom + gap;
    if (y + h > work.bottom) y = s->area.top - gap - h;
    if (y < work.top) {
        y = std::max(s->area.top, work.top) + gap;
        x = std::min(s->area.right, work.right) - w - gap;
    }
    return { x, y };
}

bool IsWholeMonitor(const RECT& r) {
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi);
    return EqualRect(&mi.rcMonitor, &r) != FALSE;
}

}  // namespace

bool Begin(const RECT& area, const Options& opt, const std::wstring& path, HWND notify, UINT doneMsg) {
    if (s || Width(area) < 16 || Height(area) < 16) return false;
    RegisterClasses();
    s = new Session;
    s->area = area;
    s->opt = opt;
    s->path = path;
    s->notify = notify;
    s->doneMsg = doneMsg;
    UINT dx = 96, dy = 96;
    if (FAILED(GetDpiForMonitor(MonitorFromRect(&area, MONITOR_DEFAULTTONEAREST), MDT_EFFECTIVE_DPI, &dx, &dy))) dx = GetDpiForSystem();
    s->dpi = dx / 96.0f;  // size the bar / countdown for the monitor being recorded
    s->stopEvt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    s->goEvt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    s->font = CreateFontW(-Px(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Malgun Gothic");
    s->bigFont = CreateFontW(-Px(96), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    HINSTANCE inst = GetModuleHandleW(nullptr);

    const int bw = Px(380), bh = Px(42);
    POINT bp = BarPosition(bw, bh);
    s->bar = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kBarClass, L"BeetleView 녹화", WS_POPUP,
        bp.x, bp.y, bw, bh, nullptr, nullptr, inst, nullptr);
    if (!s->bar || !s->stopEvt || !s->goEvt) {
        Result ignored;
        Finish(ignored);
        return false;
    }
    ExcludeFromCapture(s->bar);

    if (!IsWholeMonitor(area)) {
        const int t = std::max(2, Px(3));
        RECT b = area;
        InflateRect(&b, t, t);
        s->border = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT,
            kBorderClass, L"", WS_POPUP, b.left, b.top, Width(b), Height(b), nullptr, nullptr, inst, nullptr);
        if (s->border) {
            SetLayeredWindowAttributes(s->border, kKey, 0, LWA_COLORKEY);
            ExcludeFromCapture(s->border);
            ShowWindow(s->border, SW_SHOWNOACTIVATE);
        }
    }

    // F9 = stop, Shift+F9 = pause (PicPick uses F9 for start/stop). Only held while recording.
    s->hotkeys = RegisterHotKey(s->bar, HK_STOP, MOD_NOREPEAT, VK_F9) != FALSE;
    s->hotkeys = RegisterHotKey(s->bar, HK_PAUSE, MOD_SHIFT | MOD_NOREPEAT, VK_F9) != FALSE && s->hotkeys;

    s->worker = std::thread(Worker, s);

    if (opt.countdown) {
        s->state = State::Countdown;
        s->countLeft = 3;
        const int cs = Px(160);
        int cx = (area.left + area.right) / 2 - cs / 2, cy = (area.top + area.bottom) / 2 - cs / 2;
        s->count = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT,
            kCountClass, L"", WS_POPUP, cx, cy, cs, cs, nullptr, nullptr, inst, nullptr);
        if (s->count) {
            SetLayeredWindowAttributes(s->count, 0, 210, LWA_ALPHA);
            HRGN rgn = CreateRoundRectRgn(0, 0, cs + 1, cs + 1, Px(24), Px(24));
            SetWindowRgn(s->count, rgn, FALSE);  // the window owns the region now
            ExcludeFromCapture(s->count);
            ShowWindow(s->count, SW_SHOWNOACTIVATE);
        }
        SetTimer(s->bar, TIMER_COUNT, 1000, nullptr);
    } else {
        s->state = State::Recording;
        SetEvent(s->goEvt);
    }
    HRGN barRgn = CreateRoundRectRgn(0, 0, bw + 1, bh + 1, Px(10), Px(10));
    SetWindowRgn(s->bar, barRgn, FALSE);
    ShowWindow(s->bar, SW_SHOWNOACTIVATE);
    SetTimer(s->bar, TIMER_TICK, 250, nullptr);
    return true;
}

bool Active() { return s != nullptr; }

void TogglePause() {
    if (!s || s->state != State::Recording || !s->live) return;  // nothing to pause while the encoder starts
    s->paused = !s->paused;
    RefreshUi();
}

void Stop() {
    if (!s || s->state == State::Stopping) return;
    s->state = State::Stopping;
    KillTimer(s->bar, TIMER_COUNT);  // a pending countdown tick must not start the recording
    if (s->count) {
        DestroyWindow(s->count);
        s->count = nullptr;
    }
    SetEvent(s->stopEvt);
    RefreshUi();
}

bool Finish(Result& out) {
    if (!s) return false;
    if (s->stopEvt) SetEvent(s->stopEvt);
    if (s->worker.joinable()) s->worker.join();
    if (s->bar) {
        UnregisterHotKey(s->bar, HK_STOP);
        UnregisterHotKey(s->bar, HK_PAUSE);
        DestroyWindow(s->bar);
    }
    if (s->border) DestroyWindow(s->border);
    if (s->count) DestroyWindow(s->count);
    if (s->font) DeleteObject(s->font);
    if (s->bigFont) DeleteObject(s->bigFont);
    if (s->stopEvt) CloseHandle(s->stopEvt);
    if (s->goEvt) CloseHandle(s->goEvt);
    out.hr = s->hr;
    out.path = s->path;
    out.seconds = s->seconds;
    delete s;
    s = nullptr;
    return true;
}

}  // namespace recorder
