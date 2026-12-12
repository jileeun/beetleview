// BeetleView (비틀뷰) - lightweight image / GIF / video viewer for Windows.
// Pure Win32 + Direct2D + WIC + Media Foundation. No third-party dependencies.

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <wrl/client.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <mfapi.h>
#include <mfmediaengine.h>
#include <dxgiformat.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <knownfolders.h>

#include "capture.h"
#include "recorder.h"
#include "version.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "advapi32.lib")

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

#define HR(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) return hr_; } while (0)

static const wchar_t* kAppName = L"BeetleView";
static const wchar_t* kMainClass = L"BeetleViewMain";
static const wchar_t* kVideoClass = L"BeetleViewVideo";

constexpr UINT WM_APP_MEDIA = WM_APP + 1;        // wParam = MF event, lParam = generation
constexpr UINT WM_APP_VIDEO_CLICK = WM_APP + 2;
constexpr UINT WM_APP_VIDEO_DBLCLK = WM_APP + 3;
constexpr UINT WM_APP_OPEN_PENDING = WM_APP + 4;  // open g.pendingOpen (forwarded by another instance)
constexpr UINT WM_APP_REC_DONE = WM_APP + 5;      // the screen recorder finished (call recorder::Finish)
constexpr UINT WM_APP_TRAY = WM_APP + 6;          // notification-area icon events
constexpr UINT kTrayId = 1;
static const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* kStartupApprovedKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
static const wchar_t* kTrayArg = L"--tray";       // start hidden in the tray (used by "start with Windows")
static const wchar_t* kRestartArg = L"--restart";  // started again by an installer's Restart Manager (in the tray)
static const wchar_t* kCleanupArg = L"--uninstall-cleanup";  // run by the uninstaller: remove per-user leftovers
static const wchar_t* kCleanupUndoArg = L"--uninstall-rollback";  // the uninstall was cancelled: put them back
constexpr UINT_PTR TIMER_GIF = 1;
constexpr UINT_PTR TIMER_VIDEO_UI = 2;
constexpr UINT_PTR TIMER_TOAST = 3;
constexpr UINT_PTR TIMER_TRAY = 5;      // retry adding the tray icon (Explorer may still be starting at sign-in)
constexpr UINT_PTR TIMER_CLOSE = 6;     // retry WM_CLOSE once a menu / dialog / capture has closed
constexpr int kTrayRetries = 60;        // x 2 s
constexpr UINT_PTR TIMER_REC_DONE = 4;  // retry WM_APP_REC_DONE once a menu / dialog / capture has closed

// Context menu commands
enum : UINT {
    ID_OPEN = 100,
    ID_CAP_FULL, ID_CAP_ACTIVE, ID_CAP_WINDOW, ID_CAP_REGION, ID_CAP_FIXED, ID_CAP_CONTROL, ID_CAP_FREEHAND,
    ID_CAP_REPEAT,
    ID_OPT_CURSOR, ID_OPT_HIDE, ID_OPT_AUTOSAVE, ID_OPT_CLIPBOARD, ID_OPEN_FOLDER, ID_CHANGE_FOLDER,
    ID_COPY, ID_SAVEAS, ID_FULLSCREEN, ID_HELP, ID_HOME, ID_ABOUT,
    ID_REC_FULL, ID_REC_REGION, ID_REC_WINDOW, ID_REC_FIXED, ID_REC_STOP, ID_REC_PAUSE,
    ID_REC_MP4, ID_REC_GIF, ID_REC_CURSOR, ID_REC_CLICKS, ID_REC_COUNTDOWN, ID_REC_OPEN_FOLDER, ID_REC_CHANGE_FOLDER,
    ID_TRAY_SHOW, ID_EXIT, ID_OPT_TRAY_CLOSE, ID_OPT_AUTOSTART,
    ID_DELAY_BASE = 200,   // + index into kDelays
    ID_FIXED_BASE = 220,   // + index into kFixedSizes
    ID_FPS_BASE = 240,     // + index into kFps
};

static const int kDelays[] = { 0, 3, 5, 10 };
static const int kFps[] = { 10, 15, 24, 30, 60 };
static const SIZE kFixedSizes[] = { { 320, 240 }, { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1280, 720 }, { 1920, 1080 } };

enum class MediaKind { None, Image, Gif, Video };

struct Settings {
    int delaySec = 0;
    bool hideWindow = true;
    bool autoSave = true;
    bool copyClipboard = true;
    bool includeCursor = false;
    int fixedW = 640, fixedH = 480;
    std::wstring saveFolder;
    // Screen recording
    bool recGif = false;             // false = MP4
    int recFpsMp4 = 30, recFpsGif = 15;
    bool recCursor = true;
    bool recClicks = true;
    bool recCountdown = true;
    std::wstring recordFolder;
    // Tray
    bool trayOnClose = true;         // the close button hides to the tray instead of quitting
    bool trayHintShown = false;      // "still running in the tray" balloon was shown once
};

struct GifFrameInfo {
    UINT left = 0, top = 0, width = 0, height = 0;
    UINT delayMs = 100;
    UINT disposal = 0;
};

// ---------------------------------------------------------------------------
// Media Engine event sink: forwards events to the UI thread.
// ---------------------------------------------------------------------------
class EngineNotify : public IMFMediaEngineNotify {
public:
    EngineNotify(HWND hwnd, LONG_PTR gen) : hwnd_(hwnd), gen_(gen) {}
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFMediaEngineNotify)) {
            *ppv = static_cast<IMFMediaEngineNotify*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref_); }
    STDMETHODIMP_(ULONG) Release() override {
        LONG r = InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP EventNotify(DWORD event, DWORD_PTR, DWORD) override {
        PostMessageW(hwnd_, WM_APP_MEDIA, event, gen_);
        return S_OK;
    }
private:
    LONG ref_ = 1;
    HWND hwnd_;
    LONG_PTR gen_;
};

// ---------------------------------------------------------------------------
// Application state
// ---------------------------------------------------------------------------
struct App {
    HWND hwnd = nullptr;
    HWND videoWnd = nullptr;
    float dpi = 1.0f;

    ComPtr<ID2D1Factory1> d2d;
    ComPtr<IDWriteFactory> dwrite;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<ID2D1HwndRenderTarget> rt;
    ComPtr<ID2D1DeviceContext> dc;
    ComPtr<ID2D1SolidColorBrush> brush;
    ComPtr<IDWriteTextFormat> fontUi, fontCenter, fontTitle, fontBar;

    // Folder navigation
    std::vector<std::wstring> files;
    int fileIndex = -1;

    MediaKind kind = MediaKind::None;
    std::wstring errorText;
    bool showHelp = false;

    // Shared image view
    ComPtr<ID2D1Bitmap> bitmap;
    UINT imgW = 0, imgH = 0;
    bool fit = true;
    float scale = 1.0f, offX = 0, offY = 0;
    bool dragging = false;
    POINT dragStart{};
    float dragOffX = 0, dragOffY = 0;

    // Static image
    ComPtr<IWICBitmap> image;

    // GIF
    std::vector<BYTE> gifData;
    ComPtr<IWICStream> gifStream;
    ComPtr<IWICBitmapDecoder> gifDecoder;
    std::vector<GifFrameInfo> gifFrames;
    std::vector<uint32_t> canvas, prevCanvas;
    int gifIndex = -1;
    bool gifPaused = false;
    std::vector<UINT> gifStartMs;    // start time of each frame
    UINT gifTotalMs = 0;             // length of one loop
    ULONGLONG gifShownAt = 0;        // tick count when the current frame appeared
    // Composited canvas snapshots taken every gifKeyStep frames, so seeking backwards does
    // not have to recomposite from frame 0. Filled lazily as frames are first rendered.
    struct GifKey { std::vector<uint32_t> canvas, prev; bool valid = false; };
    std::vector<GifKey> gifKeys;
    int gifKeyStep = 1;
    bool bitmapDirty = false;

    // Video
    ComPtr<IMFMediaEngine> engine;
    LONG_PTR engineGen = 0;
    bool videoReady = false;
    DWORD vidW = 0, vidH = 0;
    bool seeking = false;
    bool muted = false;
    double volume = 0.8;

    // Fullscreen
    bool fullscreen = false;
    WINDOWPLACEMENT prevPlacement{ sizeof(WINDOWPLACEMENT) };

    // Capture
    Settings set;
    bool capturing = false;
    ComPtr<IWICBitmap> pendingCapture;  // new capture waiting for the "save the previous one?" answer
    bool unsaved = false;            // showing a capture that has not been saved to a file
    int modal = 0;                   // >0 while a dialog / menu / message box is open
    std::wstring pendingOpen;        // file forwarded by a second instance
    std::wstring recNotes;           // captures taken during a recording, reported when it ends
    capture::LastCapture lastCap;
    bool trayAdded = false;
    int trayRetries = 0;
    std::wstring pendingBalloon;     // shown once the tray icon exists
    ULONGLONG pendingSince = 0;
    bool fromTray = false;           // running a command of the tray menu
    HWND trayTarget = nullptr;       // window the user was working in when the tray menu was opened (may be null)
    HWND lastActive = nullptr;       // last normal window that was in the foreground
    std::wstring toast;
};

static App g;

// Marks a modal UI (dialog, message box, popup menu) as open; capture hotkeys are ignored meanwhile.
struct ModalScope {
    ModalScope() { ++g.modal; }
    ~ModalScope() { --g.modal; }
    ModalScope(const ModalScope&) = delete;
    ModalScope& operator=(const ModalScope&) = delete;
};

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
static std::wstring ToLower(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(towlower(c));
    return s;
}

static MediaKind KindFromPath(const std::wstring& path) {
    std::wstring ext = ToLower(fs::path(path).extension().wstring());
    static const wchar_t* images[] = { L".jpg", L".jpeg", L".jpe", L".jfif", L".png", L".bmp", L".dib",
        L".tif", L".tiff", L".ico", L".webp", L".heic", L".heif", L".avif", L".jxr", L".wdp", L".dds" };
    static const wchar_t* videos[] = { L".mp4", L".m4v", L".mov", L".wmv", L".avi", L".mkv", L".webm",
        L".mpg", L".mpeg", L".ts", L".m2ts", L".mts", L".3gp", L".3g2", L".asf" };
    if (ext == L".gif") return MediaKind::Gif;
    for (auto e : images) if (ext == e) return MediaKind::Image;
    for (auto e : videos) if (ext == e) return MediaKind::Video;
    return MediaKind::None;
}

static UINT ReadMetaUInt(IWICMetadataQueryReader* r, const wchar_t* name, UINT def) {
    if (!r) return def;
    PROPVARIANT v;
    PropVariantInit(&v);
    UINT out = def;
    if (SUCCEEDED(r->GetMetadataByName(name, &v))) {
        switch (v.vt) {
        case VT_UI1: out = v.bVal; break;
        case VT_UI2: out = v.uiVal; break;
        case VT_UI4: out = v.ulVal; break;
        case VT_I2: out = static_cast<UINT>(v.iVal); break;
        case VT_I4: out = static_cast<UINT>(v.lVal); break;
        default: break;
        }
    }
    PropVariantClear(&v);
    return out;
}

static bool ReadAllBytes(const std::wstring& path, std::vector<BYTE>& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart < (1LL << 31);
    if (ok) {
        out.resize(static_cast<size_t>(size.QuadPart));
        DWORD read = 0;
        ok = ReadFile(h, out.data(), static_cast<DWORD>(out.size()), &read, nullptr) && read == out.size();
    }
    CloseHandle(h);
    return ok;
}

static std::wstring FormatTime(double sec) {
    if (!std::isfinite(sec) || sec < 0) return L"--:--";
    long long s = static_cast<long long>(sec);
    wchar_t buf[32];
    if (s >= 3600) swprintf_s(buf, L"%lld:%02lld:%02lld", s / 3600, (s / 60) % 60, s % 60);
    else swprintf_s(buf, L"%02lld:%02lld", s / 60, s % 60);
    return buf;
}

static float BarHeight() { return 40.0f * g.dpi; }

// Videos and animated GIFs get a control bar (play/pause, progress) at the bottom.
static bool HasMediaBar() {
    return (g.kind == MediaKind::Video || g.kind == MediaKind::Gif) && g.errorText.empty();
}

static RECT ClientRect() {
    RECT rc{};
    GetClientRect(g.hwnd, &rc);
    return rc;
}

// Vertical centre of the image area (above the media bar, if any).
static float ViewCenterY() {
    RECT rc = ClientRect();
    return (rc.bottom - (HasMediaBar() ? BarHeight() : 0.0f)) / 2.0f;
}

static void Invalidate() { InvalidateRect(g.hwnd, nullptr, FALSE); }

// ---------------------------------------------------------------------------
// Title / view
// ---------------------------------------------------------------------------
static void UpdateTitle() {
    std::wstring t;
    if (g.unsaved && g.kind == MediaKind::Image) {
        t = L"캡처 (저장 안 됨)  " + std::to_wstring(g.imgW) + L"x" + std::to_wstring(g.imgH) + L"  " +
            std::to_wstring(static_cast<int>(std::lround(g.scale * 100))) + L"% - " + kAppName;
        SetWindowTextW(g.hwnd, t.c_str());
        return;
    }
    if (g.fileIndex >= 0 && g.fileIndex < static_cast<int>(g.files.size())) {
        t = fs::path(g.files[g.fileIndex]).filename().wstring();
        t += L"  (" + std::to_wstring(g.fileIndex + 1) + L"/" + std::to_wstring(g.files.size()) + L")";
        if ((g.kind == MediaKind::Image || g.kind == MediaKind::Gif) && g.imgW) {
            t += L"  " + std::to_wstring(g.imgW) + L"x" + std::to_wstring(g.imgH);
            t += L"  " + std::to_wstring(static_cast<int>(std::lround(g.scale * 100))) + L"%";
            if (g.kind == MediaKind::Gif) {
                if (g.gifPaused)  // frame number only while paused; it would go stale during playback
                    t += L"  [" + std::to_wstring(g.gifIndex + 1) + L"/" + std::to_wstring(g.gifFrames.size()) + L"]";
                else
                    t += L"  " + std::to_wstring(g.gifFrames.size()) + L" frames";
            }
        }
        t += L" - ";
    }
    t += kAppName;
    SetWindowTextW(g.hwnd, t.c_str());
}

static void FitView() {
    if (!g.imgW || !g.imgH) return;
    RECT rc = ClientRect();
    float vw = static_cast<float>(rc.right), vh = std::max(1.0f, rc.bottom - (HasMediaBar() ? BarHeight() : 0.0f));
    float s = std::min(vw / g.imgW, vh / g.imgH);
    if (s > 1.0f) s = 1.0f;  // don't upscale small images when fitting
    if (s <= 0) s = 1.0f;
    g.scale = s;
    g.offX = (vw - g.imgW * s) / 2;
    g.offY = (vh - g.imgH * s) / 2;
    g.fit = true;
}

static void ActualSize() {
    RECT rc = ClientRect();
    g.scale = 1.0f;
    g.offX = (rc.right - static_cast<float>(g.imgW)) / 2;
    g.offY = (rc.bottom - (HasMediaBar() ? BarHeight() : 0.0f) - static_cast<float>(g.imgH)) / 2;
    g.fit = false;
}

static void ZoomAt(float factor, float cx, float cy) {
    if (!g.imgW) return;
    float ns = std::clamp(g.scale * factor, 0.01f, 64.0f);
    g.offX = cx - (cx - g.offX) * ns / g.scale;
    g.offY = cy - (cy - g.offY) * ns / g.scale;
    g.scale = ns;
    g.fit = false;
    UpdateTitle();
    Invalidate();
}

// ---------------------------------------------------------------------------
// Static images (WIC)
// ---------------------------------------------------------------------------
static HRESULT ApplyTransform(ComPtr<IWICBitmap>& bmp, WICBitmapTransformOptions opt) {
    ComPtr<IWICBitmapFlipRotator> rot;
    HR(g.wic->CreateBitmapFlipRotator(&rot));
    HR(rot->Initialize(bmp.Get(), opt));
    ComPtr<IWICBitmap> out;
    HR(g.wic->CreateBitmapFromSource(rot.Get(), WICBitmapCacheOnLoad, &out));
    bmp = out;
    return S_OK;
}

static HRESULT LoadImageFile(const std::wstring& path) {
    ComPtr<IWICBitmapDecoder> dec;
    HR(g.wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec));
    ComPtr<IWICBitmapFrameDecode> frame;
    HR(dec->GetFrame(0, &frame));

    UINT orient = 1;
    ComPtr<IWICMetadataQueryReader> q;
    if (SUCCEEDED(frame->GetMetadataQueryReader(&q))) {
        orient = ReadMetaUInt(q.Get(), L"System.Photo.Orientation", 0);
        if (!orient) orient = ReadMetaUInt(q.Get(), L"/app1/ifd/{ushort=274}", 1);
    }

    ComPtr<IWICBitmapSource> src = frame;
    UINT w = 0, h = 0;
    HR(src->GetSize(&w, &h));
    const UINT maxDim = 16384;  // Direct2D texture limit on most GPUs
    if (w > maxDim || h > maxDim) {
        double s = static_cast<double>(maxDim) / std::max(w, h);
        ComPtr<IWICBitmapScaler> scaler;
        HR(g.wic->CreateBitmapScaler(&scaler));
        HR(scaler->Initialize(src.Get(), std::max(1u, static_cast<UINT>(w * s)), std::max(1u, static_cast<UINT>(h * s)),
            WICBitmapInterpolationModeFant));
        src = scaler;
    }

    ComPtr<IWICFormatConverter> conv;
    HR(g.wic->CreateFormatConverter(&conv));
    HR(conv->Initialize(src.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
        WICBitmapPaletteTypeMedianCut));
    ComPtr<IWICBitmap> bmp;
    HR(g.wic->CreateBitmapFromSource(conv.Get(), WICBitmapCacheOnLoad, &bmp));

    // EXIF orientation: rotate first, then mirror.
    switch (orient) {
    case 2: HR(ApplyTransform(bmp, WICBitmapTransformFlipHorizontal)); break;
    case 3: HR(ApplyTransform(bmp, WICBitmapTransformRotate180)); break;
    case 4: HR(ApplyTransform(bmp, WICBitmapTransformFlipVertical)); break;
    case 5: HR(ApplyTransform(bmp, WICBitmapTransformRotate90));
            HR(ApplyTransform(bmp, WICBitmapTransformFlipHorizontal)); break;
    case 6: HR(ApplyTransform(bmp, WICBitmapTransformRotate90)); break;
    case 7: HR(ApplyTransform(bmp, WICBitmapTransformRotate270));
            HR(ApplyTransform(bmp, WICBitmapTransformFlipHorizontal)); break;
    case 8: HR(ApplyTransform(bmp, WICBitmapTransformRotate270)); break;
    default: break;
    }

    HR(bmp->GetSize(&g.imgW, &g.imgH));
    g.image = bmp;
    return S_OK;
}

// ---------------------------------------------------------------------------
// Animated GIF (frames composited on the fly)
// ---------------------------------------------------------------------------
static HRESULT GifRenderFrame(int i) {
    const GifFrameInfo& f = g.gifFrames[i];
    if (f.disposal == 3) g.prevCanvas = g.canvas;

    ComPtr<IWICBitmapFrameDecode> frame;
    HR(g.gifDecoder->GetFrame(i, &frame));
    ComPtr<IWICFormatConverter> conv;
    HR(g.wic->CreateFormatConverter(&conv));
    HR(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
        WICBitmapPaletteTypeCustom));
    UINT fw = 0, fh = 0;
    HR(conv->GetSize(&fw, &fh));
    std::vector<uint32_t> px(static_cast<size_t>(fw) * fh);
    HR(conv->CopyPixels(nullptr, fw * 4, static_cast<UINT>(px.size() * 4), reinterpret_cast<BYTE*>(px.data())));

    const UINT W = g.imgW, H = g.imgH;
    for (UINT y = 0; y < fh; ++y) {
        UINT cy = f.top + y;
        if (cy >= H) break;
        for (UINT x = 0; x < fw; ++x) {
            UINT cx = f.left + x;
            if (cx >= W) break;
            uint32_t s = px[static_cast<size_t>(y) * fw + x];
            uint32_t a = s >> 24;
            if (a == 0) continue;
            uint32_t& d = g.canvas[static_cast<size_t>(cy) * W + cx];
            if (a == 255) { d = s; continue; }
            uint32_t inv = 255 - a, out = 0;
            for (int sh = 0; sh < 32; sh += 8) {
                uint32_t c = ((s >> sh) & 0xFF) + (((d >> sh) & 0xFF) * inv + 127) / 255;
                out |= std::min(c, 255u) << sh;
            }
            d = out;
        }
    }
    return S_OK;
}

static void GifDisposeCurrent() {
    if (g.gifIndex < 0) return;
    const GifFrameInfo& f = g.gifFrames[g.gifIndex];
    if (f.disposal == 2) {
        for (UINT y = f.top; y < std::min(f.top + f.height, g.imgH); ++y)
            for (UINT x = f.left; x < std::min(f.left + f.width, g.imgW); ++x)
                g.canvas[static_cast<size_t>(y) * g.imgW + x] = 0;
    } else if (f.disposal == 3 && g.prevCanvas.size() == g.canvas.size()) {
        g.canvas.swap(g.prevCanvas);
    }
}

static void GifGoto(int target) {
    int n = static_cast<int>(g.gifFrames.size());
    if (n == 0) return;
    target = ((target % n) + n) % n;
    if (target == g.gifIndex) return;

    // Start from the nearest snapshot at or before the target when that is closer than
    // continuing from the current frame (always the case when going backwards).
    const int step = std::max(1, g.gifKeyStep);
    for (int k = std::min(target / step, static_cast<int>(g.gifKeys.size()) - 1); k >= 0; --k) {
        const int keyFrame = k * step;
        if (keyFrame <= g.gifIndex && g.gifIndex <= target) break;  // current frame is closer
        const auto& key = g.gifKeys[k];
        if (!key.valid) continue;
        g.canvas = key.canvas;
        g.prevCanvas = key.prev;
        g.gifIndex = keyFrame;
        break;
    }
    if (target < g.gifIndex) {
        std::fill(g.canvas.begin(), g.canvas.end(), 0u);
        g.gifIndex = -1;
    }
    while (g.gifIndex < target) {
        GifDisposeCurrent();
        ++g.gifIndex;
        GifRenderFrame(g.gifIndex);
        if (g.gifIndex % step == 0) {
            auto& key = g.gifKeys[g.gifIndex / step];
            if (!key.valid) {
                key.canvas = g.canvas;
                if (g.gifFrames[g.gifIndex].disposal == 3) key.prev = g.prevCanvas;
                key.valid = true;
            }
        }
    }
    g.bitmapDirty = true;
    g.gifShownAt = GetTickCount64();
}

// Playback position within the loop, interpolated inside the current frame while playing.
static double GifPositionMs() {
    if (g.gifIndex < 0 || g.gifIndex >= static_cast<int>(g.gifStartMs.size())) return 0;
    double pos = g.gifStartMs[g.gifIndex];
    if (!g.gifPaused && !g.seeking)
        pos += std::min<double>(static_cast<double>(GetTickCount64() - g.gifShownAt), g.gifFrames[g.gifIndex].delayMs);
    return pos;
}

// Frame showing at `ms` from the start of the loop.
static int GifFrameAt(double ms) {
    auto it = std::upper_bound(g.gifStartMs.begin(), g.gifStartMs.end(), static_cast<UINT>(std::max(0.0, ms)));
    return std::max(0, static_cast<int>(it - g.gifStartMs.begin()) - 1);
}

static void GifScheduleNext() {
    if (g.kind != MediaKind::Gif || g.gifPaused || g.seeking || g.gifIndex < 0) return;
    SetTimer(g.hwnd, TIMER_GIF, g.gifFrames[g.gifIndex].delayMs, nullptr);
}

// Returns S_FALSE when the GIF has a single frame (caller loads it as a still image).
static HRESULT LoadGif(const std::wstring& path) {
    if (!ReadAllBytes(path, g.gifData)) return HRESULT_FROM_WIN32(GetLastError());
    HR(g.wic->CreateStream(&g.gifStream));
    HR(g.gifStream->InitializeFromMemory(g.gifData.data(), static_cast<DWORD>(g.gifData.size())));
    HR(g.wic->CreateDecoderFromStream(g.gifStream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &g.gifDecoder));

    UINT n = 0;
    HR(g.gifDecoder->GetFrameCount(&n));
    if (n <= 1) return S_FALSE;

    ComPtr<IWICMetadataQueryReader> gq;
    g.gifDecoder->GetMetadataQueryReader(&gq);
    UINT W = ReadMetaUInt(gq.Get(), L"/logscrdesc/Width", 0);
    UINT H = ReadMetaUInt(gq.Get(), L"/logscrdesc/Height", 0);

    g.gifFrames.clear();
    for (UINT i = 0; i < n; ++i) {
        ComPtr<IWICBitmapFrameDecode> frame;
        HR(g.gifDecoder->GetFrame(i, &frame));
        ComPtr<IWICMetadataQueryReader> q;
        frame->GetMetadataQueryReader(&q);
        GifFrameInfo f;
        frame->GetSize(&f.width, &f.height);
        f.left = ReadMetaUInt(q.Get(), L"/imgdesc/Left", 0);
        f.top = ReadMetaUInt(q.Get(), L"/imgdesc/Top", 0);
        UINT delay = ReadMetaUInt(q.Get(), L"/grctlext/Delay", 10);  // 1/100 s
        f.delayMs = (delay <= 1) ? 100 : delay * 10;                  // browsers treat 0/1 as 100 ms
        f.disposal = ReadMetaUInt(q.Get(), L"/grctlext/Disposal", 0);
        W = std::max(W, f.left + f.width);
        H = std::max(H, f.top + f.height);
        g.gifFrames.push_back(f);
    }
    if (!W || !H) return E_FAIL;

    g.gifStartMs.clear();
    g.gifTotalMs = 0;
    for (const auto& f : g.gifFrames) {
        g.gifStartMs.push_back(g.gifTotalMs);
        g.gifTotalMs += f.delayMs;
    }

    g.imgW = W;
    g.imgH = H;
    g.canvas.assign(static_cast<size_t>(W) * H, 0u);
    {
        // Keep snapshots within ~128 MB, and at least 8 frames apart.
        const unsigned long long frameBytes = 4ull * W * H, budget = 128ull << 20;
        const unsigned long long need = (static_cast<unsigned long long>(n) * frameBytes + budget - 1) / budget;
        g.gifKeyStep = static_cast<int>(std::min<unsigned long long>(std::max<unsigned long long>(8, need), n));
        g.gifKeys.clear();
        g.gifKeys.resize((n + g.gifKeyStep - 1) / g.gifKeyStep);
    }
    g.gifIndex = -1;
    g.gifPaused = false;
    GifGoto(0);
    GifScheduleNext();
    SetTimer(g.hwnd, TIMER_VIDEO_UI, 100, nullptr);  // progress bar refresh
    return S_OK;
}

// ---------------------------------------------------------------------------
// Video (Media Foundation Media Engine, rendering into a child window)
// ---------------------------------------------------------------------------
static void ApplyVolume() {
    if (g.engine) g.engine->SetVolume(g.muted ? 0.0 : g.volume);
}

static void LayoutVideo() {
    if (g.kind != MediaKind::Video || !g.videoReady || !g.vidW || !g.vidH) {
        ShowWindow(g.videoWnd, SW_HIDE);
        return;
    }
    RECT rc = ClientRect();
    float vw = static_cast<float>(rc.right);
    float vh = std::max(1.0f, rc.bottom - BarHeight());
    float s = std::min(vw / g.vidW, vh / g.vidH);
    int w = std::max(1, static_cast<int>(std::lround(g.vidW * s)));
    int h = std::max(1, static_cast<int>(std::lround(g.vidH * s)));
    int x = static_cast<int>((vw - w) / 2), y = static_cast<int>((vh - h) / 2);
    SetWindowPos(g.videoWnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);

    ComPtr<IMFMediaEngineEx> ex;
    if (g.engine && SUCCEEDED(g.engine.As(&ex))) {
        RECT dst{ 0, 0, w, h };
        MFARGB border{ 0, 0, 0, 255 };
        ex->UpdateVideoStream(nullptr, &dst, &border);
    }
}

static HRESULT LoadVideo(const std::wstring& path) {
    ComPtr<IMFMediaEngineClassFactory> factory;
    HR(CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)));

    ++g.engineGen;
    ComPtr<EngineNotify> notify;
    notify.Attach(new EngineNotify(g.hwnd, g.engineGen));

    ComPtr<IMFAttributes> attr;
    HR(MFCreateAttributes(&attr, 3));
    HR(attr->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, notify.Get()));
    HR(attr->SetUINT64(MF_MEDIA_ENGINE_PLAYBACK_HWND, reinterpret_cast<UINT64>(g.videoWnd)));
    HR(attr->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM));
    HR(factory->CreateInstance(0, attr.Get(), &g.engine));

    ApplyVolume();
    g.engine->SetAutoPlay(TRUE);
    BSTR src = SysAllocString(path.c_str());
    HRESULT hr = g.engine->SetSource(src);
    SysFreeString(src);
    HR(hr);
    SetTimer(g.hwnd, TIMER_VIDEO_UI, 250, nullptr);
    return S_OK;
}

static void TogglePlay() {
    if (g.kind == MediaKind::Gif) {
        g.gifPaused = !g.gifPaused;
        if (g.gifPaused) {
            KillTimer(g.hwnd, TIMER_GIF);
        } else {
            g.gifShownAt = GetTickCount64();  // resume from the start of the shown frame
            GifScheduleNext();
        }
        UpdateTitle();
        Invalidate();
    } else if (g.kind == MediaKind::Video && g.engine) {
        if (g.engine->IsPaused() || g.engine->IsEnded()) {
            if (g.engine->IsEnded()) g.engine->SetCurrentTime(0);
            g.engine->Play();
        } else {
            g.engine->Pause();
        }
        Invalidate();
    }
}

static void SeekBy(double delta) {
    if (!g.engine) return;
    double dur = g.engine->GetDuration();
    double t = g.engine->GetCurrentTime() + delta;
    if (std::isfinite(dur)) t = std::min(t, dur);
    g.engine->SetCurrentTime(std::max(0.0, t));
    Invalidate();
}

// Track geometry of the video control bar (shared by drawing and hit-testing).
static void TrackRange(float& x0, float& x1) {
    RECT rc = ClientRect();
    float H = BarHeight();
    x0 = H + 6 * g.dpi;
    x1 = rc.right - 210 * g.dpi;
    if (x1 < x0 + 40 * g.dpi) x1 = x0 + 40 * g.dpi;
}

static void SeekToX(int x) {
    if (g.kind == MediaKind::Gif) {
        if (g.gifTotalMs == 0) return;
        float x0, x1;
        TrackRange(x0, x1);
        double r = std::clamp((x - x0) / (x1 - x0), 0.0f, 1.0f);
        int target = std::min(GifFrameAt(r * g.gifTotalMs), static_cast<int>(g.gifFrames.size()) - 1);
        if (target == g.gifIndex) return;  // still on the same frame: nothing to redraw
        GifGoto(target);
        UpdateTitle();
        Invalidate();
        return;
    }
    if (!g.engine) return;
    double dur = g.engine->GetDuration();
    if (!std::isfinite(dur) || dur <= 0) return;
    float x0, x1;
    TrackRange(x0, x1);
    double r = std::clamp((x - x0) / (x1 - x0), 0.0f, 1.0f);
    g.engine->SetCurrentTime(r * dur);
    Invalidate();
}

// ---------------------------------------------------------------------------
// Loading / navigation
// ---------------------------------------------------------------------------
static void CloseMedia() {
    KillTimer(g.hwnd, TIMER_GIF);
    KillTimer(g.hwnd, TIMER_VIDEO_UI);
    if (g.engine) {
        g.engine->Shutdown();
        g.engine.Reset();
    }
    ShowWindow(g.videoWnd, SW_HIDE);
    g.videoReady = false;
    g.vidW = g.vidH = 0;
    g.seeking = false;

    g.bitmap.Reset();
    g.image.Reset();
    g.gifDecoder.Reset();
    g.gifStream.Reset();
    g.gifData.clear();
    g.gifFrames.clear();
    g.canvas.clear();
    g.prevCanvas.clear();
    g.gifIndex = -1;
    g.gifStartMs.clear();
    g.gifTotalMs = 0;
    g.gifKeys.clear();
    g.gifKeyStep = 1;
    g.imgW = g.imgH = 0;
    g.dragging = false;
    g.kind = MediaKind::None;
    g.errorText.clear();
    g.unsaved = false;
}

static void LoadCurrent() {
    CloseMedia();
    if (g.fileIndex < 0 || g.fileIndex >= static_cast<int>(g.files.size())) return;
    const std::wstring& path = g.files[g.fileIndex];
    MediaKind kind = KindFromPath(path);
    HRESULT hr = E_FAIL;
    g.kind = kind;
    switch (kind) {
    case MediaKind::Image:
        hr = LoadImageFile(path);
        break;
    case MediaKind::Gif:
        hr = LoadGif(path);
        if (hr == S_FALSE || FAILED(hr)) {  // single frame (or odd file): show as still image
            CloseMedia();
            g.kind = MediaKind::Image;
            hr = LoadImageFile(path);
        }
        break;
    case MediaKind::Video:
        hr = LoadVideo(path);
        break;
    default:
        break;
    }
    if (FAILED(hr)) {
        CloseMedia();
        g.kind = kind;
        wchar_t buf[64];
        swprintf_s(buf, L" (0x%08X)", static_cast<unsigned>(hr));
        g.errorText = L"파일을 열 수 없습니다" + std::wstring(buf) + L"\n" + fs::path(path).filename().wstring();
    } else if (g.kind == MediaKind::Image || g.kind == MediaKind::Gif) {
        FitView();
    }
    UpdateTitle();
    Invalidate();
}

static void BuildFileList(const std::wstring& input) {
    g.files.clear();
    g.fileIndex = -1;
    std::error_code ec;
    fs::path p = fs::absolute(fs::path(input), ec);
    if (ec) p = fs::path(input);
    try {
        for (auto& e : fs::directory_iterator(p.parent_path(), fs::directory_options::skip_permission_denied, ec)) {
            std::error_code ec2;
            if (!e.is_regular_file(ec2)) continue;
            if (KindFromPath(e.path().wstring()) != MediaKind::None) g.files.push_back(e.path().wstring());
        }
    } catch (...) {
    }
    std::sort(g.files.begin(), g.files.end(), [](const std::wstring& a, const std::wstring& b) {
        return StrCmpLogicalW(fs::path(a).filename().c_str(), fs::path(b).filename().c_str()) < 0;
    });
    for (size_t i = 0; i < g.files.size(); ++i) {
        if (_wcsicmp(g.files[i].c_str(), p.wstring().c_str()) == 0) {
            g.fileIndex = static_cast<int>(i);
            break;
        }
    }
    if (g.fileIndex < 0) {  // unknown extension or listing failed: still try to open it
        g.files.insert(g.files.begin(), p.wstring());
        g.fileIndex = 0;
    }
}

static bool ResolveUnsaved();

static void OpenPath(const std::wstring& path) {
    if (!ResolveUnsaved()) return;
    BuildFileList(path);
    LoadCurrent();
}

static void Navigate(int delta) {
    int n = static_cast<int>(g.files.size());
    if (n == 0) return;
    g.fileIndex = ((g.fileIndex + delta) % n + n) % n;
    LoadCurrent();
}

static void NavigateTo(int index) {
    if (g.files.empty()) return;
    g.fileIndex = std::clamp(index, 0, static_cast<int>(g.files.size()) - 1);
    LoadCurrent();
}

static void ShowOpenDialog() {
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return;
    COMDLG_FILTERSPEC filters[] = {
        { L"지원되는 모든 파일", L"*.jpg;*.jpeg;*.jpe;*.jfif;*.png;*.bmp;*.dib;*.gif;*.tif;*.tiff;*.ico;*.webp;*.heic;*.heif;*.avif;*.jxr;*.wdp;*.dds;"
                                L"*.mp4;*.m4v;*.mov;*.wmv;*.avi;*.mkv;*.webm;*.mpg;*.mpeg;*.ts;*.m2ts;*.mts;*.3gp;*.3g2;*.asf" },
        { L"이미지", L"*.jpg;*.jpeg;*.jpe;*.jfif;*.png;*.bmp;*.dib;*.tif;*.tiff;*.ico;*.webp;*.heic;*.heif;*.avif;*.jxr;*.wdp;*.dds" },
        { L"GIF", L"*.gif" },
        { L"동영상", L"*.mp4;*.m4v;*.mov;*.wmv;*.avi;*.mkv;*.webm;*.mpg;*.mpeg;*.ts;*.m2ts;*.mts;*.3gp;*.3g2;*.asf" },
        { L"모든 파일", L"*.*" },
    };
    dlg->SetFileTypes(ARRAYSIZE(filters), filters);
    dlg->SetTitle(L"BeetleView - 파일 열기");
    ModalScope modal;
    if (FAILED(dlg->Show(g.hwnd))) return;
    ComPtr<IShellItem> item;
    if (FAILED(dlg->GetResult(&item))) return;
    PWSTR p = nullptr;
    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
        OpenPath(p);
        CoTaskMemFree(p);
    }
}

static void ToggleFullscreen() {
    DWORD style = GetWindowLongW(g.hwnd, GWL_STYLE);
    if (!g.fullscreen) {
        MONITORINFO mi{ sizeof(mi) };
        if (GetWindowPlacement(g.hwnd, &g.prevPlacement) &&
            GetMonitorInfoW(MonitorFromWindow(g.hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) {
            SetWindowLongW(g.hwnd, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
            SetWindowPos(g.hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            g.fullscreen = true;
        }
    } else {
        SetWindowLongW(g.hwnd, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(g.hwnd, &g.prevPlacement);
        SetWindowPos(g.hwnd, nullptr, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        g.fullscreen = false;
    }
}

// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------
static HRESULT CreateFonts() {
    g.fontUi.Reset(); g.fontCenter.Reset(); g.fontTitle.Reset(); g.fontBar.Reset();
    const wchar_t* face = L"Malgun Gothic";
    HR(g.dwrite->CreateTextFormat(face, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 14.0f * g.dpi, L"ko-kr", &g.fontUi));
    HR(g.dwrite->CreateTextFormat(face, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 15.0f * g.dpi, L"ko-kr", &g.fontCenter));
    g.fontCenter->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    g.fontCenter->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    HR(g.dwrite->CreateTextFormat(face, nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 34.0f * g.dpi, L"ko-kr", &g.fontTitle));
    g.fontTitle->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    HR(g.dwrite->CreateTextFormat(face, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 13.0f * g.dpi, L"ko-kr", &g.fontBar));
    g.fontBar->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    g.fontBar->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    return S_OK;
}

static HRESULT CreateDeviceResources() {
    if (g.rt) return S_OK;
    RECT rc = ClientRect();
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties();
    props.dpiX = props.dpiY = 96.0f;  // work in physical pixels
    HR(g.d2d->CreateHwndRenderTarget(props,
        D2D1::HwndRenderTargetProperties(g.hwnd, D2D1::SizeU(std::max<LONG>(1, rc.right), std::max<LONG>(1, rc.bottom))),
        &g.rt));
    g.rt.As(&g.dc);
    HR(g.rt->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &g.brush));
    g.bitmapDirty = true;
    return S_OK;
}

static void DiscardDeviceResources() {
    g.bitmap.Reset();
    g.brush.Reset();
    g.dc.Reset();
    g.rt.Reset();
}

static void EnsureBitmap() {
    if (g.kind == MediaKind::Image && g.image && !g.bitmap) {
        g.rt->CreateBitmapFromWicBitmap(g.image.Get(), nullptr, &g.bitmap);
    } else if (g.kind == MediaKind::Gif && !g.canvas.empty()) {
        if (!g.bitmap) {
            D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
            g.rt->CreateBitmap(D2D1::SizeU(g.imgW, g.imgH), g.canvas.data(), g.imgW * 4, bp, &g.bitmap);
            g.bitmapDirty = false;
        } else if (g.bitmapDirty) {
            g.bitmap->CopyFromMemory(nullptr, g.canvas.data(), g.imgW * 4);
            g.bitmapDirty = false;
        }
    }
}

static void DrawLabel(const std::wstring& s, IDWriteTextFormat* fmt, D2D1_RECT_F r, D2D1::ColorF color) {
    g.brush->SetColor(color);
    g.rt->DrawTextW(s.c_str(), static_cast<UINT32>(s.size()), fmt, r, g.brush.Get());
}

static void FillBox(D2D1_RECT_F r, D2D1::ColorF color) {
    g.brush->SetColor(color);
    g.rt->FillRectangle(r, g.brush.Get());
}

static const wchar_t* kHelpText =
    L"열기  Ctrl+O  ·  파일을 창에 끌어다 놓기\n"
    L"이전 / 다음 파일  ← / →   (동영상: PgUp / PgDn)\n"
    L"처음 / 마지막 파일  Home / End\n"
    L"확대 / 축소  마우스 휠  ·  + / -\n"
    L"창에 맞춤  0   ·   원본 크기  1   ·   이동  드래그\n"
    L"재생 / 일시정지  Space  (GIF · 동영상)\n"
    L"GIF 프레임 이동  ,  /  .   ·   위치 이동  아래 진행 바 클릭 · 드래그\n"
    L"동영상 탐색  ← / → (5초)  ·  볼륨  ↑ / ↓ · 휠  ·  음소거  M\n"
    L"전체 화면  F · 더블클릭  ·  나가기  Esc\n"
    L"화면 캡처  PrtSc 전체 · Alt+PrtSc 활성 창 · Shift+PrtSc 영역\n"
    L"화면 녹화  Ctrl+R 영역 녹화  ·  녹화 중: F9 중지 · Shift+F9 일시정지\n"
    L"창을 닫아도 트레이에 남아 캡처 단축키 동작  ·  종료  트레이 아이콘 우클릭 → 종료\n"
    L"클립보드 복사  Ctrl+C  ·  저장  Ctrl+S  ·  처음 화면  Ctrl+N  ·  메뉴  우클릭\n"
    L"도움말  F1";

static void DrawImage() {
    if (!g.bitmap) return;
    D2D1_RECT_F dst = D2D1::RectF(g.offX, g.offY, g.offX + g.imgW * g.scale, g.offY + g.imgH * g.scale);
    bool pixelated = g.scale >= 2.0f;
    if (g.dc) {
        g.dc->DrawBitmap(g.bitmap.Get(), &dst, 1.0f,
            pixelated ? D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC,
            nullptr, nullptr);
    } else {
        g.rt->DrawBitmap(g.bitmap.Get(), dst, 1.0f,
            pixelated ? D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }
    if (g.kind == MediaKind::Gif && g.gifPaused) {
        RECT rc = ClientRect();
        D2D1_RECT_F r = D2D1::RectF(rc.right - 120 * g.dpi, 10 * g.dpi, rc.right - 10 * g.dpi, 40 * g.dpi);
        g.brush->SetColor(D2D1::ColorF(0, 0, 0, 0.6f));
        g.rt->FillRoundedRectangle(D2D1::RoundedRect(r, 6 * g.dpi, 6 * g.dpi), g.brush.Get());
        DrawLabel(L"일시정지", g.fontCenter.Get(), r, D2D1::ColorF(D2D1::ColorF::White));
    }
}

static void DrawMediaBar() {
    RECT rc = ClientRect();
    float H = BarHeight();
    float top = rc.bottom - H;
    FillBox(D2D1::RectF(0, top, static_cast<float>(rc.right), static_cast<float>(rc.bottom)), D2D1::ColorF(0x202020));
    const bool gif = g.kind == MediaKind::Gif;
    if (!gif && !g.engine) return;
    if (gif && g.gifFrames.empty()) return;

    // Play / pause glyph
    float cx = H / 2, cy = top + H / 2, s = H * 0.25f;
    g.brush->SetColor(D2D1::ColorF(0xEEEEEE));
    const bool stopped = gif ? g.gifPaused : (g.engine->IsPaused() || g.engine->IsEnded());
    if (stopped) {
        ComPtr<ID2D1PathGeometry> geo;
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(g.d2d->CreatePathGeometry(&geo)) && SUCCEEDED(geo->Open(&sink))) {
            sink->BeginFigure(D2D1::Point2F(cx - s * 0.6f, cy - s), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLine(D2D1::Point2F(cx - s * 0.6f, cy + s));
            sink->AddLine(D2D1::Point2F(cx + s, cy));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
            g.rt->FillGeometry(geo.Get(), g.brush.Get());
        }
    } else {
        g.rt->FillRectangle(D2D1::RectF(cx - s * 0.7f, cy - s, cx - s * 0.2f, cy + s), g.brush.Get());
        g.rt->FillRectangle(D2D1::RectF(cx + s * 0.2f, cy - s, cx + s * 0.7f, cy + s), g.brush.Get());
    }

    // Progress track
    double cur = gif ? GifPositionMs() / 1000.0 : g.engine->GetCurrentTime();
    double dur = gif ? g.gifTotalMs / 1000.0 : g.engine->GetDuration();
    float x0, x1;
    TrackRange(x0, x1);
    float th = 4 * g.dpi;
    FillBox(D2D1::RectF(x0, cy - th / 2, x1, cy + th / 2), D2D1::ColorF(0x555555));
    if (std::isfinite(dur) && dur > 0) {
        float r = static_cast<float>(std::clamp(cur / dur, 0.0, 1.0));
        float xp = x0 + (x1 - x0) * r;
        FillBox(D2D1::RectF(x0, cy - th / 2, xp, cy + th / 2), D2D1::ColorF(0x3FB950));
        g.brush->SetColor(D2D1::ColorF(0xFFFFFF));
        g.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(xp, cy), 6 * g.dpi, 6 * g.dpi), g.brush.Get());
    }

    // Time + volume (video) or frame number (GIF)
    std::wstring t = FormatTime(cur) + L" / " + FormatTime(dur) + L"    ";
    if (gif && dur < 60) {  // short animations: whole seconds would always read 00:00
        wchar_t buf[48];
        swprintf_s(buf, L"%.1f / %.1f초    ", cur, dur);
        t = buf;
    }
    if (gif)
        t += L"프레임 " + std::to_wstring(g.gifIndex + 1) + L" / " + std::to_wstring(g.gifFrames.size());
    else
        t += g.muted ? L"음소거" : (L"볼륨 " + std::to_wstring(static_cast<int>(std::lround(g.volume * 100))) + L"%");
    DrawLabel(t, g.fontBar.Get(), D2D1::RectF(x1 + 10 * g.dpi, top, rc.right - 12 * g.dpi, static_cast<float>(rc.bottom)),
        D2D1::ColorF(0xDDDDDD));
}

static void DrawWelcome() {
    RECT rc = ClientRect();
    float w = static_cast<float>(rc.right), h = static_cast<float>(rc.bottom);
    float top = h / 2 - 190 * g.dpi;
    DrawLabel(L"BeetleView", g.fontTitle.Get(), D2D1::RectF(0, top, w, top + 50 * g.dpi), D2D1::ColorF(0x3FB950));
    DrawLabel(L"이미지 · GIF · 동영상 뷰어 · 화면 캡처     v" BEETLEVIEW_VERSION_WSTRING, g.fontCenter.Get(),
        D2D1::RectF(0, top + 50 * g.dpi, w, top + 80 * g.dpi), D2D1::ColorF(0xAAAAAA));
    DrawLabel(kHelpText, g.fontCenter.Get(), D2D1::RectF(0, top + 90 * g.dpi, w, top + 380 * g.dpi), D2D1::ColorF(0xCCCCCC));
}

static void DrawHelpOverlay() {
    RECT rc = ClientRect();
    float w = static_cast<float>(rc.right), h = static_cast<float>(rc.bottom);
    float pw = std::min(w - 20 * g.dpi, 560 * g.dpi), ph = std::min(h - 20 * g.dpi, 300 * g.dpi);
    D2D1_RECT_F r = D2D1::RectF((w - pw) / 2, (h - ph) / 2, (w + pw) / 2, (h + ph) / 2);
    g.brush->SetColor(D2D1::ColorF(0, 0, 0, 0.8f));
    g.rt->FillRoundedRectangle(D2D1::RoundedRect(r, 10 * g.dpi, 10 * g.dpi), g.brush.Get());
    DrawLabel(kHelpText, g.fontCenter.Get(), r, D2D1::ColorF(0xEEEEEE));
}

// ---------------------------------------------------------------------------
// Settings (HKCU\Software\BeetleView)
// ---------------------------------------------------------------------------
static const wchar_t* kRegKey = L"Software\\BeetleView";

static DWORD RegReadDword(const wchar_t* name, DWORD def) {
    DWORD v = 0, size = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, kRegKey, name, RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS) return v;
    return def;
}

static std::wstring RegReadString(const wchar_t* name) {
    DWORD size = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kRegKey, name, RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS ||
        size < sizeof(wchar_t))
        return {};
    std::wstring s(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, kRegKey, name, RRF_RT_REG_SZ, nullptr, s.data(), &size) != ERROR_SUCCESS) return {};
    s.resize(wcslen(s.c_str()));
    return s;
}

static void RegWriteDword(const wchar_t* name, DWORD v) {
    RegSetKeyValueW(HKEY_CURRENT_USER, kRegKey, name, REG_DWORD, &v, sizeof(v));
}

static void RegWriteString(const wchar_t* name, const std::wstring& s) {
    RegSetKeyValueW(HKEY_CURRENT_USER, kRegKey, name, REG_SZ, s.c_str(), static_cast<DWORD>((s.size() + 1) * sizeof(wchar_t)));
}

static std::wstring DefaultCaptureFolder() {
    std::wstring dir;
    PWSTR p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &p))) dir = p;
    CoTaskMemFree(p);
    if (dir.empty()) dir = L".";
    return dir + L"\\BeetleView";
}

static std::wstring DefaultRecordFolder() {
    std::wstring dir;
    PWSTR p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &p))) dir = p;
    CoTaskMemFree(p);
    if (dir.empty()) return DefaultCaptureFolder();
    return dir + L"\\BeetleView";
}

static bool ValidFps(int v) {
    return std::find(std::begin(kFps), std::end(kFps), v) != std::end(kFps);
}

static void LoadSettings() {
    Settings& s = g.set;
    s.delaySec = std::clamp(static_cast<int>(RegReadDword(L"CaptureDelay", 0)), 0, 60);
    s.hideWindow = RegReadDword(L"HideBeforeCapture", 1) != 0;
    s.autoSave = RegReadDword(L"AutoSave", 1) != 0;
    s.copyClipboard = RegReadDword(L"CopyToClipboard", 1) != 0;
    s.includeCursor = RegReadDword(L"IncludeCursor", 0) != 0;
    s.fixedW = std::clamp(static_cast<int>(RegReadDword(L"FixedWidth", 640)), 16, 16384);
    s.fixedH = std::clamp(static_cast<int>(RegReadDword(L"FixedHeight", 480)), 16, 16384);
    s.saveFolder = RegReadString(L"SaveFolder");
    if (s.saveFolder.empty()) s.saveFolder = DefaultCaptureFolder();
    s.recGif = RegReadDword(L"RecordFormat", 0) == 1;
    s.recFpsMp4 = static_cast<int>(RegReadDword(L"RecordFpsMp4", 30));
    if (!ValidFps(s.recFpsMp4)) s.recFpsMp4 = 30;
    s.recFpsGif = static_cast<int>(RegReadDword(L"RecordFpsGif", 15));
    if (!ValidFps(s.recFpsGif) || s.recFpsGif > recorder::kMaxGifFps) s.recFpsGif = 15;
    s.recCursor = RegReadDword(L"RecordCursor", 1) != 0;
    s.recClicks = RegReadDword(L"RecordClicks", 1) != 0;
    s.recCountdown = RegReadDword(L"RecordCountdown", 1) != 0;
    s.trayOnClose = RegReadDword(L"TrayOnClose", 1) != 0;
    s.trayHintShown = RegReadDword(L"TrayHintShown", 0) != 0;
    s.recordFolder = RegReadString(L"RecordFolder");
    if (s.recordFolder.empty()) s.recordFolder = DefaultRecordFolder();
}

static void SaveSettings() {
    const Settings& s = g.set;
    RegWriteDword(L"CaptureDelay", static_cast<DWORD>(s.delaySec));
    RegWriteDword(L"HideBeforeCapture", s.hideWindow);
    RegWriteDword(L"AutoSave", s.autoSave);
    RegWriteDword(L"CopyToClipboard", s.copyClipboard);
    RegWriteDword(L"IncludeCursor", s.includeCursor);
    RegWriteDword(L"FixedWidth", static_cast<DWORD>(s.fixedW));
    RegWriteDword(L"FixedHeight", static_cast<DWORD>(s.fixedH));
    RegWriteString(L"SaveFolder", s.saveFolder);
    RegWriteDword(L"RecordFormat", s.recGif ? 1 : 0);
    RegWriteDword(L"RecordFpsMp4", static_cast<DWORD>(s.recFpsMp4));
    RegWriteDword(L"RecordFpsGif", static_cast<DWORD>(s.recFpsGif));
    RegWriteDword(L"RecordCursor", s.recCursor);
    RegWriteDword(L"RecordClicks", s.recClicks);
    RegWriteDword(L"RecordCountdown", s.recCountdown);
    RegWriteString(L"RecordFolder", s.recordFolder);
    RegWriteDword(L"TrayOnClose", s.trayOnClose);
    RegWriteDword(L"TrayHintShown", s.trayHintShown);
}

// ---------------------------------------------------------------------------
// Notification-area (tray) icon and "start with Windows"
// ---------------------------------------------------------------------------
// App icon at exactly `px` pixels (the .ico has frames for the usual DPI scales). Free with DestroyIcon.
static HICON LoadAppIcon(int px) {
    return static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, px, px, LR_DEFAULTCOLOR));
}

// Small icon for the DPI of the monitor the taskbar is on.
static HICON LoadTrayIcon() {
    HWND bar = FindWindowW(L"Shell_TrayWnd", nullptr);
    const UINT dpi = bar ? GetDpiForWindow(bar) : 0;
    return LoadAppIcon(GetSystemMetricsForDpi(SM_CXSMICON, dpi ? dpi : GetDpiForSystem()));
}

static void TrayBalloon(const std::wstring& text);

static void TrayAdd() {
    NOTIFYICONDATAW nid{ sizeof(nid) };
    nid.hWnd = g.hwnd;
    nid.uID = kTrayId;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = WM_APP_TRAY;
    nid.hIcon = LoadTrayIcon();
    wcscpy_s(nid.szTip, L"BeetleView - 캡처 단축키 대기 중");
    // NIM_ADD can time out although the icon was added; NIM_MODIFY tells.
    const ULONGLONG t0 = GetTickCount64();
    SetLastError(ERROR_SUCCESS);
    g.trayAdded = Shell_NotifyIconW(NIM_ADD, &nid) ||
                  (GetLastError() == ERROR_TIMEOUT && Shell_NotifyIconW(NIM_MODIFY, &nid));
    if (g.trayAdded) {
        KillTimer(g.hwnd, TIMER_TRAY);
        g.trayRetries = 0;
        nid.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &nid);
        if (!g.pendingBalloon.empty()) {
            if (GetTickCount64() - g.pendingSince < 10 * 60 * 1000) TrayBalloon(g.pendingBalloon);  // else: stale
            g.pendingBalloon.clear();
        }
    } else {
        // The calls above block this thread while Explorer hangs: back off then.
        SetTimer(g.hwnd, TIMER_TRAY, GetTickCount64() - t0 > 500 ? 15000 : 2000, nullptr);
    }
    if (nid.hIcon) DestroyIcon(nid.hIcon);
}

// The display scale may have changed: reload the icon at the right size.
static void TrayRefreshIcon() {
    if (!g.trayAdded) return;
    NOTIFYICONDATAW nid{ sizeof(nid) };
    nid.hWnd = g.hwnd;
    nid.uID = kTrayId;
    nid.uFlags = NIF_ICON;
    nid.hIcon = LoadTrayIcon();
    if (!nid.hIcon) return;
    Shell_NotifyIconW(NIM_MODIFY, &nid);
    DestroyIcon(nid.hIcon);
}

static void TrayRemove() {
    KillTimer(g.hwnd, TIMER_TRAY);
    if (!g.trayAdded) return;
    NOTIFYICONDATAW nid{ sizeof(nid) };
    nid.hWnd = g.hwnd;
    nid.uID = kTrayId;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    g.trayAdded = false;
}

static void TrayBalloon(const std::wstring& text) {
    if (!g.trayAdded) {
        if (!g.pendingBalloon.empty()) g.pendingBalloon += L"\n";
        g.pendingBalloon += text;
        g.pendingSince = GetTickCount64();
        return;
    }
    NOTIFYICONDATAW nid{ sizeof(nid) };
    nid.hWnd = g.hwnd;
    nid.uID = kTrayId;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO | NIIF_RESPECT_QUIET_TIME;
    wcscpy_s(nid.szInfoTitle, kAppName);
    wcsncpy_s(nid.szInfo, text.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

static std::wstring ExePath() {
    std::wstring p(MAX_PATH, L'\0');
    for (;;) {
        DWORD n = GetModuleFileNameW(nullptr, p.data(), static_cast<DWORD>(p.size()));
        if (n < p.size()) { p.resize(n); return p; }
        p.resize(p.size() * 2);
    }
}

static bool HasRunEntry() {
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, kAppName, RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}

static bool WriteRunEntry() {
    const std::wstring cmd = L"\"" + ExePath() + L"\" " + kTrayArg;
    return RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, kAppName, REG_SZ, cmd.c_str(),
               static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

static bool DeleteRegValue(const wchar_t* key, const wchar_t* name) {
    const LSTATUS r = RegDeleteKeyValueW(HKEY_CURRENT_USER, key, name);
    return r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND;
}

// Registered, and not switched off in Task Manager / Settings (which set an odd first byte).
static bool AutostartEnabled() {
    if (!HasRunEntry()) return false;
    BYTE state[64]{};
    DWORD size = sizeof(state);
    return RegGetValueW(HKEY_CURRENT_USER, kStartupApprovedKey, kAppName, RRF_RT_REG_BINARY, nullptr, state, &size) != ERROR_SUCCESS ||
           size == 0 || (state[0] & 1) == 0;
}

// The user's choice in our menu; turning it on also lifts a block set in Task Manager.
static bool SetAutostart(bool on) {
    if (!on) return DeleteRegValue(kRunKey, kAppName);
    return DeleteRegValue(kStartupApprovedKey, kAppName) && WriteRunEntry();
}

static bool IsTrayStart(const wchar_t* arg) {
    return _wcsicmp(arg, kTrayArg) == 0 || _wcsicmp(arg, kRestartArg) == 0;
}

// Removes the "start with Windows" entry if it belongs to this exe (another copy may have its own).
// Leaves a note so that UninstallRollback can restore it.
static const wchar_t* kAutostartNote = L"AutostartRemoved";
static void UninstallCleanup() {
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kRegKey, kAutostartNote);
    wchar_t cmd[2048];
    DWORD size = sizeof(cmd);
    if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, kAppName, RRF_RT_REG_SZ, nullptr, cmd, &size) != ERROR_SUCCESS) return;
    const std::wstring own = L"\"" + ExePath() + L"\"";
    if (_wcsnicmp(cmd, own.c_str(), own.size()) != 0) return;
    RegWriteDword(kAutostartNote, 1);
    DeleteRegValue(kRunKey, kAppName);
}

static void UninstallRollback() {
    if (!RegReadDword(kAutostartNote, 0)) return;
    WriteRunEntry();
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kRegKey, kAutostartNote);
}

// True when running with a UAC-elevated token (false if UAC is off: there is no normal token to go back to).
static bool IsElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION_TYPE type = TokenElevationTypeDefault;
    DWORD size = 0;
    const bool ok = GetTokenInformation(token, TokenElevationType, &type, sizeof(type), &size) != FALSE;
    CloseHandle(token);
    return ok && type == TokenElevationTypeFull;
}

// Starts this exe in the tray as a child of Explorer, i.e. with the user's normal rights.
static bool RelaunchAsShellUser() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetShellWindow(), &pid);
    HANDLE shell = pid ? OpenProcess(PROCESS_CREATE_PROCESS, FALSE, pid) : nullptr;
    if (!shell) return false;
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<BYTE> buf(size);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buf.data());
    bool ok = false;
    if (InitializeProcThreadAttributeList(attrs, 1, 0, &size)) {
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof(si);
        si.lpAttributeList = attrs;
        PROCESS_INFORMATION pi{};
        const std::wstring exe = ExePath();
        std::wstring cmd = L"\"" + exe + L"\" " + kTrayArg;
        ok = UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_PARENT_PROCESS, &shell, sizeof(shell), nullptr, nullptr) &&
             CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                 &si.StartupInfo, &pi);
        if (ok) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        DeleteProcThreadAttributeList(attrs);
    }
    CloseHandle(shell);
    return ok;
}

// ---------------------------------------------------------------------------
// Toast notification (bottom of the window)
// ---------------------------------------------------------------------------
// Message for the user: a toast in the window, or a tray balloon while the window is hidden / minimised.
static void ShowToast(const std::wstring& text) {
    if (!IsWindowVisible(g.hwnd) || IsIconic(g.hwnd)) {
        TrayBalloon(text);
        return;
    }
    g.toast = text;
    SetTimer(g.hwnd, TIMER_TOAST, 4000, nullptr);
    Invalidate();
}

// Shows messages that found neither a window nor a tray icon, as soon as the window can show them.
static void FlushPendingNotice() {
    if (g.trayAdded || g.pendingBalloon.empty() || !IsWindowVisible(g.hwnd) || IsIconic(g.hwnd)) return;
    std::wstring text;
    text.swap(g.pendingBalloon);
    ShowToast(text);
}

static void DrawToast() {
    if (g.toast.empty()) return;
    RECT rc = ClientRect();
    float maxW = std::max(100.0f, rc.right - 60 * g.dpi);
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(g.dwrite->CreateTextLayout(g.toast.c_str(), static_cast<UINT32>(g.toast.size()), g.fontUi.Get(), maxW,
            400 * g.dpi, &layout)))
        return;
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    float pad = 10 * g.dpi;
    float w = m.width + pad * 2, h = m.height + pad * 2;
    float bottom = rc.bottom - 20 * g.dpi - (HasMediaBar() ? BarHeight() : 0);
    D2D1_RECT_F r = D2D1::RectF((rc.right - w) / 2, bottom - h, (rc.right + w) / 2, bottom);
    g.brush->SetColor(D2D1::ColorF(0, 0, 0, 0.8f));
    g.rt->FillRoundedRectangle(D2D1::RoundedRect(r, 8 * g.dpi, 8 * g.dpi), g.brush.Get());
    g.brush->SetColor(D2D1::ColorF(0xF0F0F0));
    g.rt->DrawTextLayout(D2D1::Point2F(r.left + pad, r.top + pad), layout.Get(), g.brush.Get());
}

// ---------------------------------------------------------------------------
// Image saving / clipboard
// ---------------------------------------------------------------------------
static GUID ContainerForPath(const std::wstring& path) {
    std::wstring ext = ToLower(fs::path(path).extension().wstring());
    if (ext == L".jpg" || ext == L".jpeg") return GUID_ContainerFormatJpeg;
    if (ext == L".bmp") return GUID_ContainerFormatBmp;
    return GUID_ContainerFormatPng;
}

// Formats without alpha: composite onto white so transparent areas (freehand captures) aren't black.
static HRESULT FlattenOntoWhite(IWICBitmapSource* src, ComPtr<IWICBitmap>& out) {
    UINT w = 0, h = 0;
    HR(src->GetSize(&w, &h));
    ComPtr<IWICFormatConverter> conv;
    HR(g.wic->CreateFormatConverter(&conv));
    HR(conv->Initialize(src, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom));
    std::vector<uint32_t> px(static_cast<size_t>(w) * h);
    HR(conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(px.size() * 4), reinterpret_cast<BYTE*>(px.data())));
    for (auto& p : px) {
        uint32_t inv = 255 - (p >> 24);  // premultiplied: c' = c + (1 - a) * 255
        uint32_t r = std::min(255u, ((p >> 16) & 0xFF) + inv);
        uint32_t gch = std::min(255u, ((p >> 8) & 0xFF) + inv);
        uint32_t b = std::min(255u, (p & 0xFF) + inv);
        p = 0xFF000000u | (r << 16) | (gch << 8) | b;
    }
    return g.wic->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppPBGRA, w * 4, static_cast<UINT>(px.size() * 4),
        reinterpret_cast<BYTE*>(px.data()), &out);
}

static HRESULT EncodeImage(IWICBitmapSource* src, IStream* stream, const GUID& container) {
    ComPtr<IWICBitmap> flat;
    if (container != GUID_ContainerFormatPng) {
        HR(FlattenOntoWhite(src, flat));
        src = flat.Get();
    }
    ComPtr<IWICBitmapEncoder> enc;
    HR(g.wic->CreateEncoder(container, nullptr, &enc));
    HR(enc->Initialize(stream, WICBitmapEncoderNoCache));
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> props;
    HR(enc->CreateNewFrame(&frame, &props));
    if (container == GUID_ContainerFormatJpeg && props) {
        PROPBAG2 opt{};
        opt.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_R4;
        v.fltVal = 0.95f;
        props->Write(1, &opt, &v);
    }
    HR(frame->Initialize(props.Get()));
    UINT w = 0, h = 0;
    HR(src->GetSize(&w, &h));
    HR(frame->SetSize(w, h));
    WICPixelFormatGUID fmt = (container == GUID_ContainerFormatPng) ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR;
    HR(frame->SetPixelFormat(&fmt));
    ComPtr<IWICFormatConverter> conv;
    HR(g.wic->CreateFormatConverter(&conv));
    HR(conv->Initialize(src, fmt, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom));
    HR(frame->WriteSource(conv.Get(), nullptr));
    HR(frame->Commit());
    return enc->Commit();
}

// Encodes to a temporary file next to `path` and replaces `path` only on success,
// so a failed save never destroys an existing file.
static HRESULT SaveImageFile(IWICBitmapSource* src, const std::wstring& path) {
    const std::wstring tmp = path + L".beetleview-tmp";
    ComPtr<IWICStream> stream;
    HR(g.wic->CreateStream(&stream));
    HR(stream->InitializeFromFilename(tmp.c_str(), GENERIC_WRITE));
    HRESULT hr = EncodeImage(src, stream.Get(), ContainerForPath(path));
    stream.Reset();
    if (SUCCEEDED(hr) && !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        hr = HRESULT_FROM_WIN32(GetLastError());
    if (FAILED(hr)) DeleteFileW(tmp.c_str());
    return hr;
}

// Puts the image on the clipboard as CF_DIB (for most apps) and PNG (keeps transparency).
static HRESULT CopyImageToClipboard(IWICBitmapSource* src) {
    UINT w = 0, h = 0;
    HR(src->GetSize(&w, &h));
    ComPtr<IWICFormatConverter> conv;
    HR(g.wic->CreateFormatConverter(&conv));
    HR(conv->Initialize(src, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom));
    const size_t stride = static_cast<size_t>(w) * 4;
    std::vector<BYTE> px(stride * h);
    HR(conv->CopyPixels(nullptr, static_cast<UINT>(stride), static_cast<UINT>(px.size()), px.data()));

    HGLOBAL dib = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + px.size());
    if (!dib) return E_OUTOFMEMORY;
    auto* hdr = static_cast<BITMAPINFOHEADER*>(GlobalLock(dib));
    if (!hdr) {
        GlobalFree(dib);
        return E_OUTOFMEMORY;
    }
    *hdr = {};
    hdr->biSize = sizeof(BITMAPINFOHEADER);
    hdr->biWidth = static_cast<LONG>(w);
    hdr->biHeight = static_cast<LONG>(h);  // bottom-up
    hdr->biPlanes = 1;
    hdr->biBitCount = 32;
    hdr->biCompression = BI_RGB;
    hdr->biSizeImage = static_cast<DWORD>(px.size());
    BYTE* dst = reinterpret_cast<BYTE*>(hdr + 1);
    for (UINT y = 0; y < h; ++y) memcpy(dst + (h - 1 - y) * stride, px.data() + y * stride, stride);
    GlobalUnlock(dib);

    HGLOBAL png = nullptr;
    ComPtr<IStream> stream;
    if (SUCCEEDED(CreateStreamOnHGlobal(nullptr, FALSE, &stream))) {
        HGLOBAL mem = nullptr;
        GetHGlobalFromStream(stream.Get(), &mem);
        if (SUCCEEDED(EncodeImage(src, stream.Get(), GUID_ContainerFormatPng))) png = mem;
        else if (mem) GlobalFree(mem);
        stream.Reset();
    }

    if (!OpenClipboard(g.hwnd)) {
        GlobalFree(dib);
        if (png) GlobalFree(png);
        return HRESULT_FROM_WIN32(GetLastError());
    }
    EmptyClipboard();
    if (!SetClipboardData(CF_DIB, dib)) GlobalFree(dib);
    if (png && !SetClipboardData(RegisterClipboardFormatW(L"PNG"), png)) GlobalFree(png);
    CloseClipboard();
    return S_OK;
}

// The still image currently on screen (static image or current GIF frame).
static bool CurrentImageSource(ComPtr<IWICBitmapSource>& out) {
    if (!g.errorText.empty()) return false;
    if (g.kind == MediaKind::Image && g.image) {
        out = g.image;
        return true;
    }
    if (g.kind == MediaKind::Gif && !g.canvas.empty()) {
        ComPtr<IWICBitmap> bmp;
        if (FAILED(g.wic->CreateBitmapFromMemory(g.imgW, g.imgH, GUID_WICPixelFormat32bppPBGRA, g.imgW * 4,
                static_cast<UINT>(g.canvas.size() * 4), reinterpret_cast<BYTE*>(g.canvas.data()), &bmp)))
            return false;
        out = bmp;
        return true;
    }
    return false;
}

static void CopyCurrentImage() {
    ComPtr<IWICBitmapSource> src;
    if (!CurrentImageSource(src)) {
        ShowToast(L"복사할 이미지가 없습니다.");
        return;
    }
    ShowToast(SUCCEEDED(CopyImageToClipboard(src.Get())) ? L"클립보드에 복사했습니다." : L"클립보드에 복사하지 못했습니다.");
}

static std::wstring TimestampName() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t buf[64];
    swprintf_s(buf, L"%04u-%02u-%02u %02u %02u %02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

// New file path in `dir`, e.g. "2026-12-11 23 05 03.png" (" (2)" appended if taken).
static std::wstring NewTimestampPath(const std::wstring& dir, const wchar_t* ext) {
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    std::wstring base = TimestampName();
    std::wstring p = dir + L"\\" + base + ext;
    for (int i = 2; GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; ++i)
        p = dir + L"\\" + base + L" (" + std::to_wstring(i) + L")" + ext;
    return p;
}

static std::wstring NewCapturePath() { return NewTimestampPath(g.set.saveFolder, L".png"); }

// Shows a Save As dialog for `src` and writes the file. Returns true and the path when saved.
static bool SaveWithDialog(IWICBitmapSource* src, std::wstring& savedPath) {
    ComPtr<IFileSaveDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
    COMDLG_FILTERSPEC filters[] = { { L"PNG", L"*.png" }, { L"JPEG", L"*.jpg;*.jpeg" }, { L"BMP", L"*.bmp" } };
    dlg->SetFileTypes(ARRAYSIZE(filters), filters);
    dlg->SetDefaultExtension(L"png");
    dlg->SetTitle(L"BeetleView - 다른 이름으로 저장");
    std::wstring name, folder;
    if (g.unsaved || g.fileIndex < 0) {
        name = TimestampName();
        folder = g.set.saveFolder;
    } else {
        fs::path p(g.files[g.fileIndex]);
        name = p.stem().wstring();
        folder = p.parent_path().wstring();
    }
    dlg->SetFileName(name.c_str());
    SHCreateDirectoryExW(nullptr, folder.c_str(), nullptr);
    ComPtr<IShellItem> folderItem;
    if (SUCCEEDED(SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(&folderItem))))
        dlg->SetFolder(folderItem.Get());
    {
        ModalScope modal;
        if (FAILED(dlg->Show(g.hwnd))) return false;
    }
    ComPtr<IShellItem> item;
    PWSTR p = nullptr;
    if (FAILED(dlg->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) return false;
    std::wstring path = p;
    CoTaskMemFree(p);
    // Only PNG / JPEG / BMP are written: make the extension match the content.
    std::wstring ext = ToLower(fs::path(path).extension().wstring());
    if (ext != L".png" && ext != L".jpg" && ext != L".jpeg" && ext != L".bmp") path += L".png";
    // The displayed bitmap is EXIF-rotated, possibly downscaled and has no metadata.
    if (!g.unsaved && g.fileIndex >= 0 && _wcsicmp(path.c_str(), g.files[g.fileIndex].c_str()) == 0) {
        ModalScope modal;
        if (MessageBoxW(g.hwnd,
                L"열려 있는 원본 파일을 덮어씁니다.\nEXIF 등 메타데이터가 사라지고, 아주 큰 이미지는 축소된 크기로 저장됩니다.\n계속할까요?",
                kAppName, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
            return false;
    }
    if (FAILED(SaveImageFile(src, path))) {
        ShowToast(L"저장하지 못했습니다: " + path);
        return false;
    }
    savedPath = path;
    return true;
}

static void SaveAsDialog() {
    ComPtr<IWICBitmapSource> src;
    if (!CurrentImageSource(src)) {
        ShowToast(L"저장할 이미지가 없습니다.");
        return;
    }
    std::wstring path;
    if (!SaveWithDialog(src.Get(), path)) return;
    if (g.unsaved) {
        g.unsaved = false;  // it is on disk now; show it as a normal file
        OpenPath(path);
    }
    ShowToast(L"저장했습니다: " + path);
}

// Lets the user pick a folder for `folder` (capture or recording output).
static void ChangeFolder(std::wstring& folder, const wchar_t* title, const wchar_t* toastPrefix) {
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return;
    DWORD flags = 0;
    dlg->GetOptions(&flags);
    dlg->SetOptions(flags | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dlg->SetTitle(title);
    ComPtr<IShellItem> cur;
    SHCreateDirectoryExW(nullptr, folder.c_str(), nullptr);
    if (SUCCEEDED(SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(&cur))))
        dlg->SetFolder(cur.Get());
    {
        ModalScope modal;
        if (FAILED(dlg->Show(g.hwnd))) return;
    }
    ComPtr<IShellItem> item;
    PWSTR p = nullptr;
    if (FAILED(dlg->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) return;
    folder = p;
    CoTaskMemFree(p);
    SaveSettings();
    ShowToast(toastPrefix + folder);
}

// ---------------------------------------------------------------------------
// Screen capture
// ---------------------------------------------------------------------------
struct HotkeyDef {
    int id;
    UINT mods;
    capture::Mode mode;
    const wchar_t* name;
};

// Same defaults as PicPick.
static const HotkeyDef kHotkeys[] = {
    { 1, 0, capture::Mode::FullScreen, L"PrtSc" },
    { 2, MOD_ALT, capture::Mode::ActiveWindow, L"Alt+PrtSc" },
    { 3, MOD_SHIFT, capture::Mode::Region, L"Shift+PrtSc" },
    { 4, MOD_CONTROL | MOD_SHIFT, capture::Mode::FixedRegion, L"Ctrl+Shift+PrtSc" },
    { 5, MOD_CONTROL, capture::Mode::Control, L"Ctrl+PrtSc" },
    { 6, MOD_CONTROL | MOD_SHIFT | MOD_ALT, capture::Mode::Freehand, L"Ctrl+Shift+Alt+PrtSc" },
};

static void RegisterCaptureHotkeys() {
    std::wstring failed;
    for (const auto& h : kHotkeys) {
        if (!RegisterHotKey(g.hwnd, h.id, h.mods | MOD_NOREPEAT, VK_SNAPSHOT)) {
            if (!failed.empty()) failed += L", ";
            failed += h.name;
        }
    }
    if (!failed.empty())
        ShowToast(L"다른 프로그램이 사용 중이라 캡처 단축키를 등록하지 못했습니다: " + failed + L"\n(우클릭 메뉴의 '화면 캡처'는 사용할 수 있습니다)");
}

static void UnregisterCaptureHotkeys() {
    for (const auto& h : kHotkeys) UnregisterHotKey(g.hwnd, h.id);
}

// Waits while keeping the UI responsive. Returns false if the app is quitting meanwhile.
static bool PumpFor(DWORD ms) {
    const ULONGLONG end = GetTickCount64() + ms;
    for (;;) {
        ULONGLONG now = GetTickCount64();
        if (now >= end) break;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, static_cast<DWORD>(end - now), QS_ALLINPUT);
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) {
                PostQuitMessage(static_cast<int>(m.wParam));
                return false;
            }
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    return IsWindow(g.hwnd) != FALSE;
}

static bool IsCandidateWindow(HWND h) {
    if (!IsWindowVisible(h) || IsIconic(h)) return false;
    if (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return false;
    BOOL cloaked = FALSE;
    DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    return !cloaked;
}

// Window that "active window" capture should use when BeetleView itself is in front (menu use):
// the next normal window below it in z-order, i.e. the one the user was working in before.
static HWND WindowBelowViewer() {
    for (HWND h = GetWindow(g.hwnd, GW_HWNDNEXT); h; h = GetWindow(h, GW_HWNDNEXT))
        if (IsCandidateWindow(h)) return h;
    return nullptr;
}

// A window the user can work in: not the taskbar, its flyouts, the desktop or our own overlays.
static bool IsWorkWindow(HWND h) {
    if (!h || !IsCandidateWindow(h) || (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_NOACTIVATE)) return false;
    if (h == g.hwnd) return true;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == GetCurrentProcessId()) return false;
    wchar_t cls[64] = L"";
    GetClassNameW(h, cls, ARRAYSIZE(cls));
    for (auto c : { L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"NotifyIconOverflowWindow", L"TopLevelWindowForOverflowXamlIsland",
             L"XamlExplorerHostIslandWindow", L"Progman", L"WorkerW" })
        if (wcscmp(cls, c) == 0) return false;
    return true;
}

static void CALLBACK OnForegroundChanged(HWINEVENTHOOK, DWORD, HWND h, LONG, LONG, DWORD, DWORD) {
    if (h) h = GetAncestor(h, GA_ROOT);
    if (IsWorkWindow(h)) g.lastActive = h;
}

// Window the user was last working in. Without a usable record: the top normal window, and always-on-top
// ones only if there is no other.
static HWND LastWorkWindow() {
    if (IsWorkWindow(g.lastActive)) return g.lastActive;
    HWND topmost = nullptr;
    for (HWND h = GetTopWindow(nullptr); h; h = GetWindow(h, GW_HWNDNEXT)) {
        if (!IsWorkWindow(h)) continue;
        if (!(GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOPMOST)) return h;
        if (!topmost) topmost = h;
    }
    return topmost;
}

// Shows a capture that only exists in memory.
static void ShowUnsavedImage(const ComPtr<IWICBitmap>& bmp) {
    CloseMedia();
    g.kind = MediaKind::Image;
    g.image = bmp;
    bmp->GetSize(&g.imgW, &g.imgH);
    g.files.clear();  // nothing to navigate to, so arrow keys can't silently discard the capture
    g.fileIndex = -1;
    g.unsaved = true;
    FitView();
    UpdateTitle();
    Invalidate();
}

// If an unsaved capture is on screen, asks whether to save it before it is replaced.
// Yes: save to the capture folder (or, if that fails, wherever the user picks). No: discard.
// Returns false when the user cancelled, in which case the capture must be kept.
static bool ResolveUnsaved() {
    if (!g.unsaved || !g.image) return true;
    int r;
    {
        ModalScope modal;
        r = MessageBoxW(g.hwnd,
            (L"저장하지 않은 캡처가 있습니다.\n캡처 폴더에 저장할까요?\n\n" + g.set.saveFolder).c_str(),
            kAppName, MB_YESNOCANCEL | MB_ICONQUESTION);
    }
    if (r == IDCANCEL) return false;
    if (r == IDYES) {
        std::wstring path = NewCapturePath();
        if (FAILED(SaveImageFile(g.image.Get(), path))) {
            {
                ModalScope modal;
                MessageBoxW(g.hwnd, (L"캡처 폴더에 저장하지 못했습니다:\n" + path + L"\n\n다른 위치를 선택하세요.").c_str(),
                    kAppName, MB_OK | MB_ICONERROR);
            }
            std::wstring other;
            if (!SaveWithDialog(g.image.Get(), other)) return false;  // still not saved: keep it
        }
    }
    g.unsaved = false;
    return true;
}

// The session is ending or an installer closes us: there is no time for questions, so keep an unsaved
// capture by writing it to the capture folder (or the default one if that fails).
// Returns false if something could not be saved.
static bool SaveUnsavedQuietly() {
    auto save = [](IWICBitmap* bmp) {
        return SUCCEEDED(SaveImageFile(bmp, NewCapturePath())) ||
               SUCCEEDED(SaveImageFile(bmp, NewTimestampPath(DefaultCaptureFolder(), L".png")));
    };
    if (g.unsaved && g.image && save(g.image.Get())) g.unsaved = false;
    if (g.pendingCapture && save(g.pendingCapture.Get())) g.pendingCapture.Reset();
    return !(g.unsaved && g.image) && !g.pendingCapture;
}

static void HandleCaptureResult(capture::Image& img) {
    if (recorder::Active()) {
        // The window stays hidden while recording: always save to the capture folder (no prompts on top
        // of the recording) and report it when the recording ends.
        ComPtr<IWICBitmap> rb;
        std::wstring path = NewCapturePath();
        bool saved = SUCCEEDED(g.wic->CreateBitmapFromMemory(img.width, img.height, GUID_WICPixelFormat32bppPBGRA,
                         img.width * 4, static_cast<UINT>(img.pixels.size() * 4),
                         reinterpret_cast<BYTE*>(img.pixels.data()), &rb)) &&
                     SUCCEEDED(SaveImageFile(rb.Get(), path));
        if (saved && g.set.copyClipboard) CopyImageToClipboard(rb.Get());
        g.recNotes += saved ? L"\n녹화 중 캡처 저장: " + path : L"\n녹화 중 캡처를 저장하지 못했습니다: " + path;
        return;
    }
    ComPtr<IWICBitmap> bmp;
    if (FAILED(g.wic->CreateBitmapFromMemory(img.width, img.height, GUID_WICPixelFormat32bppPBGRA, img.width * 4,
            static_cast<UINT>(img.pixels.size() * 4), reinterpret_cast<BYTE*>(img.pixels.data()), &bmp))) {
        ShowToast(L"캡처 이미지를 만들지 못했습니다.");
        return;
    }
    g.pendingCapture = bmp;
    const bool replace = ResolveUnsaved();  // the previous capture is about to be replaced
    g.pendingCapture.Reset();
    if (!replace) {
        ShowToast(L"저장하지 않은 이전 캡처를 유지하고, 새 캡처는 취소했습니다.");
        return;
    }
    std::wstring msg = std::to_wstring(img.width) + L" × " + std::to_wstring(img.height) + L" 캡처";
    if (g.set.copyClipboard && SUCCEEDED(CopyImageToClipboard(bmp.Get()))) msg += L" · 클립보드에 복사됨";
    if (g.set.autoSave) {
        std::wstring path = NewCapturePath();
        if (SUCCEEDED(SaveImageFile(bmp.Get(), path))) {
            OpenPath(path);
            msg += L"\n저장: " + path;
        } else {
            ShowUnsavedImage(bmp);
            msg += L"\n저장하지 못했습니다: " + path;
        }
    } else {
        ShowUnsavedImage(bmp);
        msg += L" · Ctrl+S로 저장";
    }
    ShowToast(msg);
}

static void BeginRecording(const RECT& area, bool gif, bool restore);

static void DoCapture(capture::Mode mode, bool repeat) {
    if (g.capturing) return;
    if (repeat && !g.lastCap.valid) {
        ShowToast(L"반복할 이전 캡처가 없습니다.");
        return;
    }
    g.capturing = true;
    const bool wasShown = IsWindowVisible(g.hwnd) && !IsIconic(g.hwnd);
    const bool hide = g.set.hideWindow && wasShown;

    capture::Options opt;
    opt.includeCursor = g.set.includeCursor;
    opt.fixedW = g.set.fixedW;
    opt.fixedH = g.set.fixedH;
    // Decide the "active window" before hiding: hiding hands activation to an arbitrary window.
    if (mode == capture::Mode::ActiveWindow) {  // also for "repeat", which is only offered in the menu
        // From the tray menu the foreground is the taskbar or our hidden window, so the menu noted the target.
        HWND fg = g.fromTray ? g.trayTarget : GetForegroundWindow();
        if (fg && GetAncestor(fg, GA_ROOT) == g.hwnd) opt.activeWindow = hide ? WindowBelowViewer() : g.hwnd;
        else opt.activeWindow = fg;
        if (!opt.activeWindow) {
            ShowToast(L"캡처할 활성 창을 찾지 못했습니다.");
            g.capturing = false;
            return;
        }
    }

    if (hide) ShowWindow(g.hwnd, SW_HIDE);
    // The tray menu raised our window; the capture copies the screen, so put the target back on top.
    if (g.fromTray && opt.activeWindow && opt.activeWindow != g.hwnd) SetForegroundWindow(opt.activeWindow);
    // Short pause so menus / our window are gone from the screen, plus the optional delay.
    if (!PumpFor(150 + static_cast<DWORD>(g.set.delaySec) * 1000)) {
        g.capturing = false;  // window closed / app quitting while waiting
        return;
    }
    opt.chooseAction = true;  // regions only: adjust, then image / video / GIF
    opt.allowRecording = !recorder::Active();
    capture::Image img;
    capture::Choice choice;
    bool ok = repeat ? capture::Repeat(g.lastCap, opt, img) : capture::Run(mode, opt, img, g.lastCap, &choice);
    if (ok && choice.action != capture::Action::Image) {
        g.capturing = false;
        BeginRecording(choice.area, choice.action == capture::Action::Gif, hide);
        return;
    }

    const bool recording = recorder::Active();  // keep the window out of an ongoing recording
    // While recording, only undo our own hiding; don't pop a hidden window into the recording.
    if (hide || (!recording && ok && !wasShown)) ShowWindow(g.hwnd, IsIconic(g.hwnd) ? SW_RESTORE : SW_SHOW);
    if (hide || (!recording && ok)) SetForegroundWindow(g.hwnd);
    if (ok) HandleCaptureResult(img);
    g.capturing = false;
}

// ---------------------------------------------------------------------------
// Screen recording
// ---------------------------------------------------------------------------
static void RestoreAfterRecording() {
    if (!IsWindowVisible(g.hwnd) || IsIconic(g.hwnd)) ShowWindow(g.hwnd, IsIconic(g.hwnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g.hwnd);
}

// Picks the area (FullScreen = monitor under the cursor), then starts the countdown and recording.
static void StartRecording(capture::Mode mode) {
    if (g.capturing || recorder::Active()) return;
    g.capturing = true;
    const bool wasShown = IsWindowVisible(g.hwnd) && !IsIconic(g.hwnd);
    const bool hide = g.set.hideWindow && wasShown;
    if (hide) ShowWindow(g.hwnd, SW_HIDE);
    if (!PumpFor(150)) {
        g.capturing = false;
        return;
    }
    capture::Options opt;
    opt.fixedW = g.set.fixedW;
    opt.fixedH = g.set.fixedH;
    opt.forRecording = true;
    RECT area{};
    const bool picked = capture::SelectArea(mode, opt, area);
    g.capturing = false;
    if (picked) BeginRecording(area, g.set.recGif, hide);
    else if (hide) RestoreAfterRecording();
}

// Starts the countdown and recording of `area`. If that fails, shows the window again when `restore` is set.
static void BeginRecording(const RECT& area, bool gif, bool restore) {
    auto fail = [&](const std::wstring& msg) {
        if (restore) RestoreAfterRecording();
        ShowToast(msg);
    };
    recorder::Options ro;
    ro.format = gif ? recorder::Format::Gif : recorder::Format::Mp4;
    ro.fps = gif ? g.set.recFpsGif : g.set.recFpsMp4;
    ro.cursor = g.set.recCursor;
    ro.clicks = g.set.recClicks;
    ro.countdown = g.set.recCountdown;
    const int w = area.right - area.left, h = area.bottom - area.top;
    if (w < 16 || h < 16) return fail(L"녹화 영역이 너무 작습니다 (최소 16 × 16).");
    if (!gif && !recorder::Mp4SizeOk(w, h))
        return fail(L"MP4는 한 변 4096 이하, 전체 4096 × 2304 픽셀 이하만 녹화할 수 있습니다. 영역을 줄이거나 GIF로 바꾸세요.");

    std::wstring path = NewTimestampPath(g.set.recordFolder, gif ? L".gif" : L".mp4");
    if (!recorder::Begin(area, ro, path, g.hwnd, WM_APP_REC_DONE)) return fail(L"녹화를 시작하지 못했습니다.");
}

// The recorder posted WM_APP_REC_DONE: collect the result and show the recording.
static void OnRecordingDone() {
    recorder::Result r;
    if (!recorder::Finish(r)) return;
    RestoreAfterRecording();
    if (r.hr == E_ABORT) {
        ShowToast(L"녹화를 취소했습니다." + g.recNotes);
        g.recNotes.clear();
        return;
    }
    if (FAILED(r.hr)) {
        wchar_t buf[160];
        swprintf_s(buf, L"녹화하지 못했습니다 (0x%08X). 영역 크기나 저장 폴더를 확인하세요.", static_cast<unsigned>(r.hr));
        ShowToast(buf + g.recNotes);
        g.recNotes.clear();
        return;
    }
    OpenPath(r.path);  // may be declined (unsaved-capture prompt cancelled)
    const bool shown = g.fileIndex >= 0 && g.fileIndex < static_cast<int>(g.files.size()) &&
                       _wcsicmp(fs::path(g.files[g.fileIndex]).filename().c_str(), fs::path(r.path).filename().c_str()) == 0;
    if (!shown) g.recNotes += L"\n(녹화 파일은 열지 않았습니다. 녹화 폴더에서 열 수 있습니다)";
    std::wstring msg = r.hr == S_FALSE ? L"녹화 중 오류로 멈췄지만, 그때까지 녹화한 부분은 저장했습니다 ("
                                       : L"녹화를 저장했습니다 (";
    ShowToast(msg + FormatTime(r.seconds) + L"): " + r.path + g.recNotes);
    g.recNotes.clear();
}

static void ToggleRecording() {
    if (recorder::Active()) recorder::Stop();
    else StartRecording(capture::Mode::Region);
}

// ---------------------------------------------------------------------------
// Context menu
// ---------------------------------------------------------------------------
// Window context menu, or the tray icon menu (tray = true).
static void ShowContextMenu(POINT pt, bool tray = false) {
    HMENU menu = CreatePopupMenu(), cap = CreatePopupMenu(), opt = CreatePopupMenu();
    HMENU delay = CreatePopupMenu(), fixed = CreatePopupMenu();
    HMENU rec = CreatePopupMenu(), recOpt = CreatePopupMenu(), fps = CreatePopupMenu();

    const bool recActive = recorder::Active();
    const UINT recIdle = recActive ? MF_GRAYED : 0;
    AppendMenuW(rec, MF_STRING | recIdle, ID_REC_FULL, L"전체 화면 (모니터)");
    AppendMenuW(rec, MF_STRING | recIdle, ID_REC_REGION, L"영역\tCtrl+R");
    AppendMenuW(rec, MF_STRING | recIdle, ID_REC_WINDOW, L"창 선택");
    AppendMenuW(rec, MF_STRING | recIdle, ID_REC_FIXED, L"고정 영역");
    AppendMenuW(rec, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(rec, MF_STRING | (recActive ? 0 : MF_GRAYED), ID_REC_PAUSE, L"일시정지 / 계속\tShift+F9");
    AppendMenuW(rec, MF_STRING | (recActive ? 0 : MF_GRAYED), ID_REC_STOP, L"녹화 중지\tF9");

    const int curFps = g.set.recGif ? g.set.recFpsGif : g.set.recFpsMp4;
    for (int i = 0; i < static_cast<int>(ARRAYSIZE(kFps)); ++i) {
        if (g.set.recGif && kFps[i] > recorder::kMaxGifFps) continue;  // GIF delays can't go below 20 ms
        std::wstring s = std::to_wstring(kFps[i]) + L" fps";
        AppendMenuW(fps, MF_STRING | (curFps == kFps[i] ? MF_CHECKED : 0), ID_FPS_BASE + i, s.c_str());
    }
    AppendMenuW(recOpt, MF_STRING | (g.set.recGif ? 0 : MF_CHECKED), ID_REC_MP4, L"MP4 (H.264)");
    AppendMenuW(recOpt, MF_STRING | (g.set.recGif ? MF_CHECKED : 0), ID_REC_GIF, L"GIF 애니메이션");
    AppendMenuW(recOpt, MF_POPUP, reinterpret_cast<UINT_PTR>(fps), g.set.recGif ? L"프레임 속도 (GIF)" : L"프레임 속도 (MP4)");
    AppendMenuW(recOpt, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(recOpt, MF_STRING | (g.set.recCursor ? MF_CHECKED : 0), ID_REC_CURSOR, L"마우스 커서 포함");
    AppendMenuW(recOpt, MF_STRING | (g.set.recClicks ? MF_CHECKED : 0), ID_REC_CLICKS, L"마우스 클릭 강조");
    AppendMenuW(recOpt, MF_STRING | (g.set.recCountdown ? MF_CHECKED : 0), ID_REC_COUNTDOWN, L"시작 전 카운트다운 (3초)");
    AppendMenuW(recOpt, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(recOpt, MF_STRING, ID_REC_OPEN_FOLDER, L"녹화 폴더 열기");
    AppendMenuW(recOpt, MF_STRING, ID_REC_CHANGE_FOLDER, L"녹화 폴더 변경...");

    AppendMenuW(cap, MF_STRING, ID_CAP_FULL, L"전체 화면\tPrtSc");
    AppendMenuW(cap, MF_STRING, ID_CAP_ACTIVE, L"활성 창\tAlt+PrtSc");
    AppendMenuW(cap, MF_STRING, ID_CAP_WINDOW, L"창 선택");
    AppendMenuW(cap, MF_STRING, ID_CAP_REGION, L"영역\tShift+PrtSc");
    AppendMenuW(cap, MF_STRING, ID_CAP_FIXED, L"고정 영역\tCtrl+Shift+PrtSc");
    AppendMenuW(cap, MF_STRING, ID_CAP_CONTROL, L"창 컨트롤\tCtrl+PrtSc");
    AppendMenuW(cap, MF_STRING, ID_CAP_FREEHAND, L"자유형\tCtrl+Shift+Alt+PrtSc");
    AppendMenuW(cap, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(cap, MF_STRING | (g.lastCap.valid ? 0 : MF_GRAYED), ID_CAP_REPEAT, L"마지막 캡처 반복");

    for (int i = 0; i < static_cast<int>(ARRAYSIZE(kDelays)); ++i) {
        std::wstring s = kDelays[i] ? std::to_wstring(kDelays[i]) + L"초" : L"없음";
        AppendMenuW(delay, MF_STRING | (g.set.delaySec == kDelays[i] ? MF_CHECKED : 0), ID_DELAY_BASE + i, s.c_str());
    }
    for (int i = 0; i < static_cast<int>(ARRAYSIZE(kFixedSizes)); ++i) {
        const SIZE& sz = kFixedSizes[i];
        std::wstring s = std::to_wstring(sz.cx) + L" × " + std::to_wstring(sz.cy);
        bool on = g.set.fixedW == sz.cx && g.set.fixedH == sz.cy;
        AppendMenuW(fixed, MF_STRING | (on ? MF_CHECKED : 0), ID_FIXED_BASE + i, s.c_str());
    }
    AppendMenuW(opt, MF_POPUP, reinterpret_cast<UINT_PTR>(delay), L"지연 시간");
    AppendMenuW(opt, MF_POPUP, reinterpret_cast<UINT_PTR>(fixed), L"고정 영역 크기");
    AppendMenuW(opt, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(opt, MF_STRING | (g.set.includeCursor ? MF_CHECKED : 0), ID_OPT_CURSOR, L"마우스 커서 포함");
    AppendMenuW(opt, MF_STRING | (g.set.hideWindow ? MF_CHECKED : 0), ID_OPT_HIDE, L"캡처 전에 BeetleView 숨기기");
    AppendMenuW(opt, MF_STRING | (g.set.autoSave ? MF_CHECKED : 0), ID_OPT_AUTOSAVE, L"자동 저장");
    AppendMenuW(opt, MF_STRING | (g.set.copyClipboard ? MF_CHECKED : 0), ID_OPT_CLIPBOARD, L"클립보드에 자동 복사");
    AppendMenuW(opt, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(opt, MF_STRING, ID_OPEN_FOLDER, L"저장 폴더 열기");
    AppendMenuW(opt, MF_STRING, ID_CHANGE_FOLDER, L"저장 폴더 변경...");

    HMENU prog = CreatePopupMenu();
    AppendMenuW(prog, MF_STRING | (g.set.trayOnClose ? MF_CHECKED : 0), ID_OPT_TRAY_CLOSE, L"창을 닫으면 트레이에 남기기");
    AppendMenuW(prog, MF_STRING | (AutostartEnabled() ? MF_CHECKED : 0), ID_OPT_AUTOSTART, L"Windows 시작 시 자동 실행");

    if (tray) {
        AppendMenuW(menu, MF_STRING | MF_DEFAULT, ID_TRAY_SHOW, L"BeetleView 열기");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(cap), L"화면 캡처");
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(rec), recActive ? L"화면 녹화 (녹화 중)" : L"화면 녹화");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(opt), L"캡처 옵션");
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(recOpt), L"녹화 옵션");
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(prog), L"프로그램 설정");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, ID_EXIT, L"종료");
        HWND target = LastWorkWindow();  // before we take the foreground
        // Required so the menu closes when the user clicks elsewhere (see TrackPopupMenu docs).
        SetForegroundWindow(g.hwnd);
        UINT cmd = 0;
        {
            ModalScope modal;
            cmd = static_cast<UINT>(TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_RETURNCMD, pt.x, pt.y, 0,
                g.hwnd, nullptr));
        }
        PostMessageW(g.hwnd, WM_NULL, 0, 0);
        DestroyMenu(menu);
        if (cmd) {
            g.fromTray = true;
            g.trayTarget = target;
            SendMessageW(g.hwnd, WM_COMMAND, cmd, 0);
            g.trayTarget = nullptr;
            g.fromTray = false;
        }
        return;
    }

    ComPtr<IWICBitmapSource> src;
    UINT imageFlag = CurrentImageSource(src) ? 0 : MF_GRAYED;
    AppendMenuW(menu, MF_STRING, ID_OPEN, L"열기...\tCtrl+O");
    AppendMenuW(menu, MF_STRING | (g.kind == MediaKind::None ? MF_GRAYED : 0), ID_HOME, L"처음 화면\tCtrl+N");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(cap), L"화면 캡처");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(opt), L"캡처 옵션");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(rec), recActive ? L"화면 녹화 (녹화 중)" : L"화면 녹화");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(recOpt), L"녹화 옵션");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | imageFlag, ID_COPY, L"클립보드에 복사\tCtrl+C");
    AppendMenuW(menu, MF_STRING | imageFlag, ID_SAVEAS, L"다른 이름으로 저장...\tCtrl+S");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (g.fullscreen ? MF_CHECKED : 0), ID_FULLSCREEN, L"전체 화면\tF");
    AppendMenuW(menu, MF_STRING, ID_HELP, L"도움말\tF1");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(prog), L"프로그램 설정");
    AppendMenuW(menu, MF_STRING, ID_ABOUT, L"BeetleView 정보");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_EXIT, L"종료");

    {
        ModalScope modal;
        TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, g.hwnd, nullptr);
    }
    DestroyMenu(menu);  // also destroys the submenus
}

static void ToggleFullscreen();

// Brings the window back from the tray / minimised state.
static void ShowMainWindow() {
    ShowWindow(g.hwnd, IsIconic(g.hwnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g.hwnd);
}

// Hides the window to the tray (close button). Playback stops so nothing keeps making sound.
static void HideToTray() {
    if (g.kind == MediaKind::Video && g.engine && !g.engine->IsPaused()) g.engine->Pause();
    if (g.kind == MediaKind::Gif && !g.gifPaused) TogglePlay();
    if (g.fullscreen) ToggleFullscreen();
    ShowWindow(g.hwnd, SW_HIDE);
    if (!g.set.trayHintShown) {
        g.set.trayHintShown = true;
        SaveSettings();
        TrayBalloon(L"BeetleView는 트레이에서 계속 실행됩니다. 캡처 단축키(PrtSc 등)를 그대로 쓸 수 있고, 종료는 트레이 아이콘 우클릭 → 종료입니다.");
    }
}

// Ctrl+N: close the current file and go back to the start screen.
static void GoHome() {
    if (!ResolveUnsaved()) return;
    CloseMedia();
    g.files.clear();
    g.fileIndex = -1;
    g.showHelp = false;
    UpdateTitle();
    Invalidate();
}

static void ShowAbout() {
    std::wstring text = L"BeetleView (비틀뷰)\n버전 " BEETLEVIEW_VERSION_WSTRING
        L"\n\n이미지 · GIF · 동영상 뷰어 + 화면 캡처 · 녹화\nhttps://github.com/jileeun/beetleview";
    ModalScope modal;
    MessageBoxW(g.hwnd, text.c_str(), L"BeetleView 정보", MB_OK | MB_ICONINFORMATION);
}

static void OnCommand(UINT id) {
    if (id >= ID_DELAY_BASE && id < ID_DELAY_BASE + ARRAYSIZE(kDelays)) {
        g.set.delaySec = kDelays[id - ID_DELAY_BASE];
        SaveSettings();
        return;
    }
    if (id >= ID_FIXED_BASE && id < ID_FIXED_BASE + ARRAYSIZE(kFixedSizes)) {
        g.set.fixedW = kFixedSizes[id - ID_FIXED_BASE].cx;
        g.set.fixedH = kFixedSizes[id - ID_FIXED_BASE].cy;
        SaveSettings();
        return;
    }
    if (id >= ID_FPS_BASE && id < ID_FPS_BASE + ARRAYSIZE(kFps)) {
        (g.set.recGif ? g.set.recFpsGif : g.set.recFpsMp4) = kFps[id - ID_FPS_BASE];
        SaveSettings();
        return;
    }
    switch (id) {
    case ID_OPEN: ShowOpenDialog(); break;
    case ID_REC_FULL: StartRecording(capture::Mode::FullScreen); break;
    case ID_REC_REGION: StartRecording(capture::Mode::Region); break;
    case ID_REC_WINDOW: StartRecording(capture::Mode::WindowSelect); break;
    case ID_REC_FIXED: StartRecording(capture::Mode::FixedRegion); break;
    case ID_REC_STOP: recorder::Stop(); break;
    case ID_REC_PAUSE: recorder::TogglePause(); break;
    case ID_REC_MP4: g.set.recGif = false; SaveSettings(); break;
    case ID_REC_GIF: g.set.recGif = true; SaveSettings(); break;
    case ID_REC_CURSOR: g.set.recCursor = !g.set.recCursor; SaveSettings(); break;
    case ID_REC_CLICKS: g.set.recClicks = !g.set.recClicks; SaveSettings(); break;
    case ID_REC_COUNTDOWN: g.set.recCountdown = !g.set.recCountdown; SaveSettings(); break;
    case ID_REC_OPEN_FOLDER:
        SHCreateDirectoryExW(nullptr, g.set.recordFolder.c_str(), nullptr);
        ShellExecuteW(g.hwnd, L"open", g.set.recordFolder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case ID_REC_CHANGE_FOLDER: ChangeFolder(g.set.recordFolder, L"녹화 저장 폴더 선택", L"녹화 저장 폴더: "); break;
    case ID_CAP_FULL: DoCapture(capture::Mode::FullScreen, false); break;
    case ID_CAP_ACTIVE: DoCapture(capture::Mode::ActiveWindow, false); break;
    case ID_CAP_WINDOW: DoCapture(capture::Mode::WindowSelect, false); break;
    case ID_CAP_REGION: DoCapture(capture::Mode::Region, false); break;
    case ID_CAP_FIXED: DoCapture(capture::Mode::FixedRegion, false); break;
    case ID_CAP_CONTROL: DoCapture(capture::Mode::Control, false); break;
    case ID_CAP_FREEHAND: DoCapture(capture::Mode::Freehand, false); break;
    case ID_CAP_REPEAT: DoCapture(g.lastCap.mode, true); break;
    case ID_OPT_CURSOR: g.set.includeCursor = !g.set.includeCursor; SaveSettings(); break;
    case ID_OPT_HIDE: g.set.hideWindow = !g.set.hideWindow; SaveSettings(); break;
    case ID_OPT_AUTOSAVE: g.set.autoSave = !g.set.autoSave; SaveSettings(); break;
    case ID_OPT_CLIPBOARD: g.set.copyClipboard = !g.set.copyClipboard; SaveSettings(); break;
    case ID_OPEN_FOLDER:
        SHCreateDirectoryExW(nullptr, g.set.saveFolder.c_str(), nullptr);
        ShellExecuteW(g.hwnd, L"open", g.set.saveFolder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case ID_CHANGE_FOLDER: ChangeFolder(g.set.saveFolder, L"캡처 저장 폴더 선택", L"캡처 저장 폴더: "); break;
    case ID_COPY: CopyCurrentImage(); break;
    case ID_SAVEAS: SaveAsDialog(); break;
    case ID_FULLSCREEN: ToggleFullscreen(); break;
    case ID_HELP: g.showHelp = !g.showHelp; Invalidate(); break;
    case ID_HOME: GoHome(); break;
    case ID_ABOUT: ShowAbout(); break;
    case ID_TRAY_SHOW: ShowMainWindow(); break;
    case ID_EXIT:
        PostMessageW(g.hwnd, WM_CLOSE, 0, 0);
        break;
    case ID_OPT_TRAY_CLOSE: g.set.trayOnClose = !g.set.trayOnClose; SaveSettings(); break;
    case ID_OPT_AUTOSTART: {
        bool on = !AutostartEnabled();
        if (!SetAutostart(on)) {
            ShowToast(L"자동 실행 설정을 바꾸지 못했습니다. 회사 정책이나 보안 프로그램이 막고 있을 수 있습니다.");
            break;
        }
        ShowToast(on ? L"Windows에 로그인하면 BeetleView가 트레이에서 시작됩니다." : L"자동 실행을 껐습니다.");
        break;
    }
    default: break;
    }
}

static void OnPaint() {
    PAINTSTRUCT ps;
    BeginPaint(g.hwnd, &ps);
    if (SUCCEEDED(CreateDeviceResources())) {
        g.rt->BeginDraw();
        g.rt->SetTransform(D2D1::Matrix3x2F::Identity());
        g.rt->Clear(g.kind == MediaKind::Video ? D2D1::ColorF(0x000000) : D2D1::ColorF(0x1B1B1B));
        RECT rc = ClientRect();
        D2D1_RECT_F full = D2D1::RectF(0, 0, static_cast<float>(rc.right), static_cast<float>(rc.bottom));

        if (!g.errorText.empty()) {
            DrawLabel(g.errorText, g.fontCenter.Get(), full, D2D1::ColorF(0xFF7B72));
        } else if (g.kind == MediaKind::Image || g.kind == MediaKind::Gif) {
            EnsureBitmap();
            DrawImage();
            if (g.kind == MediaKind::Gif) DrawMediaBar();
        } else if (g.kind == MediaKind::Video) {
            if (g.videoReady && g.engine && !g.engine->HasVideo()) {
                D2D1_RECT_F area = full;
                area.bottom -= BarHeight();
                DrawLabel(L"영상 트랙이 없습니다 (오디오만 재생 중)", g.fontCenter.Get(), area, D2D1::ColorF(0xAAAAAA));
            } else if (!g.videoReady) {
                D2D1_RECT_F area = full;
                area.bottom -= BarHeight();
                DrawLabel(L"불러오는 중...", g.fontCenter.Get(), area, D2D1::ColorF(0x888888));
            }
            DrawMediaBar();
        } else {
            DrawWelcome();
        }
        if (g.showHelp && g.kind != MediaKind::None) DrawHelpOverlay();
        DrawToast();

        if (g.rt->EndDraw() == D2DERR_RECREATE_TARGET) DiscardDeviceResources();
    }
    EndPaint(g.hwnd, &ps);
}

// ---------------------------------------------------------------------------
// Window procedures
// ---------------------------------------------------------------------------
static bool InMediaBar(int y) {
    return HasMediaBar() && g.errorText.empty() && y >= ClientRect().bottom - BarHeight();
}

static void OnKey(WPARAM vk) {
    bool ctrl = GetKeyState(VK_CONTROL) < 0;
    bool video = g.kind == MediaKind::Video;
    RECT rc = ClientRect();
    switch (vk) {
    case 'O': if (ctrl) ShowOpenDialog(); break;
    case 'C': if (ctrl) CopyCurrentImage(); break;
    case 'S': if (ctrl) SaveAsDialog(); break;
    case 'N': if (ctrl) GoHome(); break;
    case 'R': if (ctrl) ToggleRecording(); break;
    case VK_LEFT: if (video) SeekBy(-5); else Navigate(-1); break;
    case VK_RIGHT: if (video) SeekBy(5); else Navigate(1); break;
    case VK_PRIOR: case VK_BACK: Navigate(-1); break;
    case VK_NEXT: Navigate(1); break;
    case VK_HOME: NavigateTo(0); break;
    case VK_END: NavigateTo(static_cast<int>(g.files.size()) - 1); break;
    case VK_SPACE: TogglePlay(); break;
    case VK_UP: if (video) { g.volume = std::min(1.0, g.volume + 0.05); g.muted = false; ApplyVolume(); Invalidate(); } break;
    case VK_DOWN: if (video) { g.volume = std::max(0.0, g.volume - 0.05); ApplyVolume(); Invalidate(); } break;
    case 'M': g.muted = !g.muted; ApplyVolume(); Invalidate(); break;
    case 'F': case VK_F11: case VK_RETURN: ToggleFullscreen(); break;
    case VK_ESCAPE:
        if (g.showHelp) { g.showHelp = false; Invalidate(); }
        else if (g.fullscreen) ToggleFullscreen();
        break;
    case VK_F1: case 'H': g.showHelp = !g.showHelp; Invalidate(); break;
    case '0': case VK_NUMPAD0: FitView(); UpdateTitle(); Invalidate(); break;
    case '1': case VK_NUMPAD1: if (g.imgW) { ActualSize(); UpdateTitle(); Invalidate(); } break;
    case VK_OEM_PLUS: case VK_ADD: ZoomAt(1.25f, rc.right / 2.0f, ViewCenterY()); break;
    case VK_OEM_MINUS: case VK_SUBTRACT: ZoomAt(0.8f, rc.right / 2.0f, ViewCenterY()); break;
    case VK_OEM_COMMA: case VK_OEM_PERIOD:
        if (g.kind == MediaKind::Gif) {
            g.gifPaused = true;
            KillTimer(g.hwnd, TIMER_GIF);
            GifGoto(g.gifIndex + (vk == VK_OEM_PERIOD ? 1 : -1));
            UpdateTitle();
            Invalidate();
        }
        break;
    default: break;
    }
}

static LRESULT CALLBACK VideoWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_LBUTTONUP: PostMessageW(GetParent(hwnd), WM_APP_VIDEO_CLICK, 0, 0); return 0;
    case WM_LBUTTONDBLCLK: PostMessageW(GetParent(hwnd), WM_APP_VIDEO_DBLCLK, 0, 0); return 0;
    default: return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

static LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    static const UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    if (msg == taskbarCreated && taskbarCreated) {  // Explorer restarted: the tray icon is gone
        g.trayAdded = false;
        g.trayRetries = 0;
        TrayAdd();
        return 0;
    }
    switch (msg) {
    case WM_PAINT:
        OnPaint();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_SIZE:
        if (g.rt) g.rt->Resize(D2D1::SizeU(LOWORD(lParam), HIWORD(lParam)));
        if (g.fit) FitView();
        LayoutVideo();
        UpdateTitle();
        FlushPendingNotice();
        Invalidate();
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wParam) != WA_INACTIVE) FlushPendingNotice();
        break;
    case WM_GETMINMAXINFO: {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
        mmi->ptMinTrackSize = { static_cast<LONG>(360 * g.dpi), static_cast<LONG>(260 * g.dpi) };
        return 0;
    }
    case WM_DPICHANGED: {
        g.dpi = HIWORD(wParam) / 96.0f;
        CreateFonts();
        auto* r = reinterpret_cast<RECT*>(lParam);
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (msg == WM_SYSKEYDOWN && wParam != VK_RETURN) break;
        if (msg == WM_SYSKEYDOWN && wParam == VK_RETURN) { ToggleFullscreen(); return 0; }  // Alt+Enter
        OnKey(wParam);
        return 0;
    case WM_MOUSEWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wParam);
        if (g.kind == MediaKind::Video) {
            g.volume = std::clamp(g.volume + (delta > 0 ? 0.05 : -0.05), 0.0, 1.0);
            g.muted = false;
            ApplyVolume();
            Invalidate();
        } else if (g.kind == MediaKind::Image || g.kind == MediaKind::Gif) {
            POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            ScreenToClient(hwnd, &pt);
            ZoomAt(delta > 0 ? 1.25f : 0.8f, static_cast<float>(pt.x), static_cast<float>(pt.y));
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        int x = GET_X_LPARAM(lParam), y = GET_Y_LPARAM(lParam);
        SetFocus(hwnd);
        if (InMediaBar(y)) {
            if (x < BarHeight()) {
                TogglePlay();
            } else {
                g.seeking = true;
                if (g.kind == MediaKind::Gif) KillTimer(hwnd, TIMER_GIF);  // hold the frame while dragging
                SetCapture(hwnd);
                SeekToX(x);
            }
        } else if (g.kind == MediaKind::Image || g.kind == MediaKind::Gif) {
            g.dragging = true;
            g.dragStart = { x, y };
            g.dragOffX = g.offX;
            g.dragOffY = g.offY;
            SetCapture(hwnd);
        }
        return 0;
    }
    case WM_MOUSEMOVE:
        if (g.seeking) {
            SeekToX(GET_X_LPARAM(lParam));
        } else if (g.dragging) {
            g.offX = g.dragOffX + (GET_X_LPARAM(lParam) - g.dragStart.x);
            g.offY = g.dragOffY + (GET_Y_LPARAM(lParam) - g.dragStart.y);
            g.fit = false;
            Invalidate();
        }
        return 0;
    case WM_LBUTTONUP:
    case WM_CAPTURECHANGED:
        if (g.seeking || g.dragging) {
            const bool wasSeeking = g.seeking;
            g.seeking = g.dragging = false;
            if (msg == WM_LBUTTONUP) ReleaseCapture();
            if (wasSeeking && g.kind == MediaKind::Gif && !g.gifPaused) {
                g.gifShownAt = GetTickCount64();
                GifScheduleNext();  // continue playing from the chosen frame
            }
        }
        return 0;
    case WM_LBUTTONDBLCLK:
        if (!InMediaBar(GET_Y_LPARAM(lParam))) ToggleFullscreen();
        return 0;
    case WM_APP_VIDEO_CLICK:
        TogglePlay();
        return 0;
    case WM_APP_VIDEO_DBLCLK:
        ToggleFullscreen();
        return 0;
    case WM_DROPFILES: {
        HDROP drop = reinterpret_cast<HDROP>(wParam);
        UINT len = DragQueryFileW(drop, 0, nullptr, 0);
        if (len) {
            std::wstring p(len + 1, L'\0');
            DragQueryFileW(drop, 0, p.data(), len + 1);
            p.resize(len);
            OpenPath(p);
        }
        DragFinish(drop);
        SetForegroundWindow(hwnd);
        return 0;
    }
    case WM_TIMER:
        if (wParam == TIMER_GIF) {
            KillTimer(hwnd, TIMER_GIF);
            if (g.kind == MediaKind::Gif && !g.gifPaused) {
                GifGoto(g.gifIndex + 1);
                GifScheduleNext();
                Invalidate();
            }
        } else if (wParam == TIMER_VIDEO_UI) {
            // A paused GIF's bar only changes when seeking, which repaints by itself.
            if (g.kind == MediaKind::Gif && g.gifPaused) return 0;
            RECT rc = ClientRect();
            RECT bar{ 0, rc.bottom - static_cast<LONG>(BarHeight()), rc.right, rc.bottom };
            InvalidateRect(hwnd, &bar, FALSE);
        } else if (wParam == TIMER_REC_DONE) {
            KillTimer(hwnd, TIMER_REC_DONE);
            PostMessageW(hwnd, WM_APP_REC_DONE, 0, 0);
        } else if (wParam == TIMER_TRAY) {
            if (g.trayAdded) {
                KillTimer(hwnd, TIMER_TRAY);
            } else if (g.capturing) {
                return 0;  // adding may block: not under the capture overlay
            } else if (++g.trayRetries <= kTrayRetries) {
                TrayAdd();
            } else if (!recorder::Active()) {  // no tray: don't stay unreachable
                KillTimer(hwnd, TIMER_TRAY);
                if (!IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
            }
        } else if (wParam == TIMER_CLOSE) {
            if (g.modal > 0 || g.capturing) return 0;
            KillTimer(hwnd, TIMER_CLOSE);
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        } else if (wParam == TIMER_TOAST) {
            KillTimer(hwnd, TIMER_TOAST);
            g.toast.clear();
            Invalidate();
        }
        return 0;
    case WM_HOTKEY:
        if (g.modal > 0) return 0;  // don't hide the owner of an open dialog/menu or swap its image
        for (const auto& h : kHotkeys)
            if (h.id == static_cast<int>(wParam)) DoCapture(h.mode, false);
        return 0;
    case WM_CONTEXTMENU: {
        POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        if (pt.x == -1 && pt.y == -1) {  // keyboard (Shift+F10 / menu key)
            RECT rc = ClientRect();
            pt = { rc.right / 2, rc.bottom / 2 };
            ClientToScreen(hwnd, &pt);
        } else {
            POINT cp = pt;  // title bar / borders keep the standard window menu
            ScreenToClient(hwnd, &cp);
            RECT rc = ClientRect();
            if (!PtInRect(&rc, cp)) break;
        }
        ShowContextMenu(pt);
        return 0;
    }
    case WM_COMMAND:
        OnCommand(LOWORD(wParam));
        return 0;
    // System move/size loops and the window menu are modal too: no capture hotkeys meanwhile.
    case WM_ENTERSIZEMOVE:
    case WM_ENTERMENULOOP:
        ++g.modal;
        break;
    case WM_EXITSIZEMOVE:
    case WM_EXITMENULOOP:
        if (g.modal > 0) --g.modal;
        break;
    case WM_COPYDATA: {  // a second BeetleView instance forwarded a file to open
        auto* cds = reinterpret_cast<COPYDATASTRUCT*>(lParam);
        if (cds && cds->dwData == 0x42564F50 /* 'BVOP' */ && cds->lpData && cds->cbData >= sizeof(wchar_t)) {
            std::wstring path(static_cast<const wchar_t*>(cds->lpData), cds->cbData / sizeof(wchar_t));
            path.resize(wcsnlen(path.c_str(), path.size()));
            if (!path.empty()) {  // open after SendMessage returns, so the sender isn't blocked by dialogs
                g.pendingOpen = path;
                PostMessageW(hwnd, WM_APP_OPEN_PENDING, 0, 0);
            }
        }
        return TRUE;
    }
    case WM_APP_REC_DONE:
        if (g.modal > 0 || g.capturing) {  // a menu / dialog / capture overlay is open: handle it afterwards
            SetTimer(hwnd, TIMER_REC_DONE, 200, nullptr);
            return 0;
        }
        OnRecordingDone();
        return 0;
    case WM_APP_OPEN_PENDING:
        if (!g.pendingOpen.empty()) {
            std::wstring p;
            p.swap(g.pendingOpen);
            OpenPath(p);
        }
        return 0;
    case WM_APP_MEDIA:
        if (lParam != g.engineGen || !g.engine) return 0;
        switch (wParam) {
        case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA:
            g.videoReady = true;
            g.engine->GetNativeVideoSize(&g.vidW, &g.vidH);
            LayoutVideo();
            Invalidate();
            break;
        case MF_MEDIA_ENGINE_EVENT_ERROR: {
            std::wstring name = (g.fileIndex >= 0) ? fs::path(g.files[g.fileIndex]).filename().wstring() : L"";
            ShowWindow(g.videoWnd, SW_HIDE);
            wchar_t code[64] = L"";
            ComPtr<IMFMediaError> err;
            if (SUCCEEDED(g.engine->GetError(&err)) && err)
                swprintf_s(code, L" [code %u, 0x%08X]", err->GetErrorCode(), static_cast<unsigned>(err->GetExtendedErrorCode()));
            g.errorText = L"동영상을 재생할 수 없습니다 (지원하지 않는 형식/코덱일 수 있습니다)" + std::wstring(code) + L"\n" + name;
            Invalidate();
            break;
        }
        default:
            Invalidate();
            break;
        }
        return 0;
    case WM_SYSCOMMAND:
        // The user's close button / Alt+F4 hides to the tray to keep the capture hotkeys. A plain WM_CLOSE
        // (our "exit" command, taskkill, an installer) really closes.
        if ((wParam & 0xFFF0) == SC_CLOSE && g.set.trayOnClose && g.trayAdded) {
            HideToTray();
            return 0;
        }
        break;
    case WM_DISPLAYCHANGE:
        TrayRefreshIcon();
        break;
    case WM_CLOSE:
        if (g.modal > 0 || g.capturing) {  // e.g. taskkill during a save prompt: finish that first, nothing is lost
            SetTimer(hwnd, TIMER_CLOSE, 300, nullptr);
            return 0;
        }
        if (!ResolveUnsaved()) {
            KillTimer(hwnd, TIMER_CLOSE);  // close requests that came in during the prompt are answered too
            return 0;
        }
        if (recorder::Active()) {  // finish the recording; the file is kept
            recorder::Stop();
            recorder::Result r;
            recorder::Finish(r);
        }
        DestroyWindow(hwnd);
        return 0;
    case WM_QUERYENDSESSION:
        // Ask Windows to wait while WM_ENDSESSION finishes the files.
        if (recorder::Active()) ShutdownBlockReasonCreate(hwnd, L"화면 녹화를 저장하고 있습니다.");
        else if (g.unsaved) ShutdownBlockReasonCreate(hwnd, L"캡처를 저장하고 있습니다.");
        // Only an installer's Restart Manager should start us again (quietly, in the tray). Registering this
        // all the time would also reopen the app at the next sign-in if "restart apps" is on in Windows.
        if (lParam & ENDSESSION_CLOSEAPP) {
            if (!SaveUnsavedQuietly()) {  // refuse: the installer reports us as in use and nothing is lost
                ShutdownBlockReasonDestroy(hwnd);
                return FALSE;
            }
            RegisterApplicationRestart(kRestartArg, RESTART_NO_CRASH | RESTART_NO_HANG | RESTART_NO_REBOOT);
        }
        return TRUE;
    case WM_ENDSESSION:
        // Log-off / shutdown, or an installer's Restart Manager closing us for an upgrade/uninstall
        // (ENDSESSION_CLOSEAPP): finish a recording, keep an unsaved capture and leave without prompts.
        if (wParam) {
            const bool recording = recorder::Active();
            if (recording) recorder::Stop();  // let the encoder finish while the capture is written
            SaveUnsavedQuietly();
            if (recording) {
                recorder::Result r;
                recorder::Finish(r);
            }
            TrayRemove();
            UnregisterCaptureHotkeys();
            ShutdownBlockReasonDestroy(hwnd);
            if (lParam & ENDSESSION_CLOSEAPP) DestroyWindow(hwnd);
        } else {  // cancelled: keep running
            ShutdownBlockReasonDestroy(hwnd);
            UnregisterApplicationRestart();
        }
        return 0;
    case WM_APP_TRAY:
        // NOTIFYICON_VERSION_4: LOWORD(lParam) = event, wParam = anchor point (screen coords).
        switch (LOWORD(lParam)) {
        case NIN_SELECT:     // left click (version 4 sends this instead of a plain button-up)
        case NIN_KEYSELECT:  // Enter / Space on the focused icon
            ShowMainWindow();
            break;
        case WM_CONTEXTMENU:
            if (g.modal == 0 && !g.capturing) ShowContextMenu({ GET_X_LPARAM(wParam), GET_Y_LPARAM(wParam) }, true);
            break;
        default:
            break;
        }
        return 0;
    case WM_DESTROY:
        TrayRemove();
        UnregisterCaptureHotkeys();
        CloseMedia();
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nShow) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    {
        int n = 0;
        LPWSTR* args = CommandLineToArgvW(GetCommandLineW(), &n);
        const std::wstring arg = args && n > 1 ? args[1] : L"";
        if (args) LocalFree(args);
        if (_wcsicmp(arg.c_str(), kCleanupArg) == 0) {
            UninstallCleanup();
            return 0;
        }
        if (_wcsicmp(arg.c_str(), kCleanupUndoArg) == 0) {
            UninstallRollback();
            return 0;
        }
        // An elevated installer may restart us elevated, which would block drag & drop from Explorer.
        if (_wcsicmp(arg.c_str(), kRestartArg) == 0 && IsElevated() && RelaunchAsShellUser()) return 0;
    }

    // Single instance: the capture hotkeys can only belong to one process, so a second launch
    // hands its file to the running window and exits.
    HANDLE instanceMutex = CreateMutexW(nullptr, FALSE, L"Local\\BeetleView.SingleInstance");
    if (instanceMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = nullptr;
        for (int i = 0; i < 20 && !existing; ++i) {  // the first instance may still be starting
            existing = FindWindowW(kMainClass, nullptr);
            if (!existing) Sleep(100);
        }
        if (existing) {
            int n = 0;
            LPWSTR* args = CommandLineToArgvW(GetCommandLineW(), &n);
            const bool trayOnly = args && n > 1 && IsTrayStart(args[1]);
            if (args && n > 1 && args[1][0] != L'\0' && !trayOnly) {
                std::error_code ec;
                std::wstring full = fs::absolute(fs::path(args[1]), ec).wstring();
                if (ec) full = args[1];
                COPYDATASTRUCT cds{ 0x42564F50, static_cast<DWORD>((full.size() + 1) * sizeof(wchar_t)),
                                    const_cast<wchar_t*>(full.c_str()) };
                SendMessageTimeoutW(existing, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cds), SMTO_ABORTIFHUNG, 3000, nullptr);
            }
            if (args) LocalFree(args);
            if (!trayOnly) {  // a normal launch brings the (possibly tray-hidden) window back
                if (!IsWindowVisible(existing)) ShowWindow(existing, SW_SHOW);
                if (IsIconic(existing)) ShowWindow(existing, SW_RESTORE);
                SetForegroundWindow(existing);
            }
            CloseHandle(instanceMutex);
            return 0;
        }
    }

    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
    MFStartup(MF_VERSION);

    D2D1_FACTORY_OPTIONS opts{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &opts,
            reinterpret_cast<void**>(g.d2d.GetAddressOf()))) ||
        FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(g.dwrite.GetAddressOf()))) ||
        FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g.wic)))) {
        MessageBoxW(nullptr, L"그래픽 구성 요소를 초기화할 수 없습니다.", kAppName, MB_ICONERROR);
        return 1;
    }

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = static_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
        GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
    wc.lpszClassName = kMainClass;
    RegisterClassExW(&wc);

    WNDCLASSEXW vc{ sizeof(vc) };
    vc.style = CS_DBLCLKS;
    vc.lpfnWndProc = VideoWndProc;
    vc.hInstance = hInst;
    vc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    vc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    vc.lpszClassName = kVideoClass;
    RegisterClassExW(&vc);

    g.dpi = GetDpiForSystem() / 96.0f;
    g.hwnd = CreateWindowExW(WS_EX_ACCEPTFILES, kMainClass, kAppName, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, static_cast<int>(1100 * g.dpi), static_cast<int>(750 * g.dpi),
        nullptr, nullptr, hInst, nullptr);
    if (!g.hwnd) return 1;
    g.dpi = GetDpiForWindow(g.hwnd) / 96.0f;
    CreateFonts();
    LoadSettings();
    BOOL noAnim = TRUE;  // hide/show instantly so captures never contain a fading viewer window
    DwmSetWindowAttribute(g.hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &noAnim, sizeof(noAnim));

    g.videoWnd = CreateWindowExW(0, kVideoClass, nullptr, WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 1, 1,
        g.hwnd, nullptr, hInst, nullptr);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const bool startInTray = argv && argc > 1 && IsTrayStart(argv[1]);

    TrayAdd();
    if (!startInTray) {  // if the tray isn't ready yet, stay hidden: TrayAdd keeps retrying
        ShowWindow(g.hwnd, nShow);
        UpdateWindow(g.hwnd);
    }
    HWINEVENTHOOK fgHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, OnForegroundChanged,
        0, 0, WINEVENT_OUTOFCONTEXT);
    RegisterCaptureHotkeys();
    if (HasRunEntry()) WriteRunEntry();  // keep the Run entry pointing at this exe (moved / reinstalled)

    if (argv) {
        if (argc > 1 && argv[1][0] != L'\0' && !startInTray) OpenPath(argv[1]);
        LocalFree(argv);
    }

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }

    if (fgHook) UnhookWinEvent(fgHook);
    g = App{};  // release COM objects before shutdown
    MFShutdown();
    CoUninitialize();
    if (instanceMutex) CloseHandle(instanceMutex);
    return 0;
}
