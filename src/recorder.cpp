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

#include "duration.h"
#include "recaudio.h"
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
#include <cmath>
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
constexpr int kAudioBytesPerSec = 24000;           // AAC, 192 kbit/s
constexpr LONGLONG kAudioDelay = kAudioRate / 5;  // sound is written this much later than it happens, so all of it has arrived

UINT32 VideoBitrate(double w, double h, int fps) {  // ~0.12 bits per pixel per frame: crisp text without huge files
    return static_cast<UINT32>(std::clamp(w * h * fps * 0.12, 1.0e6, 40.0e6));
}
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
    DWORD stream = 0, audio = 0;
    UINT W = 0, H = 0;
    LONGLONG frameDur = 0, last = -1;
    bool sound = false;  // has a sound track

    // Tries the hardware encoder first (if wanted): some reject the size. A PC without a working AAC encoder still
    // gets the picture.
    HRESULT OpenAny(const std::wstring& path, UINT width, UINT height, UINT fps, bool& hardware) {
        const bool tryHardware = hardware;
        HRESULT hr = E_FAIL;
        for (const bool withSound : { true, false })
            for (const bool hw : { true, false }) {
                if (hw && !tryHardware) continue;
                hardware = hw;
                hr = Open(path, width, height, fps, hw, withSound);
                if (SUCCEEDED(hr)) return hr;
                Abandon();
                *this = Mp4Writer{};
                DeleteFileW(path.c_str());
            }
        return hr;
    }

    HRESULT Open(const std::wstring& path, UINT width, UINT height, UINT fps, bool hardware, bool withSound) {
        sound = withSound;
        W = width;
        H = height;
        frameDur = 10000000LL / fps;
        ComPtr<IMFAttributes> attr;
        RHR(MFCreateAttributes(&attr, 1));
        attr->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, hardware ? TRUE : FALSE);
        RHR(MFCreateSinkWriterFromURL(path.c_str(), nullptr, attr.Get(), &w));

        ComPtr<IMFMediaType> out, in;
        RHR(MFCreateMediaType(&out));
        out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        out->SetUINT32(MF_MT_AVG_BITRATE, VideoBitrate(W, H, static_cast<int>(fps)));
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

        if (!sound) return w->BeginWriting();
        // The sound track is always there (silent while both sources are off), so they can be switched on later.
        ComPtr<IMFMediaType> aac, pcm;
        RHR(MFCreateMediaType(&aac));
        aac->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        aac->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
        aac->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        aac->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kAudioRate);
        aac->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
        aac->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kAudioBytesPerSec);
        RHR(w->AddStream(aac.Get(), &audio));
        RHR(MFCreateMediaType(&pcm));
        pcm->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        pcm->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        pcm->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        pcm->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kAudioRate);
        pcm->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
        pcm->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
        pcm->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kAudioRate * 4);
        RHR(w->SetInputMediaType(audio, pcm.Get(), nullptr));
        return w->BeginWriting();
    }

    // Interleaved stereo starting at frame `at` of the recording.
    HRESULT WriteAudio(const std::vector<int16_t>& px, LONGLONG at) {
        const DWORD size = static_cast<DWORD>(px.size() * 2);
        if (!size || !sound) return S_OK;
        ComPtr<IMFMediaBuffer> buf;
        RHR(MFCreateMemoryBuffer(size, &buf));
        BYTE* p = nullptr;
        RHR(buf->Lock(&p, nullptr, nullptr));
        memcpy(p, px.data(), size);
        buf->Unlock();
        RHR(buf->SetCurrentLength(size));
        ComPtr<IMFSample> s;
        RHR(MFCreateSample(&s));
        RHR(s->AddBuffer(buf.Get()));
        RHR(s->SetSampleTime(at * 10000000LL / kAudioRate));
        RHR(s->SetSampleDuration(static_cast<LONGLONG>(px.size() / 2) * 10000000LL / kAudioRate));
        return w->WriteSample(audio, s.Get());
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
    HFONT font = nullptr, smallFont = nullptr, iconFont = nullptr, bigFont = nullptr;
    int countLeft = 0;
    int hover = -1;          // id of the button under the mouse
    bool holdCount = false;  // the countdown waits while the timer is being set
    bool inMenu = false;
    bool hotkeys = false;  // F9 / Shift+F9 registered
    State state = State::Countdown;

    std::thread worker;
    HANDLE stopEvt = nullptr, goEvt = nullptr;
    std::atomic<bool> paused{ false };
    std::atomic<long long> recordedMs{ 0 };
    std::atomic<int> stopAfter{ 0 };       // seconds, 0 = never
    std::atomic<bool> noSound{ false };    // the file has no sound track: no encoder
    std::atomic<bool> finishing{ false };  // the worker is closing the file
    AudioMixer audio;
    std::atomic<bool> live{ false };  // first frame written (encoder start-up can take a few seconds)
    HRESULT hr = S_OK;     // set by the worker before it posts doneMsg
    double seconds = 0;
    long long bytes = 0;   // current file size, for the control bar
    ULONGLONG bytesAt = 0;
};

Session* s = nullptr;

void ExcludeFromCapture(HWND h) {
    SetWindowDisplayAffinity(h, WDA_EXCLUDEFROMCAPTURE);  // Windows 10 2004+; otherwise ignored
}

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
            usedHardware = true;
            hr = mw.OpenAny(ss->path, w, h, fps, usedHardware);
            ss->noSound = SUCCEEDED(hr) && !mw.sound;
        } else {
            hr = gw.Open(ss->path, Width(area), Height(area));
        }
    }
    if (SUCCEEDED(hr)) {  // wait for the countdown (or a cancel), with the sound devices already running
        HANDLE hs[2] = { ss->stopEvt, ss->goEvt };
        for (;;) {
            if (mp4) ss->audio.Discard();
            const DWORD r = WaitForMultipleObjects(2, hs, FALSE, 50);
            if (r == WAIT_OBJECT_0) hr = E_ABORT;
            if (r != WAIT_TIMEOUT) break;
        }
    }

    if (SUCCEEDED(hr)) {
        LARGE_INTEGER fq;
        QueryPerformanceFrequency(&fq);
        const LONGLONG freq = fq.QuadPart, interval = freq / fps;
        const LONGLONG start = Qpc();
        LONGLONG next = start, pausedTotal = 0, pauseStart = 0, lastT = -1;
        bool wasPaused = false;
        LONGLONG audioFrom = 0;  // sound before this frame belongs to a pause
        std::vector<int16_t> pcm;
        // Time of the recording's start in 100 ns, as the sound devices count it, moved by the pauses.
        const auto origin = [&] {
            const LONGLONG q = start + pausedTotal;
            return q / freq * 10000000LL + q % freq * 10000000LL / freq;
        };
        const auto frameAt = [](LONGLONG time) { return time * (kAudioRate / 100) / 100000; };
        const auto writeAudio = [&](LONGLONG upTo) -> HRESULT {
            const LONGLONG at = ss->audio.Written();
            if (upTo <= at) return S_OK;
            for (LONGLONG from = at; from < upTo; from = ss->audio.Written()) {  // in pieces, if it was held up for long
                ss->audio.Take(std::min(upTo, from + kAudioRate), pcm);
                RHR(mw.WriteAudio(pcm, from));
            }
            return S_OK;
        };
        const auto elapsed = [&](LONGLONG at) { return (at - start - pausedTotal) * 10000000LL / freq; };
        ss->audio.Resync();  // what came before doesn't count
        LONGLONG lastLoop = start;
        for (;;) {
            if (WaitForSingleObject(ss->stopEvt, 0) == WAIT_OBJECT_0) break;
            LONGLONG now = Qpc();
            const LONGLONG held = now - lastLoop;
            lastLoop = now;
            if (held > 10 * freq && lastT >= 0 && !wasPaused) {  // the PC was asleep: like a pause
                pausedTotal += held;
                next = now;
                if (mp4) {
                    ss->audio.Discard();
                    ss->audio.Resync();
                    audioFrom = frameAt(elapsed(now));
                }
            }
            if (ss->paused) {
                if (!wasPaused) {
                    wasPaused = true;
                    pauseStart = now;
                    if (mp4) ss->audio.Collect(origin(), audioFrom, frameAt(elapsed(now)));
                }
                if (mp4) ss->audio.Discard();
                WaitForSingleObject(ss->stopEvt, 20);
                continue;
            }
            if (wasPaused) {
                wasPaused = false;
                pausedTotal += now - pauseStart;
                next = now;
                if (mp4) {
                    ss->audio.Discard();
                    ss->audio.Resync();
                    audioFrom = frameAt(elapsed(now));
                }
            }
            const LONGLONG t = elapsed(now);
            const int limit = ss->stopAfter;
            if (limit > 0 && t >= limit * 10000000LL) break;  // the timer
            grab.Grab(area, ss->opt.cursor, ss->opt.clicks);
            hr = mp4 ? mw.Write(grab.bits, grab.w, t) : gw.Add(grab.bits, t);
            if (FAILED(hr) && mp4 && usedHardware && lastT < 0) {
                // A hardware encoder may accept the media type but fail on the first frame:
                // start over with the software encoder.
                usedHardware = false;
                mw.Abandon();
                mw = Mp4Writer{};
                DeleteFileW(ss->path.c_str());
                hr = mw.OpenAny(ss->path, static_cast<UINT>(Width(area)) & ~1u, static_cast<UINT>(Height(area)) & ~1u, fps, usedHardware);
                ss->noSound = SUCCEEDED(hr) && !mw.sound;
                if (SUCCEEDED(hr)) hr = mw.Write(grab.bits, grab.w, t);
            }
            if (SUCCEEDED(hr) && mp4) {
                ss->audio.Collect(origin(), audioFrom, frameAt(elapsed(Qpc())) + kAudioRate);  // writing may have taken long
                hr = writeAudio(frameAt(t) - kAudioDelay);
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
        ss->finishing = true;
        endT = std::max<LONGLONG>(lastT, 0) + 10000000LL / fps;
        if (mp4 && lastT >= 0 && SUCCEEDED(hr)) {  // the rest of the sound
            if (!ss->paused) ss->audio.Collect(origin(), audioFrom, frameAt(endT));
            hr = writeAudio(frameAt(endT));
        }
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
    ss->audio.Close();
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

enum ButtonId { B_SYSTEM, B_MIC, B_TIMER, B_MAIN, B_STOP };  // B_MAIN: pause / resume, or start at once

struct Button {
    int id;
    RECT r;
};

// From right to left in the client area. None while the file is being finished.
std::vector<Button> Buttons() {
    std::vector<Button> out;
    if (s->state == State::Stopping || s->finishing) return out;
    RECT rc;
    GetClientRect(s->bar, &rc);
    const int bh = Px(30), top = (rc.bottom - bh) / 2, gap = Px(6);
    int x = rc.right - Px(8);
    const auto add = [&](int id, int w) {
        out.push_back({ id, { x - w, top, x, top + bh } });
        x -= w + gap;
    };
    add(B_STOP, Px(76));
    add(B_MAIN, Px(112));
    add(B_TIMER, Px(34));
    if (s->opt.format == Format::Mp4 && !s->noSound) {  // a GIF has none
        add(B_MIC, Px(34));
        add(B_SYSTEM, Px(34));
    }
    return out;
}

int ButtonAt(POINT p) {
    for (const auto& b : Buttons())
        if (PtInRect(&b.r, p)) return b.id;
    return -1;
}

// Size of the file so far. Asking the open file itself is needed: the folder entry lags behind.
void UpdateBytes() {
    const ULONGLONG now = GetTickCount64();
    if (now < s->bytesAt) return;
    s->bytesAt = now + 1000;
    HANDLE f = CreateFileW(s->path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, 0, nullptr);
    LARGE_INTEGER size{};
    if (f == INVALID_HANDLE_VALUE) return;
    if (GetFileSizeEx(f, &size)) s->bytes = size.QuadPart;
    CloseHandle(f);
}

// Expected bytes per second: from what was written so far, or the encoder's setting at first. 0 = unknown.
double BytesPerSecond() {
    const long long ms = s->recordedMs;
    if (ms >= 5000 && s->bytes > 0) return s->bytes * 1000.0 / ms;
    return s->opt.format == Format::Mp4 ? Mp4BytesPerSecond(Width(s->area), Height(s->area), s->opt.fps) : 0;
}

// The second line of the bar.
std::wstring SizeText(bool& warn) {
    const bool measured = s->recordedMs >= 5000 && s->bytes > 0;
    const int limit = s->stopAfter;
    const double rate = BytesPerSecond();
    std::wstring t;
    if (s->live) t = L"현재 " + FormatBytes(static_cast<double>(s->bytes)) + L"  ·  ";
    if (rate <= 0) return t + L"GIF 크기는 화면 변화에 따라 달라집니다";
    const double expected = rate * (limit > 0 ? limit : 3600);
    t += (limit > 0 ? std::wstring(L"예상 ") : std::wstring(L"1시간에 ")) + (measured ? L"약 " : L"최대 약 ") + FormatBytes(expected);
    ULARGE_INTEGER avail{};
    const std::wstring dir = s->path.substr(0, s->path.find_last_of(L'\\') + 1);
    if (GetDiskFreeSpaceExW(dir.c_str(), &avail, nullptr, nullptr)) {
        const double room = static_cast<double>(avail.QuadPart);
        const double rest = limit > 0 ? std::max(0.0, expected - static_cast<double>(s->bytes)) : rate * 600;  // no timer: ten minutes ahead
        if (rest > room) {
            warn = true;
            return L"디스크 공간 부족 (" + FormatBytes(room) + L" 남음)  ·  " + t;
        }
    }
    return t;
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

    const auto buttons = Buttons();
    const bool k = s->hotkeys;  // key hints only when F9 / Shift+F9 could be registered (another app may own them)
    const bool counting = s->state == State::Countdown;
    const int limit = s->stopAfter;
    std::wstring status, detail;
    bool warn = false;
    if (s->state == State::Stopping || s->finishing) {
        status = L"저장 중...";
    } else if (counting) {
        status = s->holdCount ? std::wstring(L"타이머 설정 중") : std::to_wstring(s->countLeft) + L"초 후 녹화 시작";
        if (limit > 0) status += L"  (" + duration::Short(limit) + L")";
        detail = SizeText(warn);
    } else if (!s->live) {
        status = L"준비 중...";
    } else {
        status = (paused ? L"일시정지  " : L"REC  ") + Clock(s->recordedMs);
        if (limit > 0) status += L" / " + Clock(limit * 1000LL);
        detail = SizeText(warn);
    }
    if (!buttons.empty() && s->hover >= 0) {  // what the button under the mouse does
        const auto sound = [](const AudioSource& a, const wchar_t* name) {
            return name + std::wstring(!a.on ? L" 꺼짐 (클릭: 켜기)" : a.state == AudioState::Failed ? L": 장치를 사용할 수 없음" : L" 녹음 켜짐 (클릭: 끄기)");
        };
        std::wstring hint;
        if (s->hover == B_SYSTEM) hint = sound(s->audio.system, L"PC 소리");
        else if (s->hover == B_MIC) hint = sound(s->audio.mic, L"마이크");
        else if (s->hover == B_TIMER) hint = limit > 0 ? duration::Format(limit) + L" 뒤 자동 종료 (클릭: 변경)" : std::wstring(L"타이머: 자동 종료 시간 정하기");
        else if (s->hover == B_MAIN && counting) hint = L"카운트다운을 건너뛰고 바로 시작";
        if (!hint.empty()) {
            detail = hint;
            warn = false;
        }
    }

    RECT tr{ Px(32), detail.empty() ? 0 : Px(6), buttons.empty() ? rc.right : buttons.back().r.left - Px(6), detail.empty() ? rc.bottom : Px(28) };
    SetTextColor(dc, theme::Gdi(theme::kInk));
    DrawTextW(dc, status.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    if (!detail.empty()) {
        SelectObject(dc, s->smallFont);
        SetTextColor(dc, theme::Gdi(warn ? theme::kError : theme::kInkSoft));
        tr = { Px(32), Px(28), tr.right, rc.bottom - Px(5) };
        DrawTextW(dc, detail.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }

    for (const auto& b : buttons) {
        const bool hot = s->hover == b.id, stop = b.id == B_STOP;
        const bool on = b.id == B_SYSTEM ? s->audio.system.on.load() : b.id == B_MIC ? s->audio.mic.on.load() : b.id == B_TIMER && limit > 0;
        const COLORREF c = stop ? (hot ? RGB(200, 60, 60) : RGB(170, 45, 45))
                         : on   ? theme::Gdi(theme::kFern)
                                : theme::Gdi(hot ? theme::kButtonHot : theme::kButton);
        HBRUSH bb = CreateSolidBrush(c);
        FillRect(dc, &b.r, bb);
        DeleteObject(bb);
        SetTextColor(dc, theme::Gdi(stop || on ? theme::kPearl : theme::kInk));
        RECT r = b.r;
        if (b.id <= B_TIMER) {
            const AudioSource* a = b.id == B_SYSTEM ? &s->audio.system : b.id == B_MIC ? &s->audio.mic : nullptr;
            const bool failed = a && on && a->state == AudioState::Failed;
            SelectObject(dc, s->iconFont);
            DrawTextW(dc, b.id == B_SYSTEM ? L"\xE767" : b.id == B_MIC ? L"\xE720" : L"\xE916", 1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            if (a && (!on || failed)) {  // crossed out
                HPEN pen = CreatePen(PS_SOLID, std::max(1, Px(2)), theme::Gdi(failed ? theme::kPearl : theme::kError));
                HGDIOBJ old = SelectObject(dc, pen);
                MoveToEx(dc, b.r.left + Px(8), b.r.top + Px(6), nullptr);
                LineTo(dc, b.r.right - Px(8), b.r.bottom - Px(6));
                SelectObject(dc, old);
                DeleteObject(pen);
            }
            if (a && on && a->state == AudioState::Ok) {  // how loud it is (square root: quiet sounds show, too)
                const double v = std::sqrt(a->level / 32767.0);
                RECT m{ b.r.left, b.r.bottom - Px(4), b.r.left + static_cast<LONG>((b.r.right - b.r.left) * v), b.r.bottom };
                HBRUSH mb = CreateSolidBrush(theme::Gdi(theme::kGold));
                FillRect(dc, &m, mb);
                DeleteObject(mb);
            }
            continue;
        }
        SelectObject(dc, s->font);
        const wchar_t* label = stop ? (counting ? (k ? L"취소  F9" : L"취소") : (k ? L"중지  F9" : L"중지"))
                             : counting ? (k ? L"바로 시작  ⇧F9" : L"바로 시작")
                             : paused ? (k ? L"계속  ⇧F9" : L"계속")
                                      : (k ? L"일시정지  ⇧F9" : L"일시정지");
        DrawTextW(dc, label, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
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

// Chosen before the recording starts: kept for the next one, too. Afterwards: only for this recording.
void ToggleSound(AudioSource& a, bool& option) {
    a.on = !a.on;
    if (s->state == State::Countdown) option = a.on;
    RefreshUi();
}

void AskTimer() {
    RECT r;
    GetWindowRect(s->bar, &r);
    duration::Ask(r, s->stopAfter, [] { return s ? static_cast<int>(s->recordedMs / 1000) : 0; },
        [](int sec) {
            if (!s) return;
            s->holdCount = false;
            if (sec) s->stopAfter = sec;
            RefreshUi();
        },
        [](int sec) {
            const double rate = s ? BytesPerSecond() : 0;
            return rate > 0 ? L"  ·  최대 " + FormatBytes(rate * sec) : std::wstring();
        });
    s->holdCount = true;
}

void TimerMenu() {
    static const int presets[] = { 60, 5 * 60, 10 * 60, 30 * 60, 3600, 2 * 3600 };
    enum : UINT { CMD_OFF = 1, CMD_ASK, CMD_COUNTDOWN, CMD_PRESET };
    HMENU m = CreatePopupMenu();
    const int limit = s->stopAfter;
    bool listed = limit == 0;
    AppendMenuW(m, MF_STRING | (limit == 0 ? MF_CHECKED : 0), CMD_OFF, L"자동 종료 안 함");
    for (UINT i = 0; i < ARRAYSIZE(presets); ++i) {
        listed = listed || limit == presets[i];
        AppendMenuW(m, MF_STRING | (limit == presets[i] ? MF_CHECKED : 0) | (presets[i] * 1000LL <= s->recordedMs ? MF_GRAYED : 0), CMD_PRESET + i,
            (duration::Format(presets[i]) + L" 녹화 후 종료").c_str());
    }
    AppendMenuW(m, MF_STRING | (listed ? 0 : MF_CHECKED), CMD_ASK,
        listed ? L"직접 입력 (예: 1h20m30s)..." : (L"직접 입력: " + duration::Short(limit) + L"...").c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (s->opt.countdown ? MF_CHECKED : 0), CMD_COUNTDOWN, L"녹화 시작 전 카운트다운 (다음 녹화부터)");

    RECT at{};
    for (const auto& b : Buttons())
        if (b.id == B_TIMER) at = b.r;
    MapWindowPoints(s->bar, nullptr, reinterpret_cast<POINT*>(&at), 2);
    TPMPARAMS avoid{ sizeof(avoid), at };
    Session* const before = s;
    HWND bar = s->bar, fg = GetForegroundWindow();
    s->holdCount = s->inMenu = true;
    SetForegroundWindow(bar);  // or a click elsewhere wouldn't close the menu
    const UINT cmd = static_cast<UINT>(TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_VERTICAL, at.left, at.bottom, bar, &avoid));
    DestroyMenu(m);
    if (!s || s != before) return;  // the recording ended meanwhile
    s->inMenu = false;
    s->holdCount = duration::IsOpen();  // still typing there
    if (fg && cmd != CMD_ASK) SetForegroundWindow(fg);  // back to the recorded app
    if (s->state == State::Stopping || s->finishing) return;
    if (cmd == CMD_OFF) s->stopAfter = 0;
    else if (cmd == CMD_ASK) AskTimer();
    else if (cmd == CMD_COUNTDOWN) s->opt.countdown = !s->opt.countdown;
    else if (cmd >= CMD_PRESET && presets[cmd - CMD_PRESET] * 1000LL > s->recordedMs) s->stopAfter = presets[cmd - CMD_PRESET];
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
        switch (ButtonAt(p)) {
        case B_SYSTEM: ToggleSound(s->audio.system, s->opt.systemSound); break;
        case B_MIC: ToggleSound(s->audio.mic, s->opt.microphone); break;
        case B_TIMER: TimerMenu(); break;
        case B_MAIN: TogglePause(); break;
        case B_STOP: Stop(); break;
        }
        return 0;
    }
    case WM_ENTERIDLE:  // the timer menu is open: keep it out of the recording
        if (wParam == MSGF_MENU && lParam) ExcludeFromCapture(reinterpret_cast<HWND>(lParam));
        return 0;
    case WM_HOTKEY:
        if (wParam == HK_STOP) Stop();
        else if (wParam == HK_PAUSE) TogglePause();
        return 0;
    case WM_TIMER:
        if (wParam == TIMER_COUNT) {
            if (s->holdCount) return 0;
            if (--s->countLeft <= 0) StartRecordingNow();
            else {
                if (s->count) InvalidateRect(s->count, nullptr, FALSE);
                RefreshUi();
            }
        } else {
            if (s->live && !s->finishing) UpdateBytes();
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
    if (msg == WM_LBUTTONUP && s) {
        StartRecordingNow();  // destroys this window
        return 0;
    }
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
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
        RECT nr{ 0, 0, rc.right, rc.bottom - Px(24) };
        DrawTextW(dc, n.c_str(), -1, &nr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, s->smallFont);
        SetTextColor(dc, theme::Gdi(theme::kInkSoft));
        nr = { 0, rc.bottom - Px(34), rc.right, rc.bottom - Px(8) };
        DrawTextW(dc, L"클릭하면 바로 시작", -1, &nr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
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
        x = std::clamp(static_cast<int>(std::min(s->area.right, work.right)) - w - gap, lo, hi);
    }
    return { x, y };
}

bool IsWholeMonitor(const RECT& r) {
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi);
    return EqualRect(&mi.rcMonitor, &r) != FALSE;
}

}  // namespace

double Mp4BytesPerSecond(int w, int h, int fps) { return VideoBitrate(w, h, fps) / 8.0 + kAudioBytesPerSec; }

std::wstring FormatBytes(double b) {
    wchar_t buf[32];
    if (b < 1024 * 1024) swprintf_s(buf, L"%.0fKB", b / 1024);
    else if (b < 1000.0 * 1024 * 1024) swprintf_s(buf, b < 10.0 * 1024 * 1024 ? L"%.1fMB" : L"%.0fMB", b / 1024 / 1024);
    else swprintf_s(buf, L"%.1fGB", b / 1024 / 1024 / 1024);
    return buf;
}

bool Begin(const RECT& area, const Options& opt, const std::wstring& path, HWND notify, UINT doneMsg) {
    if (s || Width(area) < 16 || Height(area) < 16) return false;
    RegisterClasses();
    s = new Session;
    s->area = area;
    s->opt = opt;
    s->path = path;
    s->notify = notify;
    s->doneMsg = doneMsg;
    s->stopAfter = std::max(0, opt.stopAfter);
    s->audio.system.on = opt.systemSound && opt.format == Format::Mp4;
    s->audio.mic.on = opt.microphone && opt.format == Format::Mp4;
    UINT dx = 96, dy = 96;
    if (FAILED(GetDpiForMonitor(MonitorFromRect(&area, MONITOR_DEFAULTTONEAREST), MDT_EFFECTIVE_DPI, &dx, &dy))) dx = GetDpiForSystem();
    s->dpi = dx / 96.0f;  // size the bar / countdown for the monitor being recorded
    s->stopEvt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    s->goEvt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    s->font = CreateFontW(-Px(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Malgun Gothic");
    s->smallFont = CreateFontW(-Px(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Malgun Gothic");
    s->iconFont = CreateFontW(-Px(16), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe MDL2 Assets");
    s->bigFont = CreateFontW(-Px(96), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    HINSTANCE inst = GetModuleHandleW(nullptr);

    const int bw = Px(600), bh = Px(54);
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
        s->count = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED,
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
    SetTimer(s->bar, TIMER_TICK, 100, nullptr);
    return true;
}

bool Active() { return s != nullptr; }

void TogglePause() {
    if (s && s->state == State::Countdown) return StartRecordingNow();  // skip the countdown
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
    duration::Dismiss();
    if (s->inMenu) EndMenu();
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
    if (s->smallFont) DeleteObject(s->smallFont);
    if (s->iconFont) DeleteObject(s->iconFont);
    if (s->bigFont) DeleteObject(s->bigFont);
    if (s->stopEvt) CloseHandle(s->stopEvt);
    if (s->goEvt) CloseHandle(s->goEvt);
    out.hr = s->hr;
    out.path = s->path;
    out.seconds = s->seconds;
    out.opt = s->opt;
    out.noSound = s->noSound && (s->audio.system.on || s->audio.mic.on);
    out.systemFailed = s->audio.system.on && !s->audio.system.heard && s->audio.system.state == AudioState::Failed;
    out.microphoneFailed = s->audio.mic.on && !s->audio.mic.heard && s->audio.mic.state == AudioState::Failed;
    delete s;
    s = nullptr;
    return true;
}

}  // namespace recorder
