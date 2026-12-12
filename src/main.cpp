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
#include <dcomp.h>
#include <dxgiformat.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <imm.h>
#include <shellscalingapi.h>

#include "annotate.h"
#include "capture.h"
#include "duration.h"
#include "hotkeys.h"
#include "recorder.h"
#include "theme.h"
#include "trim.h"
#include "version.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "shcore.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "dcomp.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "imm32.lib")

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

#define HR(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) return hr_; } while (0)

static const wchar_t* kAppName = L"BeetleView";
static const wchar_t* kMainClass = L"BeetleViewMain";
static const wchar_t* kVideoClass = L"BeetleViewVideo";
static const wchar_t* kNoticeClass = L"BeetleViewNotice";

constexpr UINT WM_APP_MEDIA = WM_APP + 1;        // wParam = MF event, lParam = generation
constexpr UINT WM_APP_VIDEO_CLICK = WM_APP + 2;
constexpr UINT WM_APP_VIDEO_DBLCLK = WM_APP + 3;
constexpr UINT WM_APP_OPEN_PENDING = WM_APP + 4;  // open g.pendingOpen (forwarded by another instance)
constexpr UINT WM_APP_REC_DONE = WM_APP + 5;      // the screen recorder finished (call recorder::Finish)
constexpr UINT WM_APP_TRAY = WM_APP + 6;          // notification-area icon events
constexpr UINT WM_APP_TRIM_DONE = WM_APP + 8;     // the thread saving a part of a video has finished
constexpr UINT WM_APP_TEXT_END = WM_APP + 7;      // finish the text being typed: wParam = keep it, lParam = its edit control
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
constexpr UINT_PTR TIMER_TRIM = 21;   // shows how far saving a part of a video is
constexpr UINT_PTR TIMER_RANGE = 20;  // keeps the playback inside the chosen part of the video
constexpr UINT_PTR TIMER_TRAY = 5;      // retry adding the tray icon (Explorer may still be starting at sign-in)
constexpr UINT_PTR TIMER_OPEN = 8;      // retry WM_APP_OPEN_PENDING, likewise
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
    ID_DEFAULT_APP, ID_UNREGISTER_TYPES,
    ID_EDIT, ID_OPT_EDIT, ID_SAVE_EDITS, ID_REVEAL,
    ID_ROTATE_LEFT, ID_ROTATE_RIGHT,
    ID_RANGE, ID_RANGE_START, ID_RANGE_END, ID_SAVE_RANGE,
    ID_REC_SOUND, ID_REC_MIC, ID_REC_LIMIT_OFF, ID_REC_LIMIT_ASK,
    ID_PRTSC_SETTINGS,
    ID_SAVE_ALL, ID_CLOSE_TAB, ID_CLOSE_SAVED, ID_OPT_ONSCREEN,
    ID_DELAY_BASE = 200,   // + index into kDelays
    ID_FIXED_BASE = 220,   // + index into kFixedSizes
    ID_FPS_BASE = 240,     // + index into kFps
    ID_LIMIT_BASE = 260,   // + index into kLimits
};

static const int kLimits[] = { 60, 300, 600, 1800, 3600, 7200 };  // recording timer, seconds
static const int kDelays[] = { 0, 3, 5, 10 };
static const int kFps[] = { 10, 15, 24, 30, 60 };
static const SIZE kFixedSizes[] = { { 320, 240 }, { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1280, 720 }, { 1920, 1080 } };

enum class MediaKind { None, Image, Gif, Video };

struct Settings {
    int delaySec = 0;
    bool hideWindow = true;
    bool autoSave = false;           // save captures to saveFolder without asking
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
    bool recSound = true, recMic = false;
    int recLimit = 0;                // seconds after which a recording ends by itself (0 = never)
    std::wstring recordFolder;
    // Tray
    bool trayOnClose = true;         // the close button hides to the tray instead of quitting
    bool editAfterCapture = true;    // open the editing tools on a new capture
    bool editOnScreen = false;       // ... for a region: on the screen instead of in the window
    int editColor = 0;               // index into kEditColors
    int editSize = 1;                // 0..2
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
enum class EditDrag { None, Draw, Move, Grip, Crop };

// A tab: a capture, or what was opened from disk (at most one tab, which browses the folder).
// The one on screen lives in App; of its entry in App::tabs only `capture` and `name` are up to date.
struct Page {
    bool capture = false;
    std::wstring name;               // of a capture: when it was taken
    std::vector<std::wstring> files; // a capture: its file once it is saved
    int fileIndex = -1;
    MediaKind kind = MediaKind::None;
    bool edit = false;
    // Image
    ComPtr<IWICBitmap> image, original;
    POINT origin{};
    annotate::Doc doc;
    unsigned fileRev = 0, fileCrop = 0, turnRev = 0;
    int imageTurns = 0;
    bool unsaved = false;            // a capture without a file
    bool fit = true;
    float scale = 1, offX = 0, offY = 0;
    // GIF / video: loaded again when the tab is shown
    int turns = 0;
    bool rangeOn = false, paused = false;
    double rangeA = 0, rangeB = 0, videoPos = 0;
    int gifFrame = 0;
};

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
    ComPtr<IDWriteTextFormat> fontUi, fontUiCenter, fontCenter, fontTitle, fontBar, fontIcon, fontSmall, fontTab, fontIconSmall;

    // Tabs
    std::vector<Page> tabs;
    int tab = -1;                    // the one on screen; -1 = start screen, or a capture being edited on the screen
    int tabFirst = 0;                // first one shown when there are too many for the window
    int hotTab = -1;                 // under the mouse
    bool hotTabClose = false;        // ... on its close button

    // Folder navigation
    std::vector<std::wstring> files;
    int fileIndex = -1;

    MediaKind kind = MediaKind::None;
    std::wstring errorText;
    bool showHelp = false;

    // Shared image view
    ComPtr<ID2D1Bitmap> emblem;      // app icon on the start screen
    ComPtr<ID2D1Bitmap> bitmap;
    UINT imgW = 0, imgH = 0;         // as shown (a turned GIF: after turning)
    int turns = 0;                   // quarter turns clockwise: GIF and video only, an image is turned itself
    int imageTurns = 0;              // made by the last change of `doc`, if that was turning the image
    unsigned turnRev = 0;            // ... which is this revision
    bool fit = true;
    float scale = 1.0f, offX = 0, offY = 0;
    bool dragging = false;
    POINT dragStart{};
    float dragOffX = 0, dragOffY = 0;
    bool dragOutReady = false;       // dragging the image now means dragging a copy out, not moving it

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
    ComPtr<IDCompositionDevice> dcomp;         // the engine draws into a visual, which can be turned ...
    ComPtr<IDCompositionTarget> videoTarget;
    ComPtr<IDCompositionVisual> videoRoot;     // ... null: directly into videoWnd, without turning
    LONG_PTR engineGen = 0;
    bool videoReady = false;
    double resumeAt = -1;            // where to continue once the video is loaded (< 0: from the start)
    DWORD vidW = 0, vidH = 0;
    bool seeking = false;
    // The chosen part of the video, played over and over
    bool rangeOn = false;
    double rangeA = 0, rangeB = 0;   // seconds
    int rangeDrag = 0;               // RANGE_... part being dragged
    double rangeGrab = 0, rangeA0 = 0, rangeB0 = 0;  // where the drag started
    bool rangeWasPlaying = false, rangeMoved = false;
    double rangeAt = 0;              // position before the drag
    bool rangeFree = false;          // the user went past the end: play on instead of jumping back
    double rangeSeek = -1;           // position to show as soon as the engine has finished the last seek
    // Saving a part of a video
    std::unique_ptr<trim::Job> trimJob;
    std::thread trimThread;
    // Text on top of the video, which covers what the main window draws
    HWND noticeWnd = nullptr;
    std::wstring notice;
    HFONT noticeFont = nullptr;
    float noticeDpi = 0;
    bool muted = false;
    double volume = 0.8;

    // Fullscreen
    bool fullscreen = false;
    WINDOWPLACEMENT prevPlacement{ sizeof(WINDOWPLACEMENT) };

    // Editing (annotations stay visible after leaving edit mode)
    annotate::Doc doc;
    annotate::Pixels pixels;         // of `image`, for the mosaic
    bool edit = false;
    unsigned fileRev = 0;            // doc revision that the file on screen contains
    unsigned fileCrop = 0;           // ... and its doc.CropRev()
    int nudgeItem = -1;
    unsigned nudgeRev = 0;           // doc revision made by the last arrow key move (0 = none)
    annotate::Tool tool = annotate::Tool::Rect;
    int selItem = -1;                // selected annotation
    // Cropping: `image` is the cropped one from then on; undo goes back through doc.Image() to `original`.
    ComPtr<IWICBitmap> original;     // set once something was cropped
    POINT origin{};                  // corner of `image` in `original`
    annotate::Tool toolBeforeCrop = annotate::Tool::Rect;
    bool cropSet = false;            // an area is marked
    RECT crop{};                     // image pixels
    bool cropSetBefore = false;      // state when the drag started
    RECT cropBefore{};
    bool cropButtonPressed = false;  // by the last click
    int cropGrab = 0;                // CROP_... parts being dragged
    D2D1_POINT_2F cropAnchor{};
    int hotButton = -1;              // toolbar button under the mouse
    int hotTop = -1;                 // the same for the bar at the top
    bool topPressed = false;         // the last click went to the bar at the top or closed the help
    ULONGLONG helpClickAt = 0;       // when a click closed the help
    EditDrag editDrag = EditDrag::None;
    annotate::Item draft;            // shape being drawn
    int grip = 0;
    bool dragRecorded = false;       // this drag already has its undo step
    D2D1_POINT_2F dragLast{};
    HWND textEdit = nullptr;         // edit control while typing text
    HFONT textFont = nullptr;
    annotate::Item textDraft;
    int textItem = -1;               // existing item being retyped, -1 = new text
    // Editing a region capture on the screen: the window covers all monitors without a frame, showing the
    // darkened screen with the capture at its own place. `capturing` stays set until it ends.
    struct InPlace {
        bool on = false;
        RECT area{}, mon{};              // the capture / the monitor it is on, client coordinates
        capture::Image backdrop;
        ComPtr<ID2D1Bitmap> bitmap;
        WINDOWPLACEMENT placement{ sizeof(WINDOWPLACEMENT) };  // of the viewer, to go back to
        bool wasVisible = false;
        int tab = -1;                     // what the viewer was showing
        bool fullscreen = false;
        std::wstring name;                // of the capture
    } inplace;
    std::vector<std::wstring> ownCaptures;  // files written by captures in this session

    // Capture
    Settings set;
    bool capturing = false;
    bool unsaved = false;            // showing a capture that has not been saved to a file
    int modal = 0;                   // >0 while a dialog / menu / message box is open
    std::wstring pendingOpen;        // file forwarded by a second instance
    std::wstring recNotes;           // captures taken during a recording, reported when it ends
    capture::LastCapture lastCap;
    bool trayAdded = false;
    int trayRetries = 0;
    std::wstring balloonFile;        // a click on the balloon shows this file in its folder
    bool balloonPrtSc = false;       // a click on the balloon explains how to free the PrtSc key
    recorder::Options recStarted;    // how the current recording was started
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
    ModalScope() { ++g.modal; hotkeys::LetThrough(true); }
    ~ModalScope() { --g.modal; hotkeys::LetThrough(g.modal > 0); }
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

static const wchar_t* const kImageExts[] = { L".jpg", L".jpeg", L".jpe", L".jfif", L".png", L".bmp", L".dib",
        L".tif", L".tiff", L".ico", L".webp", L".heic", L".heif", L".avif", L".jxr", L".wdp", L".dds" };
static const wchar_t* const kVideoExts[] = { L".mp4", L".m4v", L".mov", L".wmv", L".avi", L".mkv", L".webm",
        L".mpg", L".mpeg", L".ts", L".m2ts", L".mts", L".3gp", L".3g2", L".asf" };

static MediaKind KindFromPath(const std::wstring& path) {
    std::wstring ext = ToLower(fs::path(path).extension().wstring());
    if (ext == L".gif") return MediaKind::Gif;
    for (auto e : kImageExts) if (ext == e) return MediaKind::Image;
    for (auto e : kVideoExts) if (ext == e) return MediaKind::Video;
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

// With tenths, for choosing a part of a video: "1:02.3".
static std::wstring FormatTenths(double sec) {
    const long long t = std::llround(std::max(0.0, sec) * 10);
    wchar_t buf[32];
    if (t >= 36000) swprintf_s(buf, L"%lld:%02lld:%02lld.%lld", t / 36000, t / 600 % 60, t / 10 % 60, t % 10);
    else swprintf_s(buf, L"%lld:%02lld.%lld", t / 600, t / 10 % 60, t % 10);
    return buf;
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

// Menus, name and version, "about" and help along the top, also on the start screen. Full screen shows only the picture.
static float TopBarHeight() { return g.fullscreen || g.inplace.on ? 0.0f : std::round(32.0f * g.dpi); }

static float TopInset();  // what the bars at the top take: the above, and the toolbar while editing
static void EndTextEdit(bool keep);
static void ShowToast(const std::wstring& text);
static bool FinishInput();
static void InPlaceSave();
static void InPlaceCopy();
static void InPlaceCancel();
static void DragOut();
static bool EditsUnsaved();
static bool CroppedSinceFile();
static std::wstring EditedName(const std::wstring& stem, bool cropped);
static float TabBarHeight();
static bool CaptureTab();
static void StepTab(int delta);
static void ActivateTab(int i);
static void StashActive();
static int ViewerTab();
static void ApplySaved(const std::wstring& path);
static void FileWritten(const std::wstring& path, int writer);
static std::wstring CaptureName();

static RECT ClientRect() {
    RECT rc{};
    GetClientRect(g.hwnd, &rc);
    return rc;
}

// Vertical centre of the image area (between the bars at the top and the media bar, if any).
static float ViewCenterY() {
    RECT rc = ClientRect();
    return (TopInset() + rc.bottom - (HasMediaBar() ? BarHeight() : 0.0f)) / 2.0f;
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
        if (EditsUnsaved()) t += L" *";
        if (!CaptureTab()) t += L"  (" + std::to_wstring(g.fileIndex + 1) + L"/" + std::to_wstring(g.files.size()) + L")";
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
    const float top = TopInset();
    float vw = static_cast<float>(rc.right), vh = std::max(1.0f, rc.bottom - top - (HasMediaBar() ? BarHeight() : 0.0f));
    float s = std::min(vw / g.imgW, vh / g.imgH);
    if (s > 1.0f) s = 1.0f;  // don't upscale small images when fitting
    if (s <= 0) s = 1.0f;
    g.scale = s;
    g.offX = (vw - g.imgW * s) / 2;
    g.offY = top + (vh - g.imgH * s) / 2;
    g.fit = true;
}

static void ActualSize() {
    RECT rc = ClientRect();
    g.scale = 1.0f;
    g.offX = (rc.right - static_cast<float>(g.imgW)) / 2;
    g.offY = ViewCenterY() - static_cast<float>(g.imgH) / 2;
    g.fit = false;
}

// Maps a w x h picture at (0, 0) to the place it takes after turning it, again with its corner at (0, 0).
static D2D1_MATRIX_3X2_F TurnMatrix(int turns, float w, float h) {
    switch (turns & 3) {
    case 1: return { 0, 1, -1, 0, h, 0 };
    case 2: return { -1, 0, 0, -1, w, h };
    case 3: return { 0, -1, 1, 0, 0, w };
    default: return { 1, 0, 0, 1, 0, 0 };
    }
}

static WICBitmapTransformOptions TurnOption(int turns) {
    static const WICBitmapTransformOptions opt[] = { WICBitmapTransformRotate0, WICBitmapTransformRotate90, WICBitmapTransformRotate180,
        WICBitmapTransformRotate270 };
    return opt[turns & 3];
}

// Size of the GIF itself (= of `canvas`), however it is turned.
static UINT GifW() { return g.turns & 1 ? g.imgH : g.imgW; }
static UINT GifH() { return g.turns & 1 ? g.imgW : g.imgH; }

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

    const UINT W = GifW(), H = GifH();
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
        const UINT W = GifW(), H = GifH();
        for (UINT y = f.top; y < std::min(f.top + f.height, H); ++y)
            for (UINT x = f.left; x < std::min(f.left + f.width, W); ++x)
                g.canvas[static_cast<size_t>(y) * W + x] = 0;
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
    if (g.kind != MediaKind::Video || !g.videoReady || !g.vidW || !g.vidH || g.showHelp || !g.errorText.empty()) {  // the help would be behind it
        ShowWindow(g.videoWnd, SW_HIDE);
        return;
    }
    RECT rc = ClientRect();
    float vw = static_cast<float>(rc.right);
    const float top = TopInset();
    float vh = std::max(1.0f, rc.bottom - top - BarHeight());
    const bool side = (g.turns & 1) != 0;
    const float s = side ? std::min(vw / g.vidH, vh / g.vidW) : std::min(vw / g.vidW, vh / g.vidH);
    const int pw = std::max(1, static_cast<int>(std::lround(g.vidW * s)));  // the picture before turning
    const int ph = std::max(1, static_cast<int>(std::lround(g.vidH * s)));
    const int w = side ? ph : pw, h = side ? pw : ph;
    int x = static_cast<int>((vw - w) / 2), y = static_cast<int>(top + (vh - h) / 2);
    SetWindowPos(g.videoWnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);

    ComPtr<IMFMediaEngineEx> ex;
    if (g.engine && SUCCEEDED(g.engine.As(&ex))) {
        RECT dst{ 0, 0, pw, ph };
        MFARGB border{ 0, 0, 0, 255 };
        ex->UpdateVideoStream(nullptr, &dst, &border);
    }
    if (g.videoRoot) {
        g.videoRoot->SetTransform(TurnMatrix(g.turns, static_cast<float>(pw), static_cast<float>(ph)));
        g.dcomp->Commit();
    }
}

// A visual inside videoWnd for the engine to draw into. Null if that isn't possible.
static ComPtr<IDCompositionVisual> CreateVideoVisual() {
    g.videoRoot.Reset();
    if (!g.dcomp && FAILED(DCompositionCreateDevice(nullptr, IID_PPV_ARGS(&g.dcomp)))) return nullptr;
    if (!g.videoTarget && FAILED(g.dcomp->CreateTargetForHwnd(g.videoWnd, TRUE, &g.videoTarget))) return nullptr;
    ComPtr<IDCompositionVisual> root, video;
    if (FAILED(g.dcomp->CreateVisual(&root)) || FAILED(g.dcomp->CreateVisual(&video)) || FAILED(root->AddVisual(video.Get(), TRUE, nullptr)) ||
        FAILED(g.videoTarget->SetRoot(root.Get())))
        return nullptr;
    g.dcomp->Commit();
    g.videoRoot = root;
    return video;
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
    if (const ComPtr<IDCompositionVisual> visual = CreateVideoVisual())
        HR(attr->SetUnknown(MF_MEDIA_ENGINE_PLAYBACK_VISUAL, visual.Get()));
    else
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
            if (g.engine->IsEnded()) {
                g.engine->SetCurrentTime(g.rangeOn ? g.rangeA : 0);
                g.rangeFree = false;
            }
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
    t = std::max(0.0, t);
    g.engine->SetCurrentTime(t);
    g.rangeFree = g.rangeOn && t >= g.rangeB;
    Invalidate();
}

// Track geometry of the video control bar (shared by drawing and hit-testing).
static void TrackRange(float& x0, float& x1) {
    RECT rc = ClientRect();
    float H = BarHeight();
    x0 = H + 6 * g.dpi;
    x1 = rc.right - H * (g.kind == MediaKind::Video ? 3 : 1) - 210 * g.dpi;  // time and the buttons
    if (x1 < x0 + 40 * g.dpi) x1 = x0 + 40 * g.dpi;
}

// --- A part of the video, repeated ---
enum : int { RANGE_START = 1, RANGE_END, RANGE_ALL };
constexpr double kMinRange = 0.2;

static double VideoLength() {
    const double d = g.kind == MediaKind::Video && g.engine && g.videoReady ? g.engine->GetDuration() : 0;
    return std::isfinite(d) ? d : 0;
}

static void ClearRange() {
    g.rangeOn = false;
    g.rangeDrag = 0;
    g.rangeSeek = -1;
    KillTimer(g.hwnd, TIMER_RANGE);
}

static void SetRange(double a, double b) {
    g.rangeA = a;
    g.rangeB = b;
    g.rangeOn = true;
    g.rangeFree = false;
    SetTimer(g.hwnd, TIMER_RANGE, 10, nullptr);
    Invalidate();
}

static std::wstring RangeText() {
    return FormatTenths(g.rangeA) + L" ~ " + FormatTenths(g.rangeB) + L"  (" + FormatTenths(g.rangeB - g.rangeA) + L")";
}

// Starts with ten seconds from the current position (or what the video has).
static void ToggleRange() {
    if (g.rangeOn) {
        ClearRange();
        ShowToast(L"구간 반복을 껐습니다.");
        return;
    }
    const double len = VideoLength();
    if (len < kMinRange) return ShowToast(L"동영상을 열었을 때 구간을 반복할 수 있습니다.");
    const double part = std::min(10.0, len), a = std::clamp(g.engine->GetCurrentTime(), 0.0, len - part);
    SetRange(a, a + part);
    ShowToast(L"구간 반복  " + RangeText() + L"\n아래 막대에서 양 끝을 끌면 시작·종료, 가운데를 끌면 전체가 이동합니다.");
}

// Puts the start or the end at the current position.
static void SetRangeHere(bool start) {
    const double len = VideoLength();
    if (len < kMinRange) return ShowToast(L"동영상을 열었을 때 구간을 정할 수 있습니다.");
    const double t = std::clamp(g.engine->GetCurrentTime(), 0.0, len);
    double a = g.rangeOn ? g.rangeA : 0, b = g.rangeOn ? g.rangeB : len;
    if (start) {
        a = std::min(t, len - kMinRange);
        if (b < a + kMinRange) b = len;  // after the old end: a new part begins here
    } else {
        b = std::max(t, kMinRange);
        if (a > b - kMinRange) a = 0;
    }
    SetRange(a, b);
    ShowToast(L"구간 반복  " + RangeText());
}

// Shows `t` now, or once the engine has finished the seek it is busy with.
static void RangePreview(double t) {
    g.rangeSeek = t;
    if (!g.engine || g.engine->IsSeeking()) return;
    g.engine->SetCurrentTime(t);
    g.rangeSeek = -1;
}

static void OnRangeTimer() {
    if (!g.rangeOn || !g.engine || !g.videoReady) return;
    if (g.rangeSeek >= 0) return RangePreview(g.rangeSeek);
    if (g.rangeDrag || g.seeking || g.engine->IsPaused() || g.engine->IsSeeking()) return;
    if (g.engine->IsEnded() || (!g.rangeFree && g.engine->GetCurrentTime() >= g.rangeB)) {
        g.rangeFree = false;
        const bool ended = g.engine->IsEnded() != FALSE;
        g.engine->SetCurrentTime(g.rangeA);
        if (ended) g.engine->Play();
    }
}

// The part is drawn in a lane of its own above the track: the track below still seeks.
static float RangeLaneHeight() { return std::round(17 * g.dpi); }

static void RangeOnScreen(float& xa, float& xb) {
    float x0, x1;
    TrackRange(x0, x1);
    const double len = std::max(VideoLength(), kMinRange);
    xa = x0 + static_cast<float>((x1 - x0) * std::clamp(g.rangeA / len, 0.0, 1.0));
    xb = x0 + static_cast<float>((x1 - x0) * std::clamp(g.rangeB / len, 0.0, 1.0));
}

// The handles lie outside the part, so that even a short one can be grabbed in the middle.
static int RangeHit(int x, int y) {
    const float top = ClientRect().bottom - BarHeight();
    if (!g.rangeOn || VideoLength() <= 0 || !g.errorText.empty() || y < top || y >= top + RangeLaneHeight()) return 0;
    float xa, xb;
    RangeOnScreen(xa, xb);
    const float grip = 12 * g.dpi;
    if (x < xa - grip || x > xb + grip) return 0;
    return x < xa ? RANGE_START : x > xb ? RANGE_END : RANGE_ALL;
}

static double TimeAtX(int x) {
    float x0, x1;
    TrackRange(x0, x1);
    return (x - x0) / (x1 - x0) * VideoLength();
}

static void RangeDown(int x, int part) {
    g.rangeDrag = part;
    g.rangeGrab = TimeAtX(x);
    g.rangeA0 = g.rangeA;
    g.rangeB0 = g.rangeB;
    g.rangeMoved = false;
    g.rangeAt = g.engine->GetCurrentTime();
    g.rangeWasPlaying = !g.engine->IsPaused() && !g.engine->IsEnded();
    g.engine->Pause();
    SetCapture(g.hwnd);
    Invalidate();
}

static void RangeMove(int x) {
    const double len = VideoLength(), d = TimeAtX(x) - g.rangeGrab;
    if (d == 0 && !g.rangeMoved) return;  // Windows also reports moves that are none
    g.rangeMoved = true;
    if (g.rangeDrag == RANGE_START) {
        g.rangeA = std::clamp(g.rangeA0 + d, 0.0, std::max(0.0, g.rangeB - kMinRange));
    } else if (g.rangeDrag == RANGE_END) {
        g.rangeB = std::clamp(g.rangeB0 + d, std::min(len, g.rangeA + kMinRange), len);
    } else {
        const double part = g.rangeB0 - g.rangeA0;
        g.rangeA = std::clamp(g.rangeA0 + d, 0.0, std::max(0.0, len - part));
        g.rangeB = g.rangeA + part;
    }
    RangePreview(g.rangeDrag == RANGE_END ? g.rangeB : g.rangeA);
    Invalidate();
}

static void RangeUp(bool keep) {
    if (!g.rangeDrag) return;
    g.rangeDrag = 0;
    if (!keep) {
        g.rangeA = g.rangeA0;
        g.rangeB = g.rangeB0;
    }
    if (g.engine) {
        if (g.rangeA == g.rangeA0 && g.rangeB == g.rangeB0) {  // cancelled or just a click: back to where it was
            if (g.rangeMoved) {
                g.rangeSeek = -1;
                g.engine->SetCurrentTime(g.rangeAt);
            }
        } else {
            g.rangeFree = false;
            if (g.rangeWasPlaying) {
                g.rangeSeek = -1;
                g.engine->SetCurrentTime(g.rangeA);
            }
        }
        if (g.rangeWasPlaying && IsWindowVisible(g.hwnd)) g.engine->Play();
    }
    Invalidate();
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
    g.rangeFree = g.rangeOn && r * dur >= g.rangeB;
    Invalidate();
}

// ---------------------------------------------------------------------------
// Loading / navigation
// ---------------------------------------------------------------------------
static void CloseMedia() {
    EndTextEdit(false);
    g.doc.Clear();
    g.fileRev = g.fileCrop = g.nudgeRev = 0;
    g.edit = false;
    g.selItem = g.hotButton = -1;
    g.editDrag = EditDrag::None;
    KillTimer(g.hwnd, TIMER_GIF);
    KillTimer(g.hwnd, TIMER_VIDEO_UI);
    if (g.engine) {
        g.engine->Shutdown();
        g.engine.Reset();
    }
    ShowWindow(g.videoWnd, SW_HIDE);
    g.videoReady = false;
    g.resumeAt = -1;
    ClearRange();
    g.vidW = g.vidH = 0;
    g.turns = g.imageTurns = 0;
    g.turnRev = 0;
    g.seeking = false;

    g.bitmap.Reset();
    g.image.Reset();
    g.pixels.SetImage(nullptr);
    g.original.Reset();
    g.origin = {};
    g.cropSet = false;
    if (g.tool == annotate::Tool::Crop) g.tool = g.toolBeforeCrop;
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

// Opens a file in the tab for files; captures keep theirs.
static void OpenPath(const std::wstring& path) {
    const int viewer = ViewerTab();
    if (viewer < 0) {
        StashActive();
        g.tabs.emplace_back();
        g.tab = static_cast<int>(g.tabs.size()) - 1;
    } else {
        if (viewer != g.tab && g.tabs[viewer].image && g.tabs[viewer].doc.Dirty()) ActivateTab(viewer);  // to ask about its edits
        if (viewer == g.tab) {
            if (!ResolveUnsaved()) return;
        } else {
            StashActive();
            g.tab = viewer;
        }
    }
    ActivateTab(g.tab);  // only scrolls to it
    BuildFileList(path);
    LoadCurrent();
}

static void Navigate(int delta) {
    if (CaptureTab()) return StepTab(delta);
    int n = static_cast<int>(g.files.size());
    if (n == 0 || !ResolveUnsaved()) return;
    g.fileIndex = ((g.fileIndex + delta) % n + n) % n;
    LoadCurrent();
}

static void NavigateTo(int index) {
    if (CaptureTab()) return ActivateTab(index ? static_cast<int>(g.tabs.size()) - 1 : 0);
    if (g.files.empty() || !ResolveUnsaved()) return;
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
            g.fullscreen = true;  // first: WM_SIZE lays out the view accordingly
            SetWindowLongW(g.hwnd, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
            SetWindowPos(g.hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        }
    } else {
        g.fullscreen = false;
        SetWindowLongW(g.hwnd, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(g.hwnd, &g.prevPlacement);
        SetWindowPos(g.hwnd, nullptr, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
}

// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------
static HRESULT CreateFonts() {
    g.fontUi.Reset(); g.fontUiCenter.Reset(); g.fontCenter.Reset(); g.fontTitle.Reset(); g.fontBar.Reset(); g.fontIcon.Reset();
    g.fontSmall.Reset(); g.fontTab.Reset(); g.fontIconSmall.Reset();
    const wchar_t* face = L"Malgun Gothic";
    HR(g.dwrite->CreateTextFormat(face, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 14.0f * g.dpi, L"ko-kr", &g.fontUi));
    HR(g.dwrite->CreateTextFormat(face, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 13.0f * g.dpi, L"ko-kr", &g.fontUiCenter));
    g.fontUiCenter->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    g.fontUiCenter->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    HR(g.dwrite->CreateTextFormat(face, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 15.0f * g.dpi, L"ko-kr", &g.fontCenter));
    g.fontCenter->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    g.fontCenter->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    HR(g.dwrite->CreateTextFormat(L"Georgia", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 38.0f * g.dpi, L"ko-kr", &g.fontTitle));
    g.fontTitle->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    HR(g.dwrite->CreateTextFormat(face, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 13.0f * g.dpi, L"ko-kr", &g.fontBar));
    g.fontBar->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    g.fontBar->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    HR(g.dwrite->CreateTextFormat(L"Segoe MDL2 Assets", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 16.0f * g.dpi, L"ko-kr", &g.fontIcon));
    g.fontIcon->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    g.fontIcon->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    HR(g.dwrite->CreateTextFormat(L"Segoe MDL2 Assets", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 10.0f * g.dpi, L"ko-kr", &g.fontIconSmall));
    g.fontIconSmall->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    g.fontIconSmall->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    HR(g.dwrite->CreateTextFormat(face, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 10.5f * g.dpi, L"ko-kr", &g.fontSmall));
    g.fontSmall->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    g.fontSmall->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    g.fontSmall->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    HR(g.dwrite->CreateTextFormat(face, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 12.5f * g.dpi, L"ko-kr", &g.fontTab));
    g.fontTab->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    g.fontTab->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    ComPtr<IDWriteInlineObject> dots;
    if (SUCCEEDED(g.dwrite->CreateEllipsisTrimmingSign(g.fontTab.Get(), &dots))) {
        const DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        g.fontTab->SetTrimming(&trim, dots.Get());
    }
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
    g.emblem.Reset();
    g.inplace.bitmap.Reset();
    g.bitmap.Reset();
    g.brush.Reset();
    g.dc.Reset();
    g.rt.Reset();
}

static void EnsureBitmap() {
    const capture::Image& back = g.inplace.backdrop;
    if (g.inplace.on && !g.inplace.bitmap && !back.pixels.empty())
        g.rt->CreateBitmap(D2D1::SizeU(back.width, back.height), back.pixels.data(), back.width * 4,
            D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96.0f, 96.0f), &g.inplace.bitmap);
    if (g.kind == MediaKind::Image && g.image && !g.bitmap) {
        g.rt->CreateBitmapFromWicBitmap(g.image.Get(), nullptr, &g.bitmap);
    } else if (g.kind == MediaKind::Gif && !g.canvas.empty()) {
        if (!g.bitmap) {
            D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
            g.rt->CreateBitmap(D2D1::SizeU(GifW(), GifH()), g.canvas.data(), GifW() * 4, bp, &g.bitmap);
            g.bitmapDirty = false;
        } else if (g.bitmapDirty) {
            g.bitmap->CopyFromMemory(nullptr, g.canvas.data(), GifW() * 4);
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
    L"동영상 탐색  ← / → (5초)  ·  볼륨  ↑ / ↓ · 휠  ·  음소거  M  ·  구간 반복  L · 시작  [ · 끝  ]  ·  구간 저장  Ctrl+S\n"
    L"회전  R · Shift+R  ·  전체 화면  F · 더블클릭  ·  나가기  Esc\n"
    L"화면 캡처  PrtSc 전체 · Alt+PrtSc 활성 창 · Shift+PrtSc 영역\n"
    L"화면 녹화  Ctrl+R 영역 녹화  ·  녹화 중: F9 중지 · Shift+F9 일시정지\n"
    L"창을 닫아도 트레이에 남아 캡처 단축키 동작  ·  종료  트레이 아이콘 우클릭 → 종료\n"
    L"이미지 편집  E  (도형 · 화살표 · 형광펜 · 글씨 · 번호 · 모자이크 · 자르기)\n"
    L"밖으로 사본 보내기  이미지를 끌어다 놓기 (편집 중에는 도구 막대의 공유 버튼을 끌기)\n"
    L"탭 이동  Tab · Shift+Tab · 캡처에서는 ← / →  ·  탭 닫기  Ctrl+W  (빨간 네모: 저장 안 됨 · 파란 네모: 저장됨)\n"
    L"클립보드 복사  Ctrl+C  ·  저장  Ctrl+S  ·  처음 화면  Ctrl+N  ·  메뉴  우클릭\n"
    L"도움말  F1";

// Rounded box for notices and labels on top of other content.
static void FillNotice(D2D1_RECT_F r, float radius) {
    g.brush->SetColor(D2D1::ColorF(theme::kPearl, 0.96f));
    g.rt->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), g.brush.Get());
    g.brush->SetColor(D2D1::ColorF(theme::kGold));
    g.rt->DrawRoundedRectangle(D2D1::RoundedRect(r, radius, radius), g.brush.Get(), std::max(1.0f, g.dpi));
}

// Shows through the transparent parts of the image drawn over it.
static void DrawCheckerboard(D2D1_RECT_F r) {
    const uint32_t a = 0xFF000000 | theme::kCheck1, b = 0xFF000000 | theme::kCheck2, px[] = { a, b, b, a };
    ComPtr<ID2D1Bitmap> tile;
    ComPtr<ID2D1BitmapBrush> brush;
    if (FAILED(g.rt->CreateBitmap(D2D1::SizeU(2, 2), px, 8, D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f), &tile)) ||
        FAILED(g.rt->CreateBitmapBrush(tile.Get(), D2D1::BitmapBrushProperties(D2D1_EXTEND_MODE_WRAP, D2D1_EXTEND_MODE_WRAP,
            D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR), &brush)))
        return;
    const float cell = std::round(10 * g.dpi);
    brush->SetTransform(D2D1::Matrix3x2F::Scale(cell, cell) * D2D1::Matrix3x2F::Translation(std::round(r.left), std::round(r.top)));
    g.rt->FillRectangle(r, brush.Get());
}

static void DrawImage() {
    if (!g.bitmap) return;
    D2D1_RECT_F dst = D2D1::RectF(g.offX, g.offY, g.offX + g.imgW * g.scale, g.offY + g.imgH * g.scale);
    DrawCheckerboard(dst);
    bool pixelated = g.scale >= 2.0f;
    if (g.turns) {  // GIF: draw it upright at (0, 0) and let the transform put it in place
        const float w = GifW() * g.scale, h = GifH() * g.scale;
        g.rt->SetTransform(TurnMatrix(g.turns, w, h) * D2D1::Matrix3x2F::Translation(dst.left, dst.top));
        dst = D2D1::RectF(0, 0, w, h);
    }
    if (g.dc) {
        g.dc->DrawBitmap(g.bitmap.Get(), &dst, 1.0f,
            pixelated ? D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC,
            nullptr, nullptr);
    } else {
        g.rt->DrawBitmap(g.bitmap.Get(), dst, 1.0f,
            pixelated ? D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }
    g.rt->SetTransform(D2D1::Matrix3x2F::Identity());
    if (g.kind == MediaKind::Gif && g.gifPaused) {
        RECT rc = ClientRect();
        D2D1_RECT_F r = D2D1::RectF(rc.right - 120 * g.dpi, TopInset() + 10 * g.dpi, rc.right - 10 * g.dpi, TopInset() + 40 * g.dpi);
        FillNotice(r, 6 * g.dpi);
        DrawLabel(L"일시정지", g.fontCenter.Get(), r, D2D1::ColorF(theme::kInk));
    }
}

static bool CanTurn() {
    if (!g.errorText.empty() || g.inplace.on) return false;
    if (g.kind == MediaKind::Video) return g.videoRoot && g.videoReady && g.vidW && g.vidH;
    return g.kind == MediaKind::Gif ? !g.canvas.empty() : g.kind == MediaKind::Image && g.image;
}

static void DrawMediaBar() {
    RECT rc = ClientRect();
    float H = BarHeight();
    float top = rc.bottom - H;
    FillBox(D2D1::RectF(0, top, static_cast<float>(rc.right), static_cast<float>(rc.bottom)), D2D1::ColorF(theme::kPanel));
    FillBox(D2D1::RectF(0, top, static_cast<float>(rc.right), top + std::max(1.0f, std::round(g.dpi))), D2D1::ColorF(theme::kGold));
    const bool gif = g.kind == MediaKind::Gif;
    if (!gif && !g.engine) return;
    if (gif && g.gifFrames.empty()) return;

    // Play / pause glyph
    float cx = H / 2, cy = top + H / 2, s = H * 0.25f;
    g.brush->SetColor(D2D1::ColorF(theme::kInk));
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
    if (g.rangeOn && !gif) {
        float xa, xb;
        RangeOnScreen(xa, xb);
        const float y0 = top + 4 * g.dpi, y1 = top + RangeLaneHeight() - g.dpi, grip = 7 * g.dpi;
        FillBox(D2D1::RectF(x0, (y0 + y1) / 2 - g.dpi, x1, (y0 + y1) / 2 + g.dpi), D2D1::ColorF(theme::kTrack));
        FillBox(D2D1::RectF(xa, y0, xb, y1), D2D1::ColorF(theme::kGold, g.rangeDrag == RANGE_ALL ? 0.85f : 0.55f));
        for (const bool start : { true, false }) {
            const D2D1_RECT_F h = start ? D2D1::RectF(xa - grip, y0 - g.dpi, xa, y1 + g.dpi) : D2D1::RectF(xb, y0 - g.dpi, xb + grip, y1 + g.dpi);
            g.brush->SetColor(D2D1::ColorF(g.rangeDrag == (start ? RANGE_START : RANGE_END) ? theme::kInk : theme::kFern));
            g.rt->FillRoundedRectangle(D2D1::RoundedRect(h, 2 * g.dpi, 2 * g.dpi), g.brush.Get());
        }
        cy = top + RangeLaneHeight() + (H - RangeLaneHeight()) / 2;  // the track moves down a little
    }
    float th = 4 * g.dpi;
    FillBox(D2D1::RectF(x0, cy - th / 2, x1, cy + th / 2), D2D1::ColorF(theme::kTrack));
    if (std::isfinite(dur) && dur > 0) {
        float r = static_cast<float>(std::clamp(cur / dur, 0.0, 1.0));
        float xp = x0 + (x1 - x0) * r;
        FillBox(D2D1::RectF(x0, cy - th / 2, xp, cy + th / 2), D2D1::ColorF(theme::kFern));
        const D2D1_ELLIPSE knob = D2D1::Ellipse(D2D1::Point2F(xp, cy), 6.5f * g.dpi, 6.5f * g.dpi);  // a pearl set in gold
        g.brush->SetColor(D2D1::ColorF(theme::kPearl));
        g.rt->FillEllipse(knob, g.brush.Get());
        g.brush->SetColor(D2D1::ColorF(theme::kGold));
        g.rt->DrawEllipse(knob, g.brush.Get(), 2 * g.dpi);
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
    DrawLabel(t, g.fontBar.Get(), D2D1::RectF(x1 + 10 * g.dpi, top, rc.right - H * (gif ? 1 : 3), static_cast<float>(rc.bottom)),
        D2D1::ColorF(theme::kInk));
    if (!gif) {
        const D2D1_RECT_F r = D2D1::RectF(rc.right - 2 * H + 4 * g.dpi, top + 5 * g.dpi, rc.right - H - 4 * g.dpi, rc.bottom - 4 * g.dpi);
        if (g.rangeOn) {
            g.brush->SetColor(D2D1::ColorF(theme::kFern));
            g.rt->FillRoundedRectangle(D2D1::RoundedRect(r, 4 * g.dpi, 4 * g.dpi), g.brush.Get());
        }
        DrawLabel(L"\xE8EE", g.fontIcon.Get(), r, D2D1::ColorF(g.rangeOn ? theme::kPearl : VideoLength() > 0 ? theme::kInk : theme::kDisabled));
        DrawLabel(L"\xE8C6", g.fontIcon.Get(), D2D1::RectF(rc.right - 3 * H, top, rc.right - 2 * H, static_cast<float>(rc.bottom)),
            D2D1::ColorF(VideoLength() > 0 && !g.trimJob ? theme::kInk : theme::kDisabled));
    }
    if (CanTurn())
        DrawLabel(L"\xE7AD", g.fontIcon.Get(), D2D1::RectF(rc.right - H, top, static_cast<float>(rc.right), static_cast<float>(rc.bottom)),
            D2D1::ColorF(theme::kInk));
}

// Fern frond along a curved stem, like the ones on the app icon.
static void DrawFern(D2D1_POINT_2F a, D2D1_POINT_2F b, float bend, float size, float opacity) {
    constexpr int kPairs = 15;
    const auto at = [&](float t) {
        const float k = bend * std::sin(3.14159265f * t);
        return D2D1::Point2F(a.x + (b.x - a.x) * t - (b.y - a.y) * k, a.y + (b.y - a.y) * t + (b.x - a.x) * k);
    };
    ComPtr<ID2D1PathGeometry> geo;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(g.d2d->CreatePathGeometry(&geo)) || FAILED(geo->Open(&sink))) return;
    sink->SetFillMode(D2D1_FILL_MODE_WINDING);
    for (int i = 0; i < kPairs; ++i) {
        const float t = 0.05f + 0.92f * i / (kPairs - 1);
        const D2D1_POINT_2F p = at(t), q = at(t + 0.01f);
        const float dir = std::atan2(q.y - p.y, q.x - p.x);
        const float len = size * (t < 0.3f ? 0.55f + 1.5f * t : 1 - 0.8f * (t - 0.3f) / 0.7f);
        for (int side = -1; side <= 1; side += 2) {
            const float ang = dir + side * 1.05f, c = std::cos(ang), s = std::sin(ang), w = len * 0.2f;
            const auto local = [&](float x, float y) { return D2D1::Point2F(p.x + c * x - s * y, p.y + s * x + c * y); };
            const float turn = static_cast<float>(side);  // same winding on both sides, so overlaps stay filled
            sink->BeginFigure(p, D2D1_FIGURE_BEGIN_FILLED);
            sink->AddBezier({ local(len * 0.25f, -w * turn), local(len * 0.7f, -w * 0.8f * turn), local(len, 0) });
            sink->AddBezier({ local(len * 0.7f, w * 0.8f * turn), local(len * 0.25f, w * turn), p });
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        }
    }
    if (FAILED(sink->Close())) return;
    g.brush->SetColor(D2D1::ColorF(theme::kFern, opacity));
    g.rt->FillGeometry(geo.Get(), g.brush.Get());
    D2D1_POINT_2F prev = at(0);
    for (int i = 1; i <= 24; ++i) {
        const D2D1_POINT_2F next = at(i / 24.0f);
        g.rt->DrawLine(prev, next, g.brush.Get(), size * 0.035f);
        prev = next;
    }
}

static HICON LoadAppIcon(int px);

static void DrawWelcome() {
    RECT rc = ClientRect();
    float w = static_cast<float>(rc.right), h = static_cast<float>(rc.bottom);
    const float inset = TopInset(), room = h - inset;
    const float u = g.dpi;
    ComPtr<IDWriteTextLayout> help;  // from the top down: centred, a text too long for its box would cover the title
    if (FAILED(g.dwrite->CreateTextLayout(kHelpText, static_cast<UINT32>(wcslen(kHelpText)), g.fontCenter.Get(), w, 400 * u, &help))) return;
    help->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    DWRITE_TEXT_METRICS m{};  // long lines wrap in a narrow window
    help->GetMetrics(&m);
    const float text = 90 * u + m.height;
    const float badge = room >= text + 124 * u ? 104 * u : 0;  // no room for the emblem in a low window
    const float top = inset + std::max(0.0f, (room - text - badge) / 2) + badge;
    const float f = std::min(w * 0.42f, h * 0.75f);
    DrawFern({ -0.02f * w, h + 0.05f * f }, { f * 0.42f, h - f }, -0.16f, f * 0.24f, 0.20f);
    DrawFern({ w * 1.02f, -0.05f * f }, { w - f * 0.42f, f }, -0.16f, f * 0.24f, 0.20f);
    if (badge > 0) {
        if (!g.emblem) {
            HICON icon = LoadAppIcon(256);
            ComPtr<IWICBitmap> bmp;
            ComPtr<IWICFormatConverter> conv;
            if (icon && SUCCEEDED(g.wic->CreateBitmapFromHICON(icon, &bmp)) && SUCCEEDED(g.wic->CreateFormatConverter(&conv)) &&
                SUCCEEDED(conv->Initialize(bmp.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                    WICBitmapPaletteTypeCustom)))
                g.rt->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &g.emblem);
            if (icon) DestroyIcon(icon);
        }
        const D2D1_RECT_F r = D2D1::RectF(std::round((w - 96 * u) / 2), std::round(top - badge), std::round((w + 96 * u) / 2),
            std::round(top - badge + 96 * u));
        if (g.emblem && g.dc) g.dc->DrawBitmap(g.emblem.Get(), &r, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);
        else if (g.emblem) g.rt->DrawBitmap(g.emblem.Get(), r);
    }
    DrawLabel(L"BeetleView", g.fontTitle.Get(), D2D1::RectF(0, top, w, top + 50 * g.dpi), D2D1::ColorF(theme::kFern));
    DrawLabel(L"이미지 · GIF · 동영상 뷰어 · 화면 캡처     v" BEETLEVIEW_VERSION_WSTRING, g.fontCenter.Get(),
        D2D1::RectF(0, top + 50 * g.dpi, w, top + 80 * g.dpi), D2D1::ColorF(theme::kInkSoft));
    g.brush->SetColor(D2D1::ColorF(theme::kInk));
    g.rt->DrawTextLayout({ 0, top + 90 * u }, help.Get(), g.brush.Get());
}

// --- The bar at the top ---
enum : int { TB_MENU, TB_FILE, TB_CAPTURE, TB_RECORD, TB_ABOUT, TB_HELP, kTopButtonCount };

// Menus on the left (without room only the menu button, which has everything), the rest on the right.
static RECT TopButtonRect(int i) {
    const int w = static_cast<int>(88 * g.dpi), width = ClientRect().right, bottom = static_cast<int>(TopBarHeight());
    if (i < TB_ABOUT) {
        if (i != TB_MENU && kTopButtonCount * w > width) return {};
        return { i * w, 0, (i + 1) * w, bottom };
    }
    const int right = width - (kTopButtonCount - 1 - i) * w;
    return { right - w, 0, right, bottom };
}

static bool InTopBar(int y) { return y >= 0 && y < TopBarHeight(); }

static int TopButtonAt(int x, int y) {
    if (InTopBar(y))
        for (int i = 0; i < kTopButtonCount; ++i) {
            const RECT r = TopButtonRect(i);
            if (PtInRect(&r, { x, y })) return i;
        }
    return -1;
}

static void DrawTopBar() {
    const float h = TopBarHeight(), w = static_cast<float>(ClientRect().right), u = g.dpi;
    if (h <= 0) return;
    const float line = std::max(1.0f, std::round(u));
    FillBox(D2D1::RectF(0, 0, w, h), D2D1::ColorF(theme::kPanel));
    FillBox(D2D1::RectF(0, h - line, w, h), D2D1::ColorF(theme::kGold));
    // Name and version between the buttons, as far as they fit
    const float left = std::max(TopButtonRect(TB_MENU).right, TopButtonRect(TB_RECORD).right) + 12 * u;
    const float right = static_cast<float>(TopButtonRect(TB_ABOUT).left), room = right - left;
    if (room >= 60 * u)
        DrawLabel(room >= 200 * u ? L"비틀뷰 (BeetleView)  v" BEETLEVIEW_VERSION_WSTRING : L"v" BEETLEVIEW_VERSION_WSTRING, g.fontUi.Get(),
            D2D1::RectF(left, (h - line - 19 * u) / 2, right, h), D2D1::ColorF(theme::kFern));
    static const wchar_t* glyphs[] = { L"\xE700", L"\xE8A5", L"\xE722", L"\xE714", L"\xE946", L"\xE897" };
    static const wchar_t* names[] = { L"메뉴", L"파일", L"캡처", L"녹화", L"정보", L"도움말" };
    for (int i = 0; i < kTopButtonCount; ++i) {
        const RECT b = TopButtonRect(i);
        if (b.right <= b.left) continue;
        const D2D1_RECT_F r = D2D1::RectF(b.left + 2 * u, 3 * u, b.right - 2 * u, h - 4 * u);
        const bool active = i == TB_HELP && (g.showHelp || g.kind == MediaKind::None);  // the start screen is the help
        if (active || i == g.hotTop) {
            g.brush->SetColor(D2D1::ColorF(active ? theme::kFern : theme::kButton));
            g.rt->FillRoundedRectangle(D2D1::RoundedRect(r, 4 * u, 4 * u), g.brush.Get());
        }
        const D2D1::ColorF ink(active ? theme::kPearl : theme::kInk);
        DrawLabel(glyphs[i], g.fontIcon.Get(), D2D1::RectF(r.left + 4 * u, r.top, r.left + 30 * u, r.bottom), ink);
        DrawLabel(names[i], g.fontUiCenter.Get(), D2D1::RectF(r.left + 28 * u, r.top, r.right - 2 * u, r.bottom), ink);
    }
}

static void ShowHelp(bool on) {
    g.showHelp = on && g.kind != MediaKind::None;  // the start screen shows it anyway
    LayoutVideo();
    Invalidate();
}

static void DrawHelpOverlay() {
    RECT rc = ClientRect();
    float w = static_cast<float>(rc.right), h = static_cast<float>(rc.bottom);
    float pw = std::min(w - 20 * g.dpi, 640 * g.dpi), ph = std::min(h - 20 * g.dpi, 425 * g.dpi);
    D2D1_RECT_F r = D2D1::RectF((w - pw) / 2, (h - ph) / 2, (w + pw) / 2, (h + ph) / 2);
    FillNotice(r, 10 * g.dpi);
    DrawLabel(std::wstring(L"비틀뷰 (BeetleView)  v" BEETLEVIEW_VERSION_WSTRING L"\n\n") + kHelpText, g.fontCenter.Get(), r,
        D2D1::ColorF(theme::kInk));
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
    s.autoSave = RegReadDword(L"AutoSaveCapture", 0) != 0;  // "AutoSave" was on by default up to 0.9: ignored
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
    s.recSound = RegReadDword(L"RecordSystemSound", 1) != 0;
    s.recMic = RegReadDword(L"RecordMicrophone", 0) != 0;
    s.recLimit = std::clamp(static_cast<int>(RegReadDword(L"RecordTimer", 0)), 0, duration::kMax);
    s.trayOnClose = RegReadDword(L"TrayOnClose", 1) != 0;
    s.editAfterCapture = RegReadDword(L"EditAfterCapture", 1) != 0;
    s.editOnScreen = RegReadDword(L"EditOnScreen", 0) != 0;
    s.editColor = std::clamp(static_cast<int>(RegReadDword(L"EditColor", 0)), 0, 5);
    s.editSize = std::clamp(static_cast<int>(RegReadDword(L"EditSize", 1)), 0, 2);
    s.trayHintShown = RegReadDword(L"TrayHintShown", 0) != 0;
    s.recordFolder = RegReadString(L"RecordFolder");
    if (s.recordFolder.empty()) s.recordFolder = DefaultRecordFolder();
}

static void SaveSettings() {
    const Settings& s = g.set;
    RegWriteDword(L"CaptureDelay", static_cast<DWORD>(s.delaySec));
    RegWriteDword(L"HideBeforeCapture", s.hideWindow);
    RegWriteDword(L"AutoSaveCapture", s.autoSave);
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
    RegWriteDword(L"RecordSystemSound", s.recSound);
    RegWriteDword(L"RecordMicrophone", s.recMic);
    RegWriteDword(L"RecordTimer", static_cast<DWORD>(s.recLimit));
    RegWriteString(L"RecordFolder", s.recordFolder);
    RegWriteDword(L"TrayOnClose", s.trayOnClose);
    RegWriteDword(L"TrayHintShown", s.trayHintShown);
    RegWriteDword(L"EditAfterCapture", s.editAfterCapture);
    RegWriteDword(L"EditOnScreen", s.editOnScreen);
    RegWriteDword(L"EditColor", static_cast<DWORD>(s.editColor));
    RegWriteDword(L"EditSize", static_cast<DWORD>(s.editSize));
}

// ---------------------------------------------------------------------------
// Notification-area (tray) icon and "start with Windows"
// ---------------------------------------------------------------------------
// App icon at exactly `px` pixels (the .ico has frames for the usual DPI scales). Free with DestroyIcon.
static HICON LoadAppIcon(int px) {
    return static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, px, px, LR_DEFAULTCOLOR));
}

// Title bar / Alt+Tab icons at the sizes of the monitor the window is on.
static void UpdateWindowIcons() {
    static HICON icons[2] = {};
    const UINT dpi = GetDpiForWindow(g.hwnd);
    for (int big = 0; big < 2; ++big) {
        HICON icon = LoadAppIcon(GetSystemMetricsForDpi(big ? SM_CXICON : SM_CXSMICON, dpi));
        if (!icon) continue;  // keep the current one
        SendMessageW(g.hwnd, WM_SETICON, big ? ICON_BIG : ICON_SMALL, reinterpret_cast<LPARAM>(icon));
        if (icons[big]) DestroyIcon(icons[big]);
        icons[big] = icon;
    }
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
            const bool prtSc = g.balloonPrtSc;  // the message waiting is (also) about that
            if (GetTickCount64() - g.pendingSince < 10 * 60 * 1000) TrayBalloon(g.pendingBalloon);  // else: stale
            g.balloonPrtSc = prtSc;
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
    g.balloonFile.clear();
    if (!g.trayAdded) {
        if (!g.pendingBalloon.empty()) g.pendingBalloon += L"\n";
        g.pendingBalloon += text;
        g.pendingSince = GetTickCount64();
        return;
    }
    g.balloonPrtSc = false;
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

// ---------------------------------------------------------------------------
// File types: offers BeetleView in "open with" and in Windows' default app settings. All per user (HKCU).
// Windows only lets the user choose the default app, so the menu command opens the right settings page.
// ---------------------------------------------------------------------------
static const std::wstring kClassesKey = L"Software\\Classes\\";
static const std::wstring kCapabilitiesKey = std::wstring(kRegKey) + L"\\Capabilities";
static const wchar_t* kRegisteredAppsKey = L"Software\\RegisteredApplications";

struct FileType {
    const wchar_t* ext;
    std::wstring progId;
};

static std::wstring ProgId(MediaKind kind) {
    return std::wstring(kAppName) + (kind == MediaKind::Gif ? L".Gif" : kind == MediaKind::Video ? L".Video" : L".Image");
}

static std::vector<FileType> FileTypes() {
    std::vector<FileType> list;
    for (auto e : kImageExts) list.push_back({ e, ProgId(MediaKind::Image) });
    list.push_back({ L".gif", ProgId(MediaKind::Gif) });
    for (auto e : kVideoExts) list.push_back({ e, ProgId(MediaKind::Video) });
    return list;
}

static std::wstring OpenCommand() { return L"\"" + ExePath() + L"\" \"%1\""; }
static std::wstring AppClassKey() { return kClassesKey + L"Applications\\" + fs::path(ExePath()).filename().wstring(); }

// Command of our image type, empty if the types are not registered.
static std::wstring RegisteredCommand() {
    wchar_t cmd[2048];
    DWORD size = sizeof(cmd);
    const std::wstring key = kClassesKey + ProgId(MediaKind::Image) + L"\\shell\\open\\command";
    return RegGetValueW(HKEY_CURRENT_USER, key.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, cmd, &size) == ERROR_SUCCESS ? cmd : L"";
}

// The file types point to an exe that is gone (moved / reinstalled). Another copy that still exists keeps them.
static bool RegisteredExeMissing() {
    const std::wstring cmd = RegisteredCommand();
    const size_t end = cmd.find(L'"', 1);
    if (cmd.empty() || cmd[0] != L'"' || end == std::wstring::npos) return false;
    if (GetFileAttributesW(cmd.substr(1, end - 1).c_str()) != INVALID_FILE_ATTRIBUTES) return false;
    const DWORD err = GetLastError();
    return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND;
}

static bool RegisterFileTypes() {
    bool ok = true;
    const auto set = [&ok](const std::wstring& key, const wchar_t* name, const std::wstring& value) {
        ok &= RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), name, REG_SZ, value.c_str(),
                  static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
    };
    const std::wstring icon = L"\"" + ExePath() + L"\",0", app = AppClassKey();
    const struct { MediaKind kind; const wchar_t* name; } kinds[] = {
        { MediaKind::Image, L"이미지" }, { MediaKind::Gif, L"GIF 애니메이션" }, { MediaKind::Video, L"동영상" } };
    for (const auto& k : kinds) {
        const std::wstring key = kClassesKey + ProgId(k.kind);
        set(key, nullptr, k.name);
        set(key + L"\\DefaultIcon", nullptr, icon);
        set(key + L"\\shell\\open\\command", nullptr, OpenCommand());
    }
    set(app, L"FriendlyAppName", kAppName);
    set(app + L"\\shell\\open\\command", nullptr, OpenCommand());
    set(kCapabilitiesKey, L"ApplicationName", kAppName);
    set(kCapabilitiesKey, L"ApplicationDescription", L"이미지 · GIF · 동영상 뷰어와 화면 캡처");
    set(kCapabilitiesKey, L"ApplicationIcon", icon);
    for (const auto& t : FileTypes()) {
        set(kClassesKey + t.ext + L"\\OpenWithProgids", t.progId.c_str(), L"");
        set(app + L"\\SupportedTypes", t.ext, L"");
        set(kCapabilitiesKey + L"\\FileAssociations", t.ext, t.progId);
    }
    set(kRegisteredAppsKey, kAppName, kCapabilitiesKey);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return ok;
}

static void UnregisterFileTypes() {
    DeleteRegValue(kRegisteredAppsKey, kAppName);
    for (const auto& t : FileTypes()) DeleteRegValue((kClassesKey + t.ext + L"\\OpenWithProgids").c_str(), t.progId.c_str());
    for (MediaKind k : { MediaKind::Image, MediaKind::Gif, MediaKind::Video })
        RegDeleteTreeW(HKEY_CURRENT_USER, (kClassesKey + ProgId(k)).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, AppClassKey().c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, kCapabilitiesKey.c_str());
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

// How many of our file types open with BeetleView now.
static int DefaultTypeCount() {
    int n = 0;
    for (const auto& t : FileTypes()) {
        wchar_t id[256];
        DWORD len = ARRAYSIZE(id);
        if (SUCCEEDED(AssocQueryStringW(ASSOCF_NOTRUNCATE, ASSOCSTR_PROGID, t.ext, nullptr, id, &len)) && t.progId == id) ++n;
    }
    return n;
}

static void ChooseDefaultApp() {
    if (!RegisterFileTypes()) {
        ShowToast(L"파일 형식을 등록하지 못했습니다. 회사 정책이나 보안 프로그램이 막고 있을 수 있습니다.");
        return;
    }
    const std::wstring text = L"BeetleView를 이미지 · GIF · 동영상을 여는 앱으로 등록했습니다.\n"
        L"기본 앱은 Windows 설정에서 직접 골라야 합니다. [확인]을 누르면 설정 화면이 열립니다.\n\n"
        L"1. 'BeetleView' 화면이 바로 열리지 않으면 앱 목록에서 BeetleView를 누릅니다.\n"
        L"2. .jpg, .png, .gif, .mp4처럼 자주 여는 형식을 하나씩 눌러 BeetleView를 고릅니다.\n\n"
        L"지금 BeetleView로 열리는 형식: " + std::to_wstring(DefaultTypeCount()) + L" / " + std::to_wstring(FileTypes().size()) + L"개";
    {
        ModalScope modal;
        if (MessageBoxW(g.hwnd, text.c_str(), L"BeetleView를 기본 앱으로 설정", MB_OKCANCEL | MB_ICONINFORMATION) != IDOK) return;
    }
    // Windows 11 goes straight to our page; older versions ignore the parameter and show the list.
    const std::wstring uri = std::wstring(L"ms-settings:defaultapps?registeredAppUser=") + kAppName;
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(g.hwnd, L"open", uri.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
        ShowToast(L"설정 화면을 열지 못했습니다. Windows 설정 → 앱 → 기본 앱에서 BeetleView를 고르세요.");
}

// Removes the "start with Windows" entry if it belongs to this exe (another copy may have its own).
// Leaves a note so that UninstallRollback can restore it.
static const wchar_t* kAutostartNote = L"AutostartRemoved";
static const wchar_t* kTypesNote = L"FileTypesRemoved";
static void CleanDragFolder(bool all);

static void UninstallCleanup() {
    CleanDragFolder(true);
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kRegKey, kTypesNote);
    if (_wcsicmp(RegisteredCommand().c_str(), OpenCommand().c_str()) == 0) {  // not another copy's
        RegWriteDword(kTypesNote, 1);
        UnregisterFileTypes();
    }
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
    if (RegReadDword(kTypesNote, 0)) {
        RegisterFileTypes();
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kRegKey, kTypesNote);
    }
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

// The video's window covers what we draw, so notices for it are a small window of their own.
static void UpdateVideoNotice() {
    std::wstring text;
    const bool dragging = g.rangeDrag != 0;
    if (IsWindowVisible(g.videoWnd)) {
        text = !dragging ? g.toast
             : g.rangeDrag == RANGE_START ? L"시작 " + FormatTenths(g.rangeA)
             : g.rangeDrag == RANGE_END   ? L"종료 " + FormatTenths(g.rangeB)
                                          : RangeText();
        if (dragging && g.rangeDrag != RANGE_ALL) text += L"   ·   길이 " + FormatTenths(g.rangeB - g.rangeA);
    }
    if (text.empty()) {
        if (!g.notice.empty()) ShowWindow(g.noticeWnd, SW_HIDE);
        g.notice.clear();
        return;
    }
    if (!g.noticeFont || g.noticeDpi != g.dpi) {
        if (g.noticeFont) DeleteObject(g.noticeFont);
        g.noticeFont = CreateFontW(-static_cast<int>(14 * g.dpi), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Malgun Gothic");
        g.noticeDpi = g.dpi;
    }
    const RECT rc = ClientRect();
    const int pad = static_cast<int>(10 * g.dpi);
    RECT m{ 0, 0, std::max(100L, rc.right - static_cast<LONG>(60 * g.dpi)), 0 };
    HDC dc = GetDC(g.noticeWnd);
    const HGDIOBJ old = SelectObject(dc, g.noticeFont);
    DrawTextW(dc, text.c_str(), -1, &m, DT_CALCRECT | DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX);
    SelectObject(dc, old);
    ReleaseDC(g.noticeWnd, dc);
    const int w = m.right + pad * 2, h = m.bottom + pad * 2;
    int x = (rc.right - w) / 2;
    const int y = static_cast<int>(rc.bottom - BarHeight() - (dragging ? 8 : 20) * g.dpi) - h;
    if (dragging) {  // above what is being dragged
        float xa, xb;
        RangeOnScreen(xa, xb);
        const float at = g.rangeDrag == RANGE_START ? xa : g.rangeDrag == RANGE_END ? xb : (xa + xb) / 2;
        x = std::clamp<int>(static_cast<int>(at) - w / 2, 0, std::max<int>(0, rc.right - w));
    }
    RECT now{};
    GetWindowRect(g.noticeWnd, &now);
    if (now.right - now.left != w || now.bottom - now.top != h) {
        const int round = static_cast<int>(8 * g.dpi);
        SetWindowRgn(g.noticeWnd, CreateRoundRectRgn(0, 0, w + 1, h + 1, round, round), FALSE);
    }
    SetWindowPos(g.noticeWnd, HWND_TOP, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (text != g.notice) InvalidateRect(g.noticeWnd, nullptr, FALSE);
    g.notice = text;
}

static LRESULT CALLBACK NoticeWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_NCHITTEST: return HTTRANSPARENT;  // clicks go to the video
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT r;
        GetClientRect(hwnd, &r);
        const HBRUSH back = CreateSolidBrush(theme::Gdi(theme::kPearl)), frame = CreateSolidBrush(theme::Gdi(theme::kGold));
        FillRect(dc, &r, back);
        const int round = static_cast<int>(8 * g.dpi);
        const HRGN rgn = CreateRoundRectRgn(0, 0, r.right + 1, r.bottom + 1, round, round);
        FrameRgn(dc, rgn, frame, std::max(1, static_cast<int>(g.dpi)), std::max(1, static_cast<int>(g.dpi)));
        DeleteObject(rgn);
        DeleteObject(back);
        DeleteObject(frame);
        InflateRect(&r, -static_cast<int>(10 * g.dpi), -static_cast<int>(10 * g.dpi));
        const HGDIOBJ old = SelectObject(dc, g.noticeFont);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, theme::Gdi(theme::kInk));
        DrawTextW(dc, g.notice.c_str(), -1, &r, DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX);
        SelectObject(dc, old);
        EndPaint(hwnd, &ps);
        return 0;
    }
    default: return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

static void DrawToast() {
    if (g.toast.empty() || IsWindowVisible(g.videoWnd)) return;
    RECT rc = g.inplace.on ? g.inplace.mon : ClientRect();
    float maxW = std::max(100.0f, rc.right - rc.left - 60 * g.dpi);
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(g.dwrite->CreateTextLayout(g.toast.c_str(), static_cast<UINT32>(g.toast.size()), g.fontUi.Get(), maxW,
            400 * g.dpi, &layout)))
        return;
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    float pad = 10 * g.dpi;
    float w = m.width + pad * 2, h = m.height + pad * 2;
    float bottom = rc.bottom - 20 * g.dpi - (HasMediaBar() ? BarHeight() : 0);
    D2D1_RECT_F r = D2D1::RectF((rc.left + rc.right - w) / 2, bottom - h, (rc.left + rc.right + w) / 2, bottom);
    FillNotice(r, 8 * g.dpi);
    g.brush->SetColor(D2D1::ColorF(theme::kInk));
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
static HRESULT ImageToSave(ComPtr<IWICBitmap>& out);

static bool CurrentImageSource(ComPtr<IWICBitmapSource>& out) {
    if (!g.errorText.empty()) return false;
    if (g.kind == MediaKind::Image && g.image) {
        ComPtr<IWICBitmap> bmp;  // with the annotations
        if (FAILED(ImageToSave(bmp))) return false;
        out = bmp;
        return true;
    }
    if (g.kind == MediaKind::Gif && !g.canvas.empty()) {
        ComPtr<IWICBitmap> bmp;
        if (FAILED(g.wic->CreateBitmapFromMemory(GifW(), GifH(), GUID_WICPixelFormat32bppPBGRA, GifW() * 4,
                static_cast<UINT>(g.canvas.size() * 4), reinterpret_cast<BYTE*>(g.canvas.data()), &bmp)))
            return false;
        if (g.turns && FAILED(ApplyTransform(bmp, TurnOption(g.turns)))) return false;
        out = bmp;
        return true;
    }
    return false;
}

static void CopyCurrentImage() {
    if (g.inplace.on) return InPlaceCopy();
    if (!FinishInput()) return;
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
static std::wstring NewPathNamed(const std::wstring& dir, const std::wstring& base, const wchar_t* ext) {
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    const fs::path folder(dir);  // "D:\\" must not become "D:\\\\name": the shell doesn't find that
    std::wstring p = (folder / (base + ext)).wstring();
    for (int i = 2; GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; ++i)
        p = (folder / (base + L" (" + std::to_wstring(i) + L")" + ext)).wstring();
    return p;
}

static std::wstring NewTimestampPath(const std::wstring& dir, const wchar_t* ext) { return NewPathNamed(dir, TimestampName(), ext); }

static std::wstring NewCapturePath() { return NewTimestampPath(g.set.saveFolder, L".png"); }

// Shows a Save As dialog for `src` and writes the file. Returns true and the path when saved.
static bool SaveWithDialog(IWICBitmapSource* src, std::wstring& savedPath) {
    ComPtr<IFileSaveDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
    COMDLG_FILTERSPEC filters[] = { { L"PNG", L"*.png" }, { L"JPEG", L"*.jpg;*.jpeg" }, { L"BMP", L"*.bmp" } };
    dlg->SetFileTypes(ARRAYSIZE(filters), filters);
    dlg->SetDefaultExtension(L"png");
    dlg->SetTitle(g.unsaved ? L"BeetleView - 캡처를 저장할 폴더와 이름" : L"BeetleView - 다른 이름으로 저장");
    std::wstring name, folder;
    if (g.unsaved || g.fileIndex < 0) {
        name = CaptureName();
        folder = g.set.saveFolder;
    } else {
        fs::path p(g.files[g.fileIndex]);
        name = p.stem().wstring();
        folder = p.parent_path().wstring();
        if (g.kind == MediaKind::Image && (g.doc.Rev() || g.doc.Rev() != g.fileRev)) {  // the original stays unless it is chosen
            const bool cropped = g.doc.CropRev() || CroppedSinceFile();
            name = fs::path(NewPathNamed(folder, EditedName(name, cropped), L".png")).stem().wstring();
        }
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
    if (g.unsaved) {  // the next capture starts in the same folder
        g.set.saveFolder = fs::path(path).parent_path().wstring();
        SaveSettings();
    }
    savedPath = path;
    return true;
}

// Saves the chosen part of the video (or all of it, turned) to a new file of the same format.
static void SaveRange() {
    const double len = VideoLength();
    if (len <= 0 || g.fileIndex < 0) return;
    if (g.trimJob) return ShowToast(L"앞의 영상을 아직 저장하고 있습니다.");
    const std::wstring src = g.files[g.fileIndex];
    const std::wstring ext = fs::path(src).extension().wstring();
    if (!trim::Supported(src))
        return ShowToast(ext + L" 영상은 원래 형식 그대로 자를 수 없어 저장하지 않았습니다.\n자를 수 있는 형식: mp4 · m4v · mov · 3gp · 3g2 · mkv · webm");
    if (!g.rangeOn && !g.turns) {
        ToggleRange();
        return ShowToast(L"저장할 구간을 고르세요  " + RangeText() + L"\n아래 막대에서 구간을 맞춘 뒤 가위 버튼이나 Ctrl+S를 다시 누르면 새 파일로 저장합니다.");
    }
    auto job = std::make_unique<trim::Job>();
    job->src = src;
    job->from = g.rangeOn ? g.rangeA : 0;
    job->to = g.rangeOn ? g.rangeB : len;
    if (job->to > len - 0.05) job->to = len + 1;  // all there is: the tracks rarely end at the same moment
    job->turns = g.turns;

    ComPtr<IFileSaveDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return;
    const std::wstring pattern = L"*" + ext, type = ToLower(ext).substr(1) + L" (원본과 같은 형식)";
    const COMDLG_FILTERSPEC filter{ type.c_str(), pattern.c_str() };
    dlg->SetFileTypes(1, &filter);
    dlg->SetDefaultExtension(ext.c_str() + 1);
    dlg->SetTitle(g.rangeOn ? L"BeetleView - 구간을 새 파일로 저장" : L"BeetleView - 회전한 영상을 새 파일로 저장");
    const fs::path dir = fs::path(src).parent_path();
    const std::wstring base = fs::path(src).stem().wstring() + (g.rangeOn ? L"_자르기" : L"_회전");
    std::wstring name = base;
    for (int i = 2; GetFileAttributesW((dir / (name + ext)).c_str()) != INVALID_FILE_ATTRIBUTES; ++i) name = base + L" (" + std::to_wstring(i) + L")";
    dlg->SetFileName((name + ext).c_str());
    ComPtr<IShellItem> folder, item;
    if (SUCCEEDED(SHCreateItemFromParsingName(dir.c_str(), nullptr, IID_PPV_ARGS(&folder)))) dlg->SetFolder(folder.Get());
    {
        ModalScope modal;
        if (FAILED(dlg->Show(g.hwnd))) return;
    }
    PWSTR p = nullptr;
    if (FAILED(dlg->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) return;
    job->dst = p;
    CoTaskMemFree(p);
    if (ToLower(fs::path(job->dst).extension().wstring()) != ToLower(ext)) {
        job->dst += ext;  // the dialog has only asked about the name without it
        if (GetFileAttributesW(job->dst.c_str()) != INVALID_FILE_ATTRIBUTES)
            return ShowToast(L"같은 이름의 파일이 있어 저장하지 않았습니다: " + job->dst);
    }
    g.trimJob = std::move(job);
    try {
        g.trimThread = std::thread([j = g.trimJob.get(), hwnd = g.hwnd] {
            trim::Run(*j);
            PostMessageW(hwnd, WM_APP_TRIM_DONE, 0, 0);
        });
    } catch (const std::system_error&) {
        g.trimJob.reset();
        return ShowToast(L"저장하지 못했습니다.");
    }
    SetTimer(g.hwnd, TIMER_TRIM, 500, nullptr);
    Invalidate();
}

static void OnTrimTimer() {
    if (g.trimJob && IsWindowVisible(g.hwnd) && !IsIconic(g.hwnd))  // not as a notification of the tray icon each time
        ShowToast(L"영상을 저장하고 있습니다… " + std::to_wstring(g.trimJob->percent.load()) + L"%");
}

static void OnTrimDone() {
    if (!g.trimJob) return;
    KillTimer(g.hwnd, TIMER_TRIM);
    if (g.trimThread.joinable()) g.trimThread.join();
    const std::unique_ptr<trim::Job> job = std::move(g.trimJob);
    Invalidate();
    if (!job->ok) {
        if (!job->error.empty()) ShowToast(L"저장하지 못했습니다. " + job->error);
        return;
    }
    std::wstring text = L"저장했습니다: " + job->dst;
    const auto tenths = [](double sec) {
        wchar_t buf[32];
        swprintf_s(buf, L"%.1f초", sec);
        return std::wstring(buf);
    };
    // Without encoding again, a picture can only be decoded from the key frame before it.
    if (job->from - job->start >= 0.1)
        text += L"\n화질을 그대로 두려고 고른 시작보다 " + tenths(job->from - job->start) + L" 앞(키프레임)부터 저장했습니다.";
    if (job->turnsIgnored) text += L"\n이 형식에는 회전을 저장할 수 없어 원래 방향으로 저장했습니다.";
    ShowToast(text);
    SetTimer(g.hwnd, TIMER_TOAST, 8000, nullptr);  // more to read
}

// Before leaving: gives up what is being saved (the unfinished file is deleted).
static void CancelTrim() {
    if (!g.trimJob) return;
    g.trimJob->cancel = true;
    if (g.trimThread.joinable()) g.trimThread.join();
    g.trimJob.reset();
}

static void SaveAsDialog() {
    if (g.inplace.on) return InPlaceSave();
    if (g.kind == MediaKind::Video) return SaveRange();
    if (!FinishInput()) return;
    ComPtr<IWICBitmapSource> src;
    if (!CurrentImageSource(src)) {
        ShowToast(L"저장할 이미지가 없습니다.");
        return;
    }
    std::wstring path;
    if (!SaveWithDialog(src.Get(), path)) return;
    g.doc.MarkSaved();  // the next turn is a step of its own
    g.turnRev = 0;
    if (CaptureTab()) {
        ApplySaved(path);  // its annotations can still be changed
    } else if (g.fileIndex >= 0 && _wcsicmp(path.c_str(), g.files[g.fileIndex].c_str()) == 0) {
        g.fileRev = g.doc.Rev();
        g.fileCrop = g.doc.CropRev();
    }
    FileWritten(path, g.tab);
    UpdateTitle();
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

// Windows can open its own Snipping Tool with the plain PrtSc key. Unless our keyboard hook works, it gets the key
// first, and registering the hotkey still succeeds, so this setting is the only sign of it.
static bool WindowsTakesPrtSc() {
    if (hotkeys::First()) return false;
    wchar_t app[128]{};
    DWORD len = ARRAYSIZE(app);
    if (FAILED(AssocQueryStringW(ASSOCF_INIT_IGNOREUNKNOWN, ASSOCSTR_FRIENDLYAPPNAME, L"ms-screenclip", nullptr, app, &len))) return false;  // not installed
    DWORD on = 0, size = sizeof(on);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Keyboard", L"PrintScreenKeyForSnippingEnabled", RRF_RT_REG_DWORD, nullptr, &on, &size) == ERROR_SUCCESS)
        return on != 0;
    // Never touched by the user: on by default in Windows 11 23H2 and later. (An update turned it on in 22H2, too, but
    // which of those PCs have it can't be told.)
    wchar_t build[16]{};
    size = sizeof(build);
    return RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"CurrentBuildNumber", RRF_RT_REG_SZ, nullptr, build,
               &size) == ERROR_SUCCESS && _wtoi(build) >= 22631;
}

// The setting is the user's to change: explains it and opens the page.
static void OpenPrtScSettings() {
    {
        ModalScope modal;
        if (MessageBoxW(g.hwnd,
                L"PrtSc 키를 누르면 BeetleView 대신 Windows 캡처 도구가 열리도록 Windows에 설정되어 있습니다.\n\n"
                L"[확인]을 누르면 Windows 설정의 키보드 화면이 열립니다. 거기서\n"
                L"'Print Screen 키를 사용하여 화면 캡처 열기'를 끄면 BeetleView가 PrtSc 키를 받을 수 있습니다.\n\n"
                L"끄지 않아도 Shift+PrtSc(영역) 등 다른 캡처 단축키와 메뉴의 '화면 캡처'는 그대로 쓸 수 있습니다.",
                L"PrtSc 키로 캡처하기", MB_OKCANCEL | MB_ICONINFORMATION | MB_SETFOREGROUND) != IDOK)
            return;
    }
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(g.hwnd, L"open", L"ms-settings:easeofaccess-keyboard", nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
        ShowToast(L"설정 화면을 열지 못했습니다. Windows 설정 → 접근성 → 키보드에서 바꿀 수 있습니다.");
}

// Says once that PrtSc goes elsewhere, and again only if the setting was off in between. A balloon may never be seen
// (do not disturb), so the window says it once more when it opens.
static void HintPrtSc(std::wstring text = {}) {
    static const wchar_t* kShown = L"PrtScHintShown";
    constexpr DWORD kBalloon = 1, kWindow = 2;
    const DWORD shown = RegReadDword(kShown, 0);
    const bool taken = WindowsTakesPrtSc(), balloon = !IsWindowVisible(g.hwnd) || IsIconic(g.hwnd);
    if (!taken && shown) RegWriteDword(kShown, 0);
    const bool say = taken && !(shown & (balloon ? kBalloon : kWindow));
    if (say) {
        if (!text.empty()) text += L"\n";
        text += L"PrtSc 키는 지금 Windows 캡처 도구가 사용합니다. 다른 캡처 단축키는 그대로 쓸 수 있습니다.\n(해결 방법: 우클릭 → 화면 캡처 맨 아래)";
    }
    if (text.empty()) return;
    ShowToast(text);
    if (!say) return;
    RegWriteDword(kShown, balloon ? shown | kBalloon : kBalloon | kWindow);
    if (balloon) g.balloonPrtSc = true;  // a click on it does the same
    else SetTimer(g.hwnd, TIMER_TOAST, 10000, nullptr);  // more to read than usual
}

// Returns what to tell the user if some could not be registered. `plain`: PrtSc itself could.
static std::wstring RegisterCaptureHotkeys(bool& plain) {
    std::vector<hotkeys::Key> keys;
    for (const auto& h : kHotkeys) keys.push_back({ h.id, h.mods });
    std::wstring failed;
    plain = true;
    for (const int id : hotkeys::Start(g.hwnd, keys))
        for (const auto& h : kHotkeys) {
            if (h.id != id) continue;
            if (!failed.empty()) failed += L", ";
            failed += h.name;
            if (!h.mods) plain = false;
        }
    if (failed.empty()) return {};
    return L"다른 프로그램이 사용 중이라 캡처 단축키를 등록하지 못했습니다: " + failed + L"\n(우클릭 메뉴의 '화면 캡처'는 사용할 수 있습니다)";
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

// ---------------------------------------------------------------------------
// Image editing: shapes, text, numbers and mosaic on top of the image (model and drawing: annotate.cpp)
// ---------------------------------------------------------------------------
using annotate::Tool;

static const uint32_t kEditColors[] = { 0xE53935, 0xFFC107, 0x43A047, 0x1E88E5, 0x000000, 0xFFFFFF };
constexpr int kEditColorCount = static_cast<int>(ARRAYSIZE(kEditColors));
constexpr int kEditSizeCount = 3;

// Toolbar buttons: tools are 0..10, then these.
enum : int { EB_COLOR = 20, EB_SIZE = 40, EB_TURN_LEFT = 45, EB_TURN_RIGHT, EB_UNDO = 50, EB_REDO, EB_DELETE, EB_DRAG, EB_COPY, EB_SAVE, EB_CLOSE, EB_SAVE_AS };

struct EditButton {
    int id;
    RECT r;
};

// In the window the buttons have names below them, unless it is too small for that.
static bool NamedButtons() {
    const RECT rc = ClientRect();
    return !g.inplace.on && rc.right >= 560 * g.dpi && rc.bottom >= 460 * g.dpi;
}

// Lays the buttons out left to right, wrapping when narrow: at the top of the window or, when editing on the
// screen, next to the capture. Returns the area of the bar.
static RECT LayoutEditBar(std::vector<EditButton>* out) {
    static const int groups[][annotate::kToolCount + 1] = {
        { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, -1 },
        { EB_COLOR, EB_COLOR + 1, EB_COLOR + 2, EB_COLOR + 3, EB_COLOR + 4, EB_COLOR + 5, -1 },
        { EB_SIZE, EB_SIZE + 1, EB_SIZE + 2, -1 },
        { EB_TURN_LEFT, EB_TURN_RIGHT, -1 },  // not on the screen: the capture must stay where it was
        { EB_UNDO, EB_REDO, EB_DELETE, -1 },
        { EB_DRAG, EB_COPY, EB_SAVE, EB_SAVE_AS, EB_CLOSE, -1 },
    };
    const bool named = NamedButtons();
    const auto px = [](float v) { return static_cast<int>(v * g.dpi); };
    const int pad = px(named ? 5.0f : 6.0f), gap = px(named ? 9.0f : 12.0f), rowH = px(named ? 48.0f : 34.0f), swatch = px(24);
    const RECT m = g.inplace.mon;
    const int width = g.inplace.on ? m.right - m.left : ClientRect().right;
    int x = pad, y = pad + static_cast<int>(TopBarHeight() + TabBarHeight()), right = 0;
    for (const auto& grp : groups) {
        if (grp[0] == EB_TURN_LEFT && g.inplace.on) continue;
        if (x > pad) x += gap;
        if (named && grp[0] == EB_COLOR) {  // two rows of three
            if (x + 3 * swatch > width - pad) {
                x = pad;
                y += rowH;
            }
            if (out)
                for (int i = 0; i < 6; ++i) {
                    const int l = x + i % 3 * swatch, t = y + i / 3 * swatch;
                    out->push_back({ grp[i], { l, t, l + swatch, t + swatch } });
                }
            x += 3 * swatch;
            continue;
        }
        const int cell = px(!named ? 34.0f : grp[0] == EB_SIZE ? 36.0f : 42.0f);
        for (const int* id = grp; *id >= 0; ++id) {
            if (*id == EB_SAVE_AS && g.inplace.on) continue;  // there is no file yet: saving always asks
            if (x + cell > width - pad && x > pad) {
                x = pad;
                y += rowH;
            }
            if (out) out->push_back({ *id, { x, y, x + cell, y + rowH } });
            x += cell;
            right = std::max(right, x);
        }
    }
    RECT bar{ 0, 0, width, y + rowH + pad };
    if (g.inplace.on) {  // below the capture, or above it, or inside its bottom edge when neither fits
        bar.right = right + pad;
        const RECT& a = g.inplace.area;
        const int h = bar.bottom, dist = static_cast<int>(10 * g.dpi);
        const int bx = std::clamp<int>(a.right - bar.right, m.left, std::max<int>(m.left, m.right - bar.right));
        int by = a.bottom + dist;
        if (by + h > m.bottom) by = a.top - dist - h;
        if (by < m.top) by = std::min(a.bottom, m.bottom) - dist - h;
        OffsetRect(&bar, bx, by);
        if (out)
            for (auto& e : *out) OffsetRect(&e.r, bx, by);
    }
    return bar;
}

static float TopInset() {
    return g.edit && !g.inplace.on ? static_cast<float>(LayoutEditBar(nullptr).bottom) : TopBarHeight() + TabBarHeight();
}

static bool InEditBar(int x, int y) {
    const RECT bar = LayoutEditBar(nullptr);
    return PtInRect(&bar, { x, y }) != FALSE;
}

static int EditButtonAt(int x, int y) {
    std::vector<EditButton> b;
    LayoutEditBar(&b);
    for (const auto& e : b)
        if (PtInRect(&e.r, { x, y })) return e.id;
    return -1;
}

static annotate::Gfx EditGfx() {
    g.pixels.SetImage(g.image.Get());
    return { g.d2d.Get(), g.dwrite.Get(), &g.pixels };
}

static D2D1_POINT_2F ToImage(int x, int y, bool clamp) {
    D2D1_POINT_2F p{ (x - g.offX) / g.scale, (y - g.offY) / g.scale };
    if (clamp) {
        p.x = std::clamp(p.x, 0.0f, static_cast<float>(g.imgW));
        p.y = std::clamp(p.y, 0.0f, static_cast<float>(g.imgH));
    }
    return p;
}

static int NextNumber() { return std::max(annotate::NextNumber(g.doc.Items()), g.doc.LastNumber() + 1); }

// Size in image pixels. Photos shown scaled down get proportionally bigger strokes, so they look the same on screen.
static float EditSizeFor(Tool t) {
    if (t == Tool::Mosaic) {  // not by zoom: a bigger size must always hide more than a smaller one chosen earlier
        static const float block[] = { 10, 16, 28 };
        UINT w = g.imgW, h = g.imgH;
        if (g.original) g.original->GetSize(&w, &h);  // cropping doesn't make the blocks finer
        return std::round(block[g.set.editSize] * std::max(1.0f, std::max(w, h) / 1920.0f));
    }
    static const float stroke[] = { 2.5f, 4.5f, 8 }, marker[] = { 12, 20, 32 }, text[] = { 18, 28, 44 }, number[] = { 24, 34, 50 };
    const float* s = t == Tool::Marker ? marker : t == Tool::Text ? text : t == Tool::Number ? number : stroke;
    return s[g.set.editSize] * g.dpi / std::min(1.0f, g.scale);
}

static void EditChanged() {
    UpdateTitle();
    Invalidate();
}

static bool ValidSelection() { return g.selItem >= 0 && g.selItem < static_cast<int>(g.doc.Items().size()); }

// The image with its annotations.
static HRESULT RenderEdited(IWICBitmap* image, const annotate::Doc& doc, annotate::Pixels& pixels, ComPtr<IWICBitmap>& out) {
    ComPtr<IWICFormatConverter> conv;
    HR(g.wic->CreateFormatConverter(&conv));
    HR(conv->Initialize(image, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom));
    ComPtr<IWICBitmap> bmp;
    HR(g.wic->CreateBitmapFromSource(conv.Get(), WICBitmapCacheOnLoad, &bmp));
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    ComPtr<ID2D1RenderTarget> rt;
    HR(g.d2d->CreateWicBitmapRenderTarget(bmp.Get(), props, &rt));
    ComPtr<ID2D1SolidColorBrush> brush;
    HR(rt->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &brush));
    rt->BeginDraw();
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    pixels.SetImage(image);
    for (const auto& it : doc.Items()) annotate::Draw({ g.d2d.Get(), g.dwrite.Get(), &pixels }, rt.Get(), brush.Get(), it);
    HR(rt->EndDraw());
    out = bmp;
    return S_OK;
}

// What saving / copying the still image should use.
static HRESULT ImageToSave(ComPtr<IWICBitmap>& out) {
    if (!g.image) return E_FAIL;
    if (!g.doc.Empty()) return RenderEdited(g.image.Get(), g.doc, g.pixels, out);
    out = g.image;
    return S_OK;
}

static bool EditsUnsaved() { return g.kind == MediaKind::Image && g.image && g.doc.Dirty(); }

// True if the file on screen is a capture of ours: saving edits may replace it without asking.
static bool ShowingOwnCapture() {
    if (g.unsaved || g.fileIndex < 0 || g.fileIndex >= static_cast<int>(g.files.size())) return false;
    return std::any_of(g.ownCaptures.begin(), g.ownCaptures.end(),
        [](const std::wstring& p) { return _wcsicmp(p.c_str(), g.files[g.fileIndex].c_str()) == 0; });
}

// True if our capture's file lacks the edits on screen (even if they were saved to another file).
static bool OwnCaptureOutdated() { return g.image && ShowingOwnCapture() && g.doc.Rev() != g.fileRev; }

// True if the image was cropped (or a crop was undone) since its file was written. Saving must not replace the
// file without asking then: what was cut off would be lost.
static bool CroppedSinceFile() { return g.doc.CropRev() != g.fileCrop; }

// Suggested name for an edited version of the image file `stem`, so that the two can be told apart.
static std::wstring EditedName(const std::wstring& stem, bool cropped) {
    const std::wstring suffix = cropped ? L"_자르기" : L"_편집";
    const size_t at = stem.rfind(suffix);  // also "name_자르기 (2)"
    if (at == std::wstring::npos) return stem + suffix;
    const std::wstring rest = stem.substr(at + suffix.size());
    const bool counted = rest.size() > 3 && rest.compare(0, 2, L" (") == 0 && rest.back() == L')' &&
                         rest.find_first_not_of(L"0123456789", 2) == rest.size() - 1;
    return rest.empty() || counted ? stem.substr(0, at + suffix.size()) : stem + suffix;
}

// --- Text entry: a real edit control, so the Korean IME works as usual ---
static WNDPROC g_editProc = nullptr;

static std::wstring WindowText(HWND h) {
    std::wstring s(static_cast<size_t>(GetWindowTextLengthW(h)) + 1, L'\0');
    GetWindowTextW(h, s.data(), static_cast<int>(s.size()));
    s.resize(wcslen(s.c_str()));
    s.erase(std::remove(s.begin(), s.end(), L'\r'), s.end());
    return s;
}

static void EndTextEdit(bool keep) {
    HWND e = g.textEdit;
    if (!e) return;
    const bool hadFocus = GetFocus() == e;
    if (hadFocus) SetFocus(g.hwnd);  // also makes the IME deliver a syllable that is still being composed
    g.textEdit = nullptr;            // before destroying it, so its notifications are ignored
    std::wstring s = WindowText(e);
    while (!s.empty() && iswspace(s.back())) s.pop_back();
    DestroyWindow(e);
    if (g.textFont) DeleteObject(g.textFont);
    g.textFont = nullptr;
    const int idx = g.textItem;
    g.textItem = -1;
    const bool existing = idx >= 0 && idx < static_cast<int>(g.doc.Items().size());
    if (keep && existing) {
        const annotate::Item& old = g.doc.Items()[idx];
        if (s.empty()) {
            auto& items = g.doc.Change();
            items.erase(items.begin() + idx);
            g.selItem = -1;
        } else if (old.text != s || old.color != g.textDraft.color || old.size != g.textDraft.size) {
            annotate::Item& it = g.doc.Change()[idx];
            it = g.textDraft;
            it.text = s;
        }
    } else if (keep && !s.empty()) {
        g.textDraft.text = s;
        g.doc.Change().push_back(g.textDraft);
    }
    EditChanged();
}

// Font and size of the edit control follow the text, so it looks like the result.
static void LayoutTextEdit() {
    if (!g.textEdit) return;
    const float px = g.textDraft.size * g.scale;
    HFONT font = CreateFontW(-std::max(8, static_cast<int>(std::lround(px))), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Malgun Gothic");
    SendMessageW(g.textEdit, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
    if (g.textFont) DeleteObject(g.textFont);
    g.textFont = font;
    std::wstring s = WindowText(g.textEdit);
    if (s.empty() || s.back() == L'\n') s += L' ';
    const D2D1_SIZE_F sz = annotate::TextSize(EditGfx(), s, g.textDraft.size);
    const int w = std::max(static_cast<int>(120 * g.dpi), static_cast<int>(sz.width * g.scale + px * 1.5f));
    const int h = static_cast<int>(sz.height * g.scale + px * 0.3f);
    SetWindowPos(g.textEdit, HWND_TOP, static_cast<int>(g.offX + g.textDraft.pts[0].x * g.scale),
        static_cast<int>(g.offY + g.textDraft.pts[0].y * g.scale), w, h, SWP_NOACTIVATE);
    InvalidateRect(g.textEdit, nullptr, TRUE);
}

static LRESULT CALLBACK TextEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_KEYDOWN && (wParam == VK_ESCAPE || (wParam == VK_RETURN && GetKeyState(VK_CONTROL) < 0))) {
        PostMessageW(g.hwnd, WM_APP_TEXT_END, wParam != VK_ESCAPE, reinterpret_cast<LPARAM>(hwnd));
        return 0;
    }
    if (msg == WM_KEYDOWN && wParam == 'A' && GetKeyState(VK_CONTROL) < 0) {
        SendMessageW(hwnd, EM_SETSEL, 0, -1);
        return 0;
    }
    if (msg == WM_KEYDOWN && wParam == 'S' && GetKeyState(VK_CONTROL) < 0) {  // both finish the text first
        PostMessageW(g.hwnd, WM_COMMAND, GetKeyState(VK_SHIFT) < 0 ? ID_SAVEAS : ID_SAVE_EDITS, 0);
        return 0;
    }
    if (msg == WM_CHAR && (wParam == 0x13 || wParam == 0x1B || wParam == 0x0A || wParam == 0x01)) return 0;  // their characters would beep
    return CallWindowProcW(g_editProc, hwnd, msg, wParam, lParam);
}

// New text at `pos`, or an existing text item when `index` >= 0.
static void StartTextEdit(D2D1_POINT_2F pos, int index) {
    EndTextEdit(true);
    std::wstring text;
    if (index >= 0) {
        g.textDraft = g.doc.Items()[index];
        for (wchar_t c : g.textDraft.text) {
            if (c == L'\n') text += L'\r';
            text += c;
        }
    } else {
        g.textDraft = annotate::Item{};
        g.textDraft.type = Tool::Text;
        g.textDraft.pts = { pos };
        g.textDraft.color = kEditColors[g.set.editColor];
        g.textDraft.size = EditSizeFor(Tool::Text);
    }
    g.textItem = index;
    g.textEdit = CreateWindowExW(0, L"EDIT", text.c_str(), WS_CHILD | ES_MULTILINE | ES_AUTOHSCROLL | ES_AUTOVSCROLL, 0, 0, 10, 10,
        g.hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!g.textEdit) return;
    g_editProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(g.textEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(TextEditProc)));
    LayoutTextEdit();
    ShowWindow(g.textEdit, SW_SHOW);
    SetFocus(g.textEdit);
    SendMessageW(g.textEdit, EM_SETSEL, text.size(), static_cast<LPARAM>(text.size()));
    Invalidate();
}

// --- Cropping ---
enum : int { CROP_LEFT = 1, CROP_TOP = 2, CROP_RIGHT = 4, CROP_BOTTOM = 8, CROP_MOVE = 16, CROP_NEW = 32 };

static void LeaveCropTool() {
    g.cropSet = false;
    if (g.tool != Tool::Crop) return;
    g.tool = g.toolBeforeCrop;
    g.toast.clear();  // the instructions
}

// After cropping, undo or redo: shows the image that belongs to the current state, keeping it in place.
static void SyncDocImage() {
    IWICBitmap* want = g.doc.Image() ? g.doc.Image() : g.original.Get();
    if (!want || want == g.image.Get()) return;
    g.image = want;
    g.image->GetSize(&g.imgW, &g.imgH);
    g.bitmap.Reset();
    g.cropSet = false;
    const POINT o = g.doc.Origin();
    g.offX += (o.x - g.origin.x) * g.scale;
    g.offY += (o.y - g.origin.y) * g.scale;
    g.origin = o;
    if (g.inplace.on) {
        const LONG x = std::lround(g.offX), y = std::lround(g.offY);
        g.inplace.area = { x, y, x + static_cast<LONG>(g.imgW), y + static_cast<LONG>(g.imgH) };
    } else if (g.fit) {
        FitView();
    }
}

static bool ApplyCrop() {
    if (!g.cropSet || !g.image) return true;
    const RECT r = g.crop;
    const int w = r.right - r.left, h = r.bottom - r.top;
    const bool smaller = w != static_cast<int>(g.imgW) || h != static_cast<int>(g.imgH);
    if (smaller) {
        ComPtr<IWICBitmap> bmp;
        if (FAILED(g.wic->CreateBitmapFromSourceRect(g.image.Get(), r.left, r.top, w, h, &bmp))) {
            ShowToast(L"이미지를 자르지 못했습니다.");
            return false;
        }
        if (!g.original) g.original = g.image;
        auto& items = g.doc.Change();
        for (auto& it : items) annotate::Offset(it, static_cast<float>(-r.left), static_cast<float>(-r.top));
        items.erase(std::remove_if(items.begin(), items.end(), [&](const annotate::Item& it) {  // cut off completely
            const D2D1_RECT_F b = annotate::Bounds(EditGfx(), it);
            const float m = it.type == Tool::Arrow ? it.size * 2.5f + 2 : 0;  // the head is wider than the line
            return b.right + m <= 0 || b.bottom + m <= 0 || b.left - m >= w || b.top - m >= h;
        }), items.end());
        g.doc.SetImage(bmp.Get(), { g.origin.x + r.left, g.origin.y + r.top });
        g.doc.MarkCropped();
        g.selItem = -1;
        SyncDocImage();
    }
    LeaveCropTool();
    if (smaller && !g.inplace.on && !g.unsaved && g.fileIndex >= 0)
        ShowToast(L"잘랐습니다. 원본 파일은 그대로이고, 저장하면 새 이름으로 저장합니다.  ·  Ctrl+Z: 되돌리기");
    EditChanged();
    return true;
}

// After turning or undoing a change of the whole image: leaves no more empty space than needed.
static void KeepInView() {
    if (g.inplace.on || g.fit) return;
    const RECT rc = ClientRect();
    const float top = TopInset(), vw = static_cast<float>(rc.right);
    const float vh = std::max(1.0f, rc.bottom - top - (HasMediaBar() ? BarHeight() : 0.0f));
    const float w = vw - g.imgW * g.scale, h = vh - g.imgH * g.scale;  // room left; < 0: bigger than the view
    g.offX = std::clamp(g.offX, std::min(w, 0.0f), std::max(w, 0.0f));
    g.offY = std::clamp(g.offY, top + std::min(h, 0.0f), top + std::max(h, 0.0f));
}

// Puts what was in the middle of the view (`before`, in the picture of w x h before turning) there again.
static void CenterTurned(D2D1_POINT_2F before, float w, float h, int dir) {
    if (g.fit) return FitView();
    const D2D1_MATRIX_3X2_F m = TurnMatrix(dir, w, h);
    const D2D1_POINT_2F p{ before.x * m._11 + before.y * m._21 + m._31, before.x * m._12 + before.y * m._22 + m._32 };
    g.offX = ClientRect().right / 2.0f - p.x * g.scale;
    g.offY = ViewCenterY() - p.y * g.scale;
    KeepInView();
}

// Turns what is on screen by 90 degrees, `dir` = 1 clockwise or -1.
static void Turn(int dir) {
    if (!CanTurn() || g.editDrag != EditDrag::None) return;
    const float oldW = static_cast<float>(g.imgW), oldH = static_cast<float>(g.imgH);
    const D2D1_POINT_2F middle = ToImage(ClientRect().right / 2, static_cast<int>(ViewCenterY()), true);
    if (g.kind != MediaKind::Image) {
        g.turns = (g.turns + dir) & 3;
        if (g.kind == MediaKind::Video) {
            LayoutVideo();
        } else {
            std::swap(g.imgW, g.imgH);
            CenterTurned(middle, oldW, oldH, dir);
        }
        UpdateTitle();
        Invalidate();
        return;
    }
    EndTextEdit(true);
    LeaveCropTool();
    // Turns in a row are one undo step, and four of them are none at all.
    const bool more = g.turnRev && g.turnRev == g.doc.Rev();
    const int total = ((more ? g.imageTurns : 0) + dir) & 3;
    if (more && total == 0) {
        g.doc.CancelChange();
        g.turnRev = 0;
    } else {
        ComPtr<IWICBitmap> bmp;  // the annotations become part of the image: text can't be turned as an item
        if (FAILED(ImageToSave(bmp)) || FAILED(ApplyTransform(bmp, TurnOption(dir)))) {
            ShowToast(L"이미지를 회전하지 못했습니다.");
            return;
        }
        const bool viewOnly = !g.doc.Dirty();
        if (!g.original) g.original = g.image;
        const int dx = (static_cast<int>(g.imgW) - static_cast<int>(g.imgH)) / 2;  // around the centre
        const int last = NextNumber() - 1;
        (more ? g.doc.Continue() : g.doc.Change()).clear();
        g.doc.SetLastNumber(last);
        g.doc.SetImage(bmp.Get(), { g.origin.x + dx, g.origin.y - dx });
        if (viewOnly) g.doc.SetViewOnly();
        g.imageTurns = total;
        g.turnRev = g.doc.Rev();
    }
    g.selItem = -1;
    SyncDocImage();
    CenterTurned(middle, oldW, oldH, dir);
    EditChanged();
}

// Before saving, copying or dragging out: what is being typed or marked counts as done. Returns false if the
// crop failed: the parts to be cut off must not get out then.
static bool FinishInput() {
    EndTextEdit(true);
    return !g.edit || g.tool != Tool::Crop || ApplyCrop();
}

static D2D1_RECT_F CropOnScreen() {
    return { g.offX + g.crop.left * g.scale, g.offY + g.crop.top * g.scale, g.offX + g.crop.right * g.scale, g.offY + g.crop.bottom * g.scale };
}

// "Crop" and "cancel" next to the marked area: below, above or inside it, clear of the toolbar.
static void CropButtons(RECT out[2]) {
    const D2D1_RECT_F c = CropOnScreen();
    RECT view = g.inplace.on ? g.inplace.mon : ClientRect();
    if (!g.inplace.on) view.top = static_cast<LONG>(TopInset());
    const int w = static_cast<int>(112 * g.dpi), h = static_cast<int>(32 * g.dpi), gap = static_cast<int>(6 * g.dpi);
    const int total = w * 2 + gap, dist = static_cast<int>(10 * g.dpi);
    const int x = std::clamp<int>(static_cast<int>(c.right) - total, view.left, std::max<int>(view.left, view.right - total));
    const RECT bar = LayoutEditBar(nullptr);
    const int ys[] = { static_cast<int>(c.bottom) + dist, static_cast<int>(c.top) - dist - h,
        std::min<int>(static_cast<int>(c.bottom), view.bottom) - dist - h, static_cast<int>(bar.top) - dist - h,
        static_cast<int>(bar.bottom) + dist };
    int y = ys[2];
    for (int cand : ys) {
        const RECT box{ x, cand, x + total, cand + h };
        RECT overlap{};
        if (cand >= view.top && cand + h <= view.bottom && !IntersectRect(&overlap, &box, &bar)) {
            y = cand;
            break;
        }
    }
    out[0] = { x, y, x + w, y + h };
    out[1] = { x + w + gap, y, x + total, y + h };
}

static int CropButtonAt(int x, int y) {
    if (!g.cropSet || g.editDrag != EditDrag::None) return -1;
    RECT b[2];
    CropButtons(b);
    return PtInRect(&b[0], { x, y }) ? 0 : PtInRect(&b[1], { x, y }) ? 1 : -1;
}

static int CropHit(int x, int y) {
    if (!g.cropSet) return CROP_NEW;
    const D2D1_RECT_F c = CropOnScreen();
    const float tol = 8 * g.dpi, tx = std::min(tol, (c.right - c.left) / 4), ty = std::min(tol, (c.bottom - c.top) / 4);
    if (x < c.left - tol || x > c.right + tol || y < c.top - tol || y > c.bottom + tol) return CROP_NEW;
    int hit = 0;
    if (x < c.left + tx) hit |= CROP_LEFT;
    else if (x > c.right - tx) hit |= CROP_RIGHT;
    if (y < c.top + ty) hit |= CROP_TOP;
    else if (y > c.bottom - ty) hit |= CROP_BOTTOM;
    return hit ? hit : CROP_MOVE;
}

static void MoveCrop(const RECT& from, int dx, int dy) {
    dx = std::clamp<int>(dx, -from.left, static_cast<int>(g.imgW) - from.right);
    dy = std::clamp<int>(dy, -from.top, static_cast<int>(g.imgH) - from.bottom);
    g.crop = { from.left + dx, from.top + dy, from.right + dx, from.bottom + dy };
}

static void CropDrag(D2D1_POINT_2F raw) {
    const LONG W = static_cast<LONG>(g.imgW), H = static_cast<LONG>(g.imgH);
    const RECT& from = g.cropBefore;
    if (g.cropGrab == CROP_NEW) {
        const D2D1_POINT_2F a = g.cropAnchor;
        D2D1_POINT_2F b = raw;
        if (GetKeyState(VK_SHIFT) < 0) {  // a square, no bigger than the room there is
            const float d = std::min({ std::max(std::fabs(raw.x - a.x), std::fabs(raw.y - a.y)), raw.x < a.x ? a.x : W - a.x, raw.y < a.y ? a.y : H - a.y });
            b = { a.x + std::copysign(d, raw.x - a.x), a.y + std::copysign(d, raw.y - a.y) };
        }
        RECT r{ std::lround(std::min(a.x, b.x)), std::lround(std::min(a.y, b.y)), std::lround(std::max(a.x, b.x)), std::lround(std::max(a.y, b.y)) };
        const RECT all{ 0, 0, W, H };
        g.cropSet = IntersectRect(&g.crop, &r, &all) != FALSE;
        return;
    }
    const int dx = std::lround(raw.x - g.cropAnchor.x), dy = std::lround(raw.y - g.cropAnchor.y);
    if (g.cropGrab == CROP_MOVE) return MoveCrop(from, dx, dy);
    if (g.cropGrab & CROP_LEFT) g.crop.left = std::clamp<LONG>(from.left + dx, 0, from.right - 1);
    if (g.cropGrab & CROP_RIGHT) g.crop.right = std::clamp<LONG>(from.right + dx, from.left + 1, W);
    if (g.cropGrab & CROP_TOP) g.crop.top = std::clamp<LONG>(from.top + dy, 0, from.bottom - 1);
    if (g.cropGrab & CROP_BOTTOM) g.crop.bottom = std::clamp<LONG>(from.bottom + dy, from.top + 1, H);
    const bool corner = (g.cropGrab & (CROP_LEFT | CROP_RIGHT)) && (g.cropGrab & (CROP_TOP | CROP_BOTTOM));
    if (corner && GetKeyState(VK_SHIFT) < 0) {
        const bool l = (g.cropGrab & CROP_LEFT) != 0, t = (g.cropGrab & CROP_TOP) != 0;
        const LONG d = std::min({ std::max(g.crop.right - g.crop.left, g.crop.bottom - g.crop.top), l ? from.right : W - from.left,
            t ? from.bottom : H - from.top });
        (l ? g.crop.left : g.crop.right) = l ? from.right - d : from.left + d;
        (t ? g.crop.top : g.crop.bottom) = t ? from.bottom - d : from.top + d;
    }
}

static void DrawCrop() {
    if (!g.edit || g.tool != Tool::Crop || !g.cropSet) return;
    const D2D1_RECT_F c = CropOnScreen();
    const D2D1_RECT_F img = D2D1::RectF(g.offX, g.offY, g.offX + g.imgW * g.scale, g.offY + g.imgH * g.scale);
    const D2D1::ColorF shade(0, 0, 0, 0.55f);
    g.rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);  // no seams between the parts
    FillBox({ img.left, img.top, img.right, c.top }, shade);
    FillBox({ img.left, c.bottom, img.right, img.bottom }, shade);
    FillBox({ img.left, c.top, c.left, c.bottom }, shade);
    FillBox({ c.right, c.top, img.right, c.bottom }, shade);
    g.rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    g.brush->SetColor(D2D1::ColorF(theme::kGold));
    g.rt->DrawRectangle(c, g.brush.Get(), 2 * g.dpi);
    const float xs[] = { c.left, (c.left + c.right) / 2, c.right }, ys[] = { c.top, (c.top + c.bottom) / 2, c.bottom };
    for (int i = 0; i < 9; ++i) {
        if (i == 4 || (i % 3 == 1 && c.right - c.left < 40 * g.dpi) || (i / 3 == 1 && c.bottom - c.top < 40 * g.dpi)) continue;
        const D2D1_ELLIPSE e = D2D1::Ellipse({ xs[i % 3], ys[i / 3] }, 5 * g.dpi, 5 * g.dpi);
        g.brush->SetColor(D2D1::ColorF(theme::kPearl));
        g.rt->FillEllipse(e, g.brush.Get());
        g.brush->SetColor(D2D1::ColorF(theme::kGold));
        g.rt->DrawEllipse(e, g.brush.Get(), 1.5f * g.dpi);
    }
    const std::wstring size = std::to_wstring(g.crop.right - g.crop.left) + L" × " + std::to_wstring(g.crop.bottom - g.crop.top);
    const float lw = 110 * g.dpi, lh = 24 * g.dpi, top = g.inplace.on ? static_cast<float>(g.inplace.mon.top) : TopInset();
    const float ly = c.top - lh - 8 * g.dpi >= top ? c.top - lh - 8 * g.dpi : c.top + 8 * g.dpi;
    const D2D1_RECT_F label = D2D1::RectF(c.left, ly, c.left + lw, ly + lh);
    FillNotice(label, 4 * g.dpi);
    DrawLabel(size, g.fontUiCenter.Get(), label, D2D1::ColorF(theme::kInk));
    if (g.editDrag != EditDrag::None) return;  // out of the way while dragging
    RECT b[2];
    CropButtons(b);
    for (int i = 0; i < 2; ++i) {
        const D2D1_RECT_F r = D2D1::RectF(static_cast<float>(b[i].left), static_cast<float>(b[i].top), static_cast<float>(b[i].right),
            static_cast<float>(b[i].bottom));
        FillNotice(r, 4 * g.dpi);
        if (i == 0) {
            g.brush->SetColor(D2D1::ColorF(theme::kFern));
            g.rt->FillRoundedRectangle(D2D1::RoundedRect(r, 4 * g.dpi, 4 * g.dpi), g.brush.Get());
        }
        DrawLabel(i == 0 ? L"자르기 (Enter)" : L"취소 (Esc)", g.fontUiCenter.Get(), r, D2D1::ColorF(i == 0 ? theme::kPearl : theme::kInk));
    }
}

// --- Commands ---
static void SetEditMode(bool on) {
    if (on && (g.kind != MediaKind::Image || !g.image || !g.errorText.empty())) {
        ShowToast(L"이미지를 열었을 때 편집할 수 있습니다 (GIF · 동영상 제외).");
        return;
    }
    EndTextEdit(true);
    LeaveCropTool();
    g.edit = on;
    g.selItem = g.hotButton = -1;
    g.editDrag = EditDrag::None;
    if (g.fit) FitView();
    EditChanged();
}

// Ctrl+S while editing: our own captures are updated in place, unless they were cropped. That and anything else
// goes through "save as".
static void SaveEdits() {
    if (g.inplace.on) return InPlaceSave();
    if (!FinishInput()) return;
    if (!ShowingOwnCapture()) {
        SaveAsDialog();
        return;
    }
    const std::wstring path = g.files[g.fileIndex];
    if (!OwnCaptureOutdated()) {
        ShowToast(L"이미 저장되어 있습니다: " + path);
        return;
    }
    if (CroppedSinceFile()) return SaveAsDialog();
    ComPtr<IWICBitmap> bmp;
    if (FAILED(ImageToSave(bmp)) || FAILED(SaveImageFile(bmp.Get(), path))) {
        ShowToast(L"저장하지 못했습니다: " + path);
        return;
    }
    g.doc.MarkSaved();  // the next turn is a step of its own
    g.turnRev = 0;
    g.fileRev = g.doc.Rev();
    g.fileCrop = g.doc.CropRev();
    FileWritten(path, g.tab);
    UpdateTitle();
    ShowToast(L"저장했습니다: " + path);
}

static void DeleteSelected() {
    if (!ValidSelection()) return;
    auto& items = g.doc.Change();
    items.erase(items.begin() + g.selItem);
    g.selItem = -1;
    EditChanged();
}

static void EditUndo(bool redo) {
    EndTextEdit(true);
    if (redo) g.doc.Redo();
    else g.doc.Undo();
    g.selItem = -1;
    const IWICBitmap* before = g.image.Get();
    SyncDocImage();
    if (g.image.Get() != before) KeepInView();
    EditChanged();
}

// Colour / size buttons also change the selected item (or the text being typed).
static void ApplyStyle(bool color) {
    SaveSettings();
    const uint32_t c = kEditColors[g.set.editColor];
    if (g.textEdit) {
        if (color) g.textDraft.color = c;
        else g.textDraft.size = EditSizeFor(Tool::Text);
        LayoutTextEdit();
    } else if (ValidSelection() && !(color && g.doc.Items()[g.selItem].type == Tool::Mosaic)) {  // a mosaic has no colour
        annotate::Item& it = g.doc.Change()[g.selItem];
        if (color) it.color = c;
        else it.size = EditSizeFor(it.type);
    }
    EditChanged();
}

static void EditPress(int id) {
    if (id >= EB_COLOR && id < EB_COLOR + kEditColorCount) {
        g.set.editColor = id - EB_COLOR;
        return ApplyStyle(true);
    }
    if (id >= EB_SIZE && id < EB_SIZE + kEditSizeCount) {
        g.set.editSize = id - EB_SIZE;
        return ApplyStyle(false);
    }
    EndTextEdit(true);
    SetFocus(g.hwnd);
    switch (id) {
    case EB_TURN_LEFT: Turn(-1); break;
    case EB_TURN_RIGHT: Turn(1); break;
    case EB_UNDO: EditUndo(false); break;
    case EB_REDO: EditUndo(true); break;
    case EB_DELETE: DeleteSelected(); break;
    case EB_COPY: CopyCurrentImage(); break;
    case EB_SAVE: SaveEdits(); break;
    case EB_SAVE_AS: SaveAsDialog(); break;
    case EB_CLOSE: g.inplace.on ? InPlaceCancel() : SetEditMode(false); break;
    default:
        if (id == static_cast<int>(Tool::Crop)) {
            if (g.tool != Tool::Crop) {
                g.toolBeforeCrop = g.tool;
                ShowToast(L"남길 부분을 끌어서 지정하세요. Enter: 자르기  ·  Esc: 취소  ·  Shift: 정사각형");
            }
        } else {
            g.cropSet = false;
        }
        g.tool = static_cast<Tool>(id);
        g.selItem = -1;
        EditChanged();
        break;
    }
}

// --- Mouse ---
// Returns false when the viewer should handle the press (dragging the image).
static bool EditDown(int x, int y, bool dbl) {
    if (!g.edit) return false;
    if (dbl && g.cropButtonPressed) return true;  // the other half belongs to a button that is gone now
    g.cropButtonPressed = false;
    const int btn = EditButtonAt(x, y);
    if (btn == EB_DRAG) {
        POINT pt{ x, y };
        ClientToScreen(g.hwnd, &pt);
        if (DragDetect(g.hwnd, pt)) DragOut();
        else ShowToast(L"이 버튼을 누른 채로 폴더 · 메신저 · 메일 등에 끌어다 놓으면 이미지 사본이 전달됩니다.");
        return true;
    }
    if (btn >= 0) {
        EditPress(btn);
        return true;
    }
    if (InEditBar(x, y)) return true;
    if (g.textEdit) {  // a click elsewhere finishes the text
        EndTextEdit(true);
        return true;
    }
    SetFocus(g.hwnd);
    const auto& items = g.doc.Items();
    const D2D1_POINT_2F raw = ToImage(x, y, false), p = ToImage(x, y, true);
    const bool onImage = raw.x == p.x && raw.y == p.y;
    const float tol = 6 * g.dpi / g.scale;
    if (g.tool == Tool::Crop) {
        const int b = CropButtonAt(x, y), hit = CropHit(x, y);
        g.cropButtonPressed = b >= 0;
        if (b == 0 || (dbl && hit == CROP_MOVE)) {
            ApplyCrop();
        } else if (b == 1) {
            LeaveCropTool();
            EditChanged();
        } else {
            g.cropGrab = hit;
            g.cropSetBefore = g.cropSet;
            g.cropBefore = g.crop;
            g.cropAnchor = hit == CROP_NEW ? p : raw;
            g.editDrag = EditDrag::Crop;
            g.dragRecorded = false;
            g.dragLast = raw;
            SetCapture(g.hwnd);
            Invalidate();
        }
        return true;
    }
    if (g.tool == Tool::Select) {
        if (ValidSelection()) {
            const auto grips = annotate::Grips(items[g.selItem]);
            for (size_t i = 0; i < grips.size(); ++i)
                if (std::hypot(raw.x - grips[i].x, raw.y - grips[i].y) <= tol * 1.5f) {
                    g.editDrag = EditDrag::Grip;
                    g.grip = static_cast<int>(i);
                    g.dragRecorded = false;
                    g.dragLast = raw;
                    SetCapture(g.hwnd);
                    return true;
                }
        }
        g.selItem = annotate::HitTest(EditGfx(), items, raw, tol);
        Invalidate();
        if (g.selItem < 0) return dbl || g.inplace.on;  // empty spot: drag the image
        if (dbl && items[g.selItem].type == Tool::Text) {
            StartTextEdit(items[g.selItem].pts[0], g.selItem);
            return true;
        }
        g.editDrag = EditDrag::Move;
        g.dragRecorded = false;
        g.dragLast = raw;
        SetCapture(g.hwnd);
        return true;
    }
    if (g.tool == Tool::Text) {
        const int hit = annotate::HitTest(EditGfx(), items, raw, 0);
        if (onImage) StartTextEdit(p, hit >= 0 && items[hit].type == Tool::Text ? hit : -1);
        return true;
    }
    if (g.tool == Tool::Number) {
        if (!onImage) return true;
        annotate::Item it;
        it.type = Tool::Number;
        it.pts = { p };
        it.color = kEditColors[g.set.editColor];
        it.size = EditSizeFor(Tool::Number);
        it.number = NextNumber();
        g.doc.Change().push_back(it);
        EditChanged();
        return true;
    }
    g.draft = annotate::Item{};
    g.draft.type = g.tool;
    g.draft.color = kEditColors[g.set.editColor];
    g.draft.size = EditSizeFor(g.tool);
    const bool stroke = g.tool == Tool::Pen || g.tool == Tool::Marker;
    g.draft.pts.assign(stroke ? 1 : 2, p);
    g.editDrag = EditDrag::Draw;
    SetCapture(g.hwnd);
    Invalidate();
    return true;
}

// Shift: squares / circles, and lines in 45 degree steps.
static D2D1_POINT_2F Constrain(Tool t, D2D1_POINT_2F a, D2D1_POINT_2F b) {
    if (GetKeyState(VK_SHIFT) >= 0) return b;
    const float dx = b.x - a.x, dy = b.y - a.y;
    if (t == Tool::Rect || t == Tool::Ellipse || t == Tool::Mosaic) {
        const float d = std::max(std::fabs(dx), std::fabs(dy));
        return { a.x + std::copysign(d, dx), a.y + std::copysign(d, dy) };
    }
    const float step = 3.14159265f / 4, ang = std::round(std::atan2(dy, dx) / step) * step, len = std::hypot(dx, dy);
    return { a.x + std::cos(ang) * len, a.y + std::sin(ang) * len };
}

static bool EditMove(int x, int y) {
    if (!g.edit) return false;
    if (g.editDrag == EditDrag::None) {
        const int hot = EditButtonAt(x, y);
        if (hot != g.hotButton) {
            g.hotButton = hot;
            Invalidate();
        }
        TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, g.hwnd, 0 };
        TrackMouseEvent(&tme);
        return false;
    }
    const D2D1_POINT_2F raw = ToImage(x, y, false), p = ToImage(x, y, true);
    if (g.editDrag == EditDrag::Crop) {
        // A plain click (also the first one of a double click) changes nothing.
        if (!g.dragRecorded && std::hypot(raw.x - g.dragLast.x, raw.y - g.dragLast.y) * g.scale <= 4) return true;
        g.dragRecorded = true;
        CropDrag(raw);
    } else if (g.editDrag == EditDrag::Draw) {
        if (g.draft.type == Tool::Pen || g.draft.type == Tool::Marker) g.draft.pts.push_back(p);
        else g.draft.pts[1] = Constrain(g.draft.type, g.draft.pts[0], p);
    } else if (ValidSelection()) {
        if (!g.dragRecorded && std::hypot(raw.x - g.dragLast.x, raw.y - g.dragLast.y) * g.scale < 2) return true;  // just a click
        annotate::Item& it = (g.dragRecorded ? g.doc.Continue() : g.doc.Change())[g.selItem];  // one undo step per drag
        g.dragRecorded = true;
        if (g.editDrag == EditDrag::Move) {
            annotate::Offset(it, raw.x - g.dragLast.x, raw.y - g.dragLast.y);
            g.dragLast = raw;
        } else {
            const auto grips = annotate::Grips(it);
            const size_t n = grips.size();
            annotate::MoveGrip(it, g.grip, n ? Constrain(it.type, grips[(g.grip + n / 2) % n], p) : p);
        }
    }
    Invalidate();
    return true;
}

static void EditUp(bool keep) {
    if (g.editDrag == EditDrag::None) return;
    const EditDrag was = g.editDrag;
    g.editDrag = EditDrag::None;
    if (was == EditDrag::Crop) {
        if (!keep || !g.cropSet) {
            g.cropSet = g.cropSetBefore;
            g.crop = g.cropBefore;
        }
    } else if (was == EditDrag::Draw) {
        const bool stroke = g.draft.type == Tool::Pen || g.draft.type == Tool::Marker;
        const bool big = stroke || std::hypot(g.draft.pts[1].x - g.draft.pts[0].x, g.draft.pts[1].y - g.draft.pts[0].y) * g.scale > 3;
        if (keep && big) g.doc.Change().push_back(g.draft);
    } else if (!keep && g.dragRecorded) {
        g.doc.CancelChange();
    }
    EditChanged();
}

// Keys that mean something else while editing. Returns false to fall through to the viewer's keys.
static bool EditKey(WPARAM vk) {
    if (!g.edit) return false;
    const bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    if (g.editDrag != EditDrag::None) {
        if (vk == VK_ESCAPE) {
            EditUp(false);
            ReleaseCapture();
        }
        return true;  // nothing may replace the image in the middle of a drag
    }
    const float step = (shift ? 10.0f : 1.0f) / std::min(1.0f, g.scale);
    switch (vk) {
    case 'Z': if (ctrl) EditUndo(shift); return true;
    case 'Y': if (ctrl) EditUndo(true); return true;
    case 'S':
        if (ctrl && shift) SaveAsDialog();
        else if (ctrl) SaveEdits();
        return true;
    case VK_DELETE: DeleteSelected(); return true;
    case VK_RETURN:
        ApplyCrop();  // does nothing without a marked area
        return true;  // a held Enter must not go on to toggle full screen
    case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: {
        if (g.tool == Tool::Crop && g.cropSet) {
            const int s = shift ? 10 : 1;
            MoveCrop(RECT(g.crop), vk == VK_LEFT ? -s : vk == VK_RIGHT ? s : 0, vk == VK_UP ? -s : vk == VK_DOWN ? s : 0);
            Invalidate();
            return true;
        }
        if (!ValidSelection()) return false;
        // Moves in a row are one undo step: a held key would push everything else out of the history.
        const bool more = g.nudgeRev && g.nudgeRev == g.doc.Rev() && g.nudgeItem == g.selItem;
        annotate::Offset((more ? g.doc.Continue() : g.doc.Change())[g.selItem], vk == VK_LEFT ? -step : vk == VK_RIGHT ? step : 0,
            vk == VK_UP ? -step : vk == VK_DOWN ? step : 0);
        g.nudgeRev = g.doc.Rev();
        g.nudgeItem = g.selItem;
        EditChanged();
        return true;
    }
    case VK_ESCAPE:
        if (g.showHelp) return false;
        if (ValidSelection()) g.selItem = -1;
        else if (g.tool == Tool::Crop) LeaveCropTool();
        else if (g.inplace.on) { InPlaceCancel(); return true; }
        else if (g.tool != Tool::Select) g.tool = Tool::Select;
        else SetEditMode(false);
        EditChanged();
        return true;
    default: return false;
    }
}

static HCURSOR EditCursor(int x, int y) {
    LPCWSTR id = IDC_ARROW;
    if (!InEditBar(x, y)) {
        if (g.tool == Tool::Crop) {
            const int h = CropButtonAt(x, y) >= 0 ? 0 : g.editDrag == EditDrag::Crop ? g.cropGrab : CropHit(x, y);
            id = h == 0 ? IDC_ARROW : h == CROP_NEW ? IDC_CROSS : h == CROP_MOVE ? IDC_SIZEALL
               : h == CROP_LEFT || h == CROP_RIGHT ? IDC_SIZEWE : h == CROP_TOP || h == CROP_BOTTOM ? IDC_SIZENS
               : h == (CROP_LEFT | CROP_TOP) || h == (CROP_RIGHT | CROP_BOTTOM) ? IDC_SIZENWSE : IDC_SIZENESW;
        } else if (g.tool == Tool::Text) id = IDC_IBEAM;
        else if (g.tool != Tool::Select) id = IDC_CROSS;
        else if (g.editDrag != EditDrag::None || annotate::HitTest(EditGfx(), g.doc.Items(), ToImage(x, y, false), 6 * g.dpi / g.scale) >= 0)
            id = IDC_SIZEALL;
    }
    return LoadCursorW(nullptr, id);
}

// --- Drawing ---
static void DrawAnnotations() {
    if (g.doc.Empty() && g.editDrag != EditDrag::Draw) return;
    const D2D1_RECT_F img = D2D1::RectF(g.offX, g.offY, g.offX + g.imgW * g.scale, g.offY + g.imgH * g.scale);
    g.rt->PushAxisAlignedClip(img, D2D1_ANTIALIAS_MODE_ALIASED);
    g.rt->SetTransform(D2D1::Matrix3x2F::Scale(g.scale, g.scale) * D2D1::Matrix3x2F::Translation(g.offX, g.offY));
    g.rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    const auto& items = g.doc.Items();
    for (int i = 0; i < static_cast<int>(items.size()); ++i)
        if (!(g.textEdit && i == g.textItem)) annotate::Draw(EditGfx(), g.rt.Get(), g.brush.Get(), items[i]);
    if (g.editDrag == EditDrag::Draw) annotate::Draw(EditGfx(), g.rt.Get(), g.brush.Get(), g.draft);
    g.rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_DEFAULT);
    g.rt->SetTransform(D2D1::Matrix3x2F::Identity());
    g.rt->PopAxisAlignedClip();

    if (g.edit && ValidSelection() && !g.textEdit) {
        const D2D1_RECT_F b = annotate::Bounds(EditGfx(), items[g.selItem]);
        const float m = 3 * g.dpi;
        g.brush->SetColor(D2D1::ColorF(theme::kGold));
        g.rt->DrawRectangle(D2D1::RectF(g.offX + b.left * g.scale - m, g.offY + b.top * g.scale - m, g.offX + b.right * g.scale + m,
            g.offY + b.bottom * g.scale + m), g.brush.Get(), 1.0f * g.dpi);
        for (const auto& p : annotate::Grips(items[g.selItem])) {
            const D2D1_ELLIPSE e = D2D1::Ellipse({ g.offX + p.x * g.scale, g.offY + p.y * g.scale }, 5 * g.dpi, 5 * g.dpi);
            g.brush->SetColor(D2D1::ColorF(0xFFFFFF));
            g.rt->FillEllipse(e, g.brush.Get());
            g.brush->SetColor(D2D1::ColorF(theme::kGold));
            g.rt->DrawEllipse(e, g.brush.Get(), 1.5f * g.dpi);
        }
    }
}

static std::wstring EditButtonName(int id) {
    static const wchar_t* tools[] = { L"선택 · 이동", L"사각형", L"원", L"화살표", L"선", L"펜", L"형광펜", L"글씨", L"번호", L"모자이크", L"자르기" };
    static const wchar_t* colors[] = { L"빨강", L"노랑", L"초록", L"파랑", L"검정", L"하양" };
    static const wchar_t* sizes[] = { L"가늘게 · 작게", L"보통", L"굵게 · 크게" };
    if (id >= 0 && id < annotate::kToolCount) return tools[id];
    if (id >= EB_COLOR && id < EB_COLOR + kEditColorCount) return colors[id - EB_COLOR];
    if (id >= EB_SIZE && id < EB_SIZE + kEditSizeCount) return sizes[id - EB_SIZE];
    switch (id) {
    case EB_TURN_LEFT: return L"왼쪽으로 회전 (Shift+R)";
    case EB_TURN_RIGHT: return L"오른쪽으로 회전 (R)";
    case EB_UNDO: return L"뒤로 · 실행 취소 (Ctrl+Z)";
    case EB_REDO: return L"앞으로 · 다시 실행 (Ctrl+Y)";
    case EB_DELETE: return L"선택한 항목 삭제 (Delete)";
    case EB_DRAG: return L"끌어서 밖으로 사본 보내기";
    case EB_COPY: return g.inplace.on ? L"복사하고 닫기 (Ctrl+C)" : L"클립보드에 복사 (Ctrl+C)";
    case EB_SAVE: return g.inplace.on ? L"저장 · 폴더와 이름 고르기 (Ctrl+S)" : L"저장 (Ctrl+S)";
    case EB_SAVE_AS: return L"다른 이름으로 저장 (Ctrl+Shift+S)";
    case EB_CLOSE: return g.inplace.on ? L"캡처 취소 (Esc)" : L"편집 끝내기 (E)";
    default: return L"";
    }
}

static const wchar_t* EditButtonLabel(int id) {
    static const wchar_t* tools[] = { L"선택", L"사각형", L"원", L"화살표", L"선", L"펜", L"형광펜", L"글씨", L"번호", L"모자이크", L"자르기" };
    static const wchar_t* sizes[] = { L"가늘게", L"보통", L"굵게" };
    if (id >= 0 && id < annotate::kToolCount) return tools[id];
    if (id >= EB_SIZE && id < EB_SIZE + kEditSizeCount) return sizes[id - EB_SIZE];
    switch (id) {
    case EB_TURN_LEFT: return L"왼쪽";
    case EB_TURN_RIGHT: return L"오른쪽";
    case EB_UNDO: return L"뒤로";
    case EB_REDO: return L"앞으로";
    case EB_DELETE: return L"삭제";
    case EB_DRAG: return L"내보내기";
    case EB_COPY: return L"복사";
    case EB_SAVE: return L"저장";
    case EB_SAVE_AS: return L"다른이름";
    case EB_CLOSE: return L"편집 끝";
    default: return L"";
    }
}

static void DrawEditBar() {
    const bool named = NamedButtons();
    std::vector<EditButton> buttons;
    const RECT bar = LayoutEditBar(&buttons), view = g.inplace.on ? g.inplace.mon : ClientRect();
    FillBox(D2D1::RectF(static_cast<float>(bar.left), static_cast<float>(bar.top), static_cast<float>(bar.right),
        static_cast<float>(bar.bottom)), D2D1::ColorF(theme::kPanel));
    const float line = std::max(1.0f, std::round(g.dpi));
    if (g.inplace.on) {  // a free-standing box
        g.brush->SetColor(D2D1::ColorF(theme::kGold));
        g.rt->DrawRectangle(D2D1::RectF(bar.left + line / 2, bar.top + line / 2, bar.right - line / 2, bar.bottom - line / 2),
            g.brush.Get(), line);
    } else {
        FillBox(D2D1::RectF(0, bar.bottom - line, static_cast<float>(bar.right), static_cast<float>(bar.bottom)), D2D1::ColorF(theme::kGold));
    }
    RECT hot{};
    for (const auto& b : buttons) {
        const float pad = (named ? 1 : 2) * g.dpi, u = g.dpi;
        const D2D1_RECT_F box = D2D1::RectF(b.r.left + pad, b.r.top + pad, b.r.right - pad, b.r.bottom - pad);
        D2D1_RECT_F r = box;  // of the icon
        const wchar_t* label = named ? EditButtonLabel(b.id) : L"";
        if (*label) r.bottom -= 15 * u;
        const float cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
        const bool tool = b.id < annotate::kToolCount, color = b.id >= EB_COLOR && b.id < EB_COLOR + kEditColorCount;
        const bool size = b.id >= EB_SIZE && b.id < EB_SIZE + kEditSizeCount;
        const bool active = (tool && b.id == static_cast<int>(g.tool)) || (size && b.id - EB_SIZE == g.set.editSize);
        if (active || b.id == g.hotButton) {
            g.brush->SetColor(D2D1::ColorF(active ? theme::kFern : theme::kButton));
            g.rt->FillRoundedRectangle(D2D1::RoundedRect(box, 4 * u, 4 * u), g.brush.Get());
        }
        if (b.id == g.hotButton) hot = b.r;
        const bool enabled = b.id == EB_UNDO ? g.doc.CanUndo() : b.id == EB_REDO ? g.doc.CanRedo() : b.id == EB_DELETE ? ValidSelection() : true;
        const uint32_t ink = active ? theme::kPearl : enabled ? theme::kInk : theme::kDisabled;
        if (*label) DrawLabel(label, g.fontSmall.Get(), D2D1::RectF(box.left, box.bottom - 17 * u, box.right, box.bottom - 2 * u), D2D1::ColorF(ink));
        if (color) {
            const bool on = b.id - EB_COLOR == g.set.editColor;
            const float in = named ? 7.5f : 9.0f, ring = named ? 10.0f : 12.0f;
            g.brush->SetColor(D2D1::ColorF(kEditColors[b.id - EB_COLOR]));
            g.rt->FillEllipse(D2D1::Ellipse({ cx, cy }, in * u, in * u), g.brush.Get());
            g.brush->SetColor(D2D1::ColorF(on ? theme::kFern : theme::kDisabled));
            g.rt->DrawEllipse(D2D1::Ellipse({ cx, cy }, (on ? ring : in) * u, (on ? ring : in) * u), g.brush.Get(), (on ? 2 : 1) * u);
        } else if (size) {
            const float d = (3.0f + 2.5f * (b.id - EB_SIZE)) * u;
            g.brush->SetColor(D2D1::ColorF(ink));
            g.rt->FillEllipse(D2D1::Ellipse({ cx, cy }, d, d), g.brush.Get());
        } else if (tool) {  // the tools' icons are small versions of what they draw
            annotate::Item it;
            it.type = static_cast<Tool>(b.id);
            it.color = ink;
            it.size = 2 * u;
            const float k = 8 * u;
            switch (it.type) {
            case Tool::Select: break;
            case Tool::Rect: it.pts = { { cx - k, cy - k * 0.75f }, { cx + k, cy + k * 0.75f } }; break;
            case Tool::Ellipse: it.pts = { { cx - k, cy - k * 0.85f }, { cx + k, cy + k * 0.85f } }; break;
            case Tool::Arrow: it.pts = { { cx - k, cy + k * 0.7f }, { cx + k, cy - k * 0.7f } }; break;
            case Tool::Line: it.pts = { { cx - k, cy + k * 0.7f }, { cx + k, cy - k * 0.7f } }; break;
            case Tool::Pen:
                for (int i = 0; i <= 16; ++i) it.pts.push_back({ cx - k + i * k / 8, cy - std::sin(i * 0.39f) * k * 0.6f });
                break;
            case Tool::Marker: it.size = 9 * u; it.color = active ? 0xFFE040 : 0xE09000; it.pts = { { cx - k * 0.8f, cy }, { cx + k * 0.8f, cy } }; break;
            case Tool::Text: {
                it.text = L"가";
                it.size = 17 * u;
                const D2D1_SIZE_F s = annotate::TextSize(EditGfx(), it.text, it.size);
                it.pts = { { cx - s.width / 2, cy - s.height / 2 } };
                break;
            }
            case Tool::Number: it.number = 1; it.size = 19 * u; it.pts = { { cx, cy } }; break;
            case Tool::Mosaic: case Tool::Crop: break;
            }
            if (it.type == Tool::Crop) DrawLabel(L"\xE7A8", g.fontIcon.Get(), r, D2D1::ColorF(ink));
            else if (it.type == Tool::Select) DrawLabel(L"\xE8B0", g.fontIcon.Get(), r, D2D1::ColorF(ink));
            else if (it.type == Tool::Mosaic) {  // blocks in different shades
                static const uint32_t grey[] = { 0xD8CDBE, 0x5C4E42, 0xA3927F, 0x7A6A5B, 0xF8F2E8, 0x4A3D33, 0x94836F, 0x6A5B4D, 0xD8CDBE };
                const float c = std::round(5.5f * u), x0 = std::round(cx - c * 1.5f), y0 = std::round(cy - c * 1.5f);
                for (int i = 0; i < 9; ++i) {
                    const float x = x0 + (i % 3) * c, y = y0 + (i / 3) * c;
                    FillBox(D2D1::RectF(x, y, x + c, y + c), D2D1::ColorF(grey[i]));
                }
            }
            else annotate::Draw(EditGfx(), g.rt.Get(), g.brush.Get(), it);
        } else {
            const wchar_t* glyph = b.id == EB_TURN_LEFT || b.id == EB_TURN_RIGHT ? L"\xE7AD" : b.id == EB_UNDO ? L"\xE7A7" : b.id == EB_REDO ? L"\xE7A6" : b.id == EB_DELETE ? L"\xE74D" : b.id == EB_DRAG ? L"\xE72D"
                                 : b.id == EB_COPY ? L"\xE8C8" : b.id == EB_SAVE ? L"\xE74E" : b.id == EB_SAVE_AS ? L"\xE792" : L"\xE711";
            if (b.id == EB_TURN_LEFT)  // mirrored
                g.rt->SetTransform(D2D1::Matrix3x2F::Scale(-1, 1, D2D1::Point2F((r.left + r.right) / 2, 0)));
            DrawLabel(glyph, g.fontIcon.Get(), r, D2D1::ColorF(ink));
            g.rt->SetTransform(D2D1::Matrix3x2F::Identity());
        }
    }
    const std::wstring name = EditButtonName(g.hotButton);
    if (!name.empty()) {
        const float w = (name.size() * 13.0f + 20) * g.dpi;
        const float lo = static_cast<float>(view.left);
        const float x = std::clamp((hot.left + hot.right) / 2.0f - w / 2, lo, std::max(lo, view.right - w));
        const float y = bar.bottom + 30 * g.dpi <= view.bottom ? bar.bottom + 4 * g.dpi : bar.top - 30 * g.dpi;
        const D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + 26 * g.dpi);
        FillNotice(r, 4 * g.dpi);
        DrawLabel(name, g.fontCenter.Get(), r, D2D1::ColorF(theme::kInk));
    }
}

// If an unsaved capture or unsaved edits are on screen, asks whether to save it before it is replaced.
// Yes: save where the user picks (our own captures: to their file, unless cropped). No: discard.
// Returns false when the user cancelled, in which case the capture must be kept.
static bool ResolveUnsaved() {
    EndTextEdit(true);
    const bool own = ShowingOwnCapture() && !(g.tool == Tool::Crop && g.cropSet) &&
                     !CroppedSinceFile();
    if ((!g.unsaved || !g.image) && !EditsUnsaved()) return true;
    int r;
    {
        ModalScope modal;
        r = MessageBoxW(g.hwnd,
            (g.unsaved ? std::wstring(L"저장하지 않은 캡처가 있습니다.\n저장할까요? (다음 화면에서 폴더와 이름을 고릅니다)")
             : own     ? L"편집한 내용을 저장할까요?\n\n" + g.files[g.fileIndex]
                       : std::wstring(L"편집한 내용을 저장할까요? (다음 화면에서 폴더와 이름을 고릅니다)")).c_str(),
            kAppName, MB_YESNOCANCEL | MB_ICONQUESTION);
    }
    if (r == IDCANCEL) return false;
    if (r == IDYES) {
        if (!FinishInput()) return false;
        ComPtr<IWICBitmap> bmp;
        if (FAILED(ImageToSave(bmp))) {
            ShowToast(L"편집한 이미지를 만들지 못했습니다.");
            return false;
        }
        std::wstring other;
        if (!own || FAILED(SaveImageFile(bmp.Get(), g.files[g.fileIndex]))) {
            if (own) {
                ModalScope modal;
                MessageBoxW(g.hwnd, (L"저장하지 못했습니다:\n" + g.files[g.fileIndex] + L"\n\n다른 위치를 선택하세요.").c_str(),
                    kAppName, MB_OK | MB_ICONERROR);
            }
            if (!SaveWithDialog(bmp.Get(), other)) return false;  // still not saved: keep it
            if (CaptureTab()) ApplySaved(other);
        }
        g.doc.MarkSaved();  // the next turn is a step of its own
        g.turnRev = 0;
        if (own || CaptureTab()) {
            g.fileRev = g.doc.Rev();
            g.fileCrop = g.doc.CropRev();
        }
        if (g.fileIndex >= 0) FileWritten(other.empty() ? g.files[g.fileIndex] : other, g.tab);
    }
    return true;  // "no" changes nothing here: the caller drops the image
}

// ---------------------------------------------------------------------------
// Tabs (see Page)
// ---------------------------------------------------------------------------
constexpr size_t kMaxTabs = 30;  // then the oldest saved capture makes room; unsaved ones are never dropped

static bool CaptureTab() { return g.tab >= 0 && g.tabs[g.tab].capture; }

static int ViewerTab() {
    for (size_t i = 0; i < g.tabs.size(); ++i)
        if (!g.tabs[i].capture) return static_cast<int>(i);
    return -1;
}

// What is on screen, as a page (it stays on screen).
static Page LivePage() {
    Page p;
    if (g.tab >= 0) {
        p.capture = g.tabs[g.tab].capture;
        p.name = g.tabs[g.tab].name;
    }
    p.files = g.files;
    p.fileIndex = g.fileIndex;
    p.kind = g.kind;
    p.edit = g.edit;
    p.image = g.image;
    p.original = g.original;
    p.origin = g.origin;
    p.doc = g.doc;
    p.fileRev = g.fileRev;
    p.fileCrop = g.fileCrop;
    p.turnRev = g.turnRev;
    p.imageTurns = g.imageTurns;
    p.unsaved = g.unsaved;
    p.fit = g.fit;
    p.scale = g.scale;
    p.offX = g.offX;
    p.offY = g.offY;
    p.turns = g.turns;
    p.gifFrame = g.gifIndex;
    p.paused = g.gifPaused;
    if (g.engine) {
        p.paused = g.videoReady ? g.engine->IsPaused() || g.engine->IsEnded() : !g.engine->GetAutoPlay();
        p.videoPos = g.resumeAt >= 0 ? g.resumeAt : g.engine->GetCurrentTime();
        p.rangeOn = g.rangeOn;
        p.rangeA = g.rangeA;
        p.rangeB = g.rangeB;
    }
    return p;
}

// Puts the page on screen away into its tab; nothing is open afterwards. A marked crop is applied (it can be
// undone): the parts to be cut off must not get into a file when the tab is saved later.
static void StashActive() {
    EditUp(true);
    FinishInput();
    if (g.tab >= 0) g.tabs[g.tab] = LivePage();
    g.tab = -1;
    CloseMedia();
    g.files.clear();
    g.fileIndex = -1;
}

static void RestorePage(const Page& p) {
    CloseMedia();
    g.files = p.files;
    g.fileIndex = p.fileIndex;
    if (p.kind == MediaKind::Image && p.image) {
        g.kind = p.kind;
        g.image = p.image;
        g.image->GetSize(&g.imgW, &g.imgH);
        g.original = p.original;
        g.origin = p.origin;
        g.doc = p.doc;
        g.fileRev = p.fileRev;
        g.fileCrop = p.fileCrop;
        g.turnRev = p.turnRev;
        g.imageTurns = p.imageTurns;
        g.unsaved = p.unsaved;
        g.edit = p.edit;
        g.fit = p.fit;
        g.scale = p.scale;
        g.offX = p.offX;
        g.offY = p.offY;
        if (g.fit) FitView();
        else KeepInView();
    } else if (g.fileIndex >= 0) {
        LoadCurrent();
        if (g.kind == MediaKind::Video && g.engine) {  // continue where it was (loads asynchronously)
            g.resumeAt = p.videoPos;
            if (p.rangeOn) SetRange(p.rangeA, p.rangeB);
            if (p.paused) g.engine->SetAutoPlay(FALSE);
            g.turns = p.turns;
        } else if (g.kind == MediaKind::Gif && p.kind == MediaKind::Gif && p.gifFrame >= 0) {
            GifGoto(p.gifFrame);
            g.gifShownAt = GetTickCount64();
            if (p.paused != g.gifPaused) TogglePlay();
            else if (!g.gifPaused) GifScheduleNext();
            for (int i = 0; i < p.turns; ++i) Turn(1);
        }
    }
    UpdateTitle();
    Invalidate();
}

// --- The bar with the tabs: below the bar at the top, as soon as there is a capture ---
struct TabLayout {
    float w = 0;
    int first = 0, count = 0;
    bool more = false;  // not all fit: there is a button with a list
};

static float TabBarHeight() {
    if (g.fullscreen || g.inplace.on) return 0;
    for (const Page& p : g.tabs)
        if (p.capture) return std::round(30 * g.dpi);
    return 0;
}

static bool InTabBar(int y) { return y >= TopBarHeight() && y < TopBarHeight() + TabBarHeight(); }

static float TabListWidth() { return 58 * g.dpi; }

static TabLayout LayoutTabs() {
    TabLayout t;
    const int n = static_cast<int>(g.tabs.size());
    if (!n) return t;
    float room = ClientRect().right - 8 * g.dpi;
    t.count = n;
    if (room / n < 130 * g.dpi) {
        t.more = true;
        room = std::max(1.0f, room - TabListWidth());
        t.count = std::clamp(static_cast<int>(room / (130 * g.dpi)), 1, n);
        t.first = std::clamp(g.tabFirst, 0, n - t.count);
    }
    t.w = std::min(room / t.count, 200 * g.dpi);
    return t;
}

static D2D1_RECT_F TabRect(const TabLayout& t, int i) {
    const float x = 4 * g.dpi + (i - t.first) * t.w, y = TopBarHeight();
    return { std::round(x), y + std::round(3 * g.dpi), std::round(x + t.w - 2 * g.dpi), y + TabBarHeight() };
}

// Tab at the point, -2 for the button with the list, or -1.
static int TabAt(int x, int y, bool& close) {
    close = false;
    if (!InTabBar(y)) return -1;
    const TabLayout t = LayoutTabs();
    if (t.more && x >= ClientRect().right - TabListWidth()) return -2;
    for (int i = t.first; i < t.first + t.count; ++i) {
        const D2D1_RECT_F r = TabRect(t, i);
        if (x < r.left || x >= r.right) continue;
        close = x >= r.right - 24 * g.dpi;
        return i;
    }
    return -1;
}

static void ScrollToTab() {
    if (g.tab < 0) return;
    const TabLayout t = LayoutTabs();
    g.tabFirst = g.tab < t.first ? g.tab : g.tab >= t.first + t.count ? g.tab - t.count + 1 : t.first;
}

// True if the file of the tab, if any, lacks what the tab shows.
static bool TabUnsaved(int i) {
    const Page& p = g.tabs[i];
    const bool live = i == g.tab;
    const annotate::Doc& doc = live ? g.doc : p.doc;
    if (!(live ? g.image : p.image)) return false;
    return (live ? g.unsaved : p.unsaved) || doc.Dirty() || (p.capture && doc.Rev() != (live ? g.fileRev : p.fileRev));
}

static std::wstring TabName(int i) {
    const Page& p = g.tabs[i];
    const bool live = i == g.tab;
    const auto& files = live ? g.files : p.files;
    const int index = live ? g.fileIndex : p.fileIndex;
    return index >= 0 && index < static_cast<int>(files.size()) ? fs::path(files[index]).filename().wstring() : p.name;
}

static void DrawTabBar() {
    const float h = TabBarHeight(), y = TopBarHeight(), u = g.dpi, width = static_cast<float>(ClientRect().right);
    if (h <= 0) return;
    const float line = std::max(1.0f, std::round(u));
    FillBox(D2D1::RectF(0, y, width, y + h), D2D1::ColorF(theme::kButton));
    FillBox(D2D1::RectF(0, y + h - line, width, y + h), D2D1::ColorF(theme::kGold));
    const TabLayout t = LayoutTabs();
    for (int i = t.first; i < t.first + t.count; ++i) {
        const D2D1_RECT_F r = TabRect(t, i);
        const bool active = i == g.tab, hot = i == g.hotTab;
        FillBox(active ? r : D2D1::RectF(r.left, r.top, r.right, r.bottom - line),
            D2D1::ColorF(active ? theme::kPearl : hot ? theme::kButtonHot : theme::kPanel));
        if (active) FillBox(D2D1::RectF(r.left, r.top, r.right, r.top + 2 * line), D2D1::ColorF(theme::kFern));
        const float cy = (r.top + r.bottom) / 2, s = std::round(5 * u), x = std::round(r.left + 14 * u), sy = std::round(cy);
        FillBox(D2D1::RectF(x - s, sy - s, x + s, sy + s), D2D1::ColorF(TabUnsaved(i) ? theme::kUnsaved : theme::kSaved));
        std::wstring name = TabName(i);
        // "2026-12-11 23 05 03": in a narrow tab the time tells more than the date
        if (g.tabs[i].capture && t.w < 190 * u && name.size() >= 19 && name[4] == L'-' && name[7] == L'-' && name[10] == L' ') name.erase(0, 11);
        DrawLabel(name, g.fontTab.Get(), D2D1::RectF(r.left + 25 * u, r.top, std::max(r.left + 26 * u, r.right - 25 * u), r.bottom),
            D2D1::ColorF(active ? theme::kInk : theme::kInkSoft));
        if (active || hot) {
            const D2D1_RECT_F c = D2D1::RectF(r.right - 22 * u, cy - 9 * u, r.right - 4 * u, cy + 9 * u);
            if (hot && g.hotTabClose) {
                g.brush->SetColor(D2D1::ColorF(theme::kGold));
                g.rt->FillRoundedRectangle(D2D1::RoundedRect(c, 3 * u, 3 * u), g.brush.Get());
            }
            DrawLabel(L"\xE711", g.fontIconSmall.Get(), c, D2D1::ColorF(theme::kInk));
        }
    }
    if (t.more) {
        const D2D1_RECT_F r = D2D1::RectF(width - TabListWidth() + 4 * u, y + 4 * u, width - 4 * u, y + h - 4 * u);
        g.brush->SetColor(D2D1::ColorF(g.hotTab == -2 ? theme::kButtonHot : theme::kPanel));
        g.rt->FillRoundedRectangle(D2D1::RoundedRect(r, 3 * u, 3 * u), g.brush.Get());
        DrawLabel(std::to_wstring(g.tabs.size()) + L"개 ▾", g.fontUiCenter.Get(), r, D2D1::ColorF(theme::kInk));
    }
    if (g.hotTab < t.first || g.hotTab >= t.first + t.count) return;
    const std::wstring tip = g.hotTabClose ? std::wstring(L"탭 닫기 (Ctrl+W)")
        : TabName(g.hotTab) + (TabUnsaved(g.hotTab) ? L"  ·  저장 안 됨" : L"  ·  저장됨");
    ComPtr<IDWriteTextLayout> text;
    if (FAILED(g.dwrite->CreateTextLayout(tip.c_str(), static_cast<UINT32>(tip.size()), g.fontTab.Get(), width, 26 * u, &text))) return;
    DWRITE_TEXT_METRICS m{};
    text->GetMetrics(&m);
    const float w = m.width + 20 * u, x = std::clamp(TabRect(t, g.hotTab).left, 0.0f, std::max(0.0f, width - w));
    FillNotice(D2D1::RectF(x, y + h + 4 * u, x + w, y + h + 30 * u), 4 * u);
    g.brush->SetColor(D2D1::ColorF(theme::kInk));
    g.rt->DrawTextLayout({ x + 10 * u, y + h + 4 * u }, text.Get(), g.brush.Get());
}

static void TabBarHover(int x, int y) {
    bool close = false;
    const int hot = g.showHelp || g.seeking || g.dragging || g.editDrag != EditDrag::None ? -1 : TabAt(x, y, close);
    if (hot == g.hotTab && close == g.hotTabClose) return;
    g.hotTab = hot;
    g.hotTabClose = close;
    Invalidate();
    TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, g.hwnd, 0 };
    TrackMouseEvent(&tme);
}

// The bar appeared, went away or has other tabs.
static void TabsChanged() {
    g.hotTab = -1;
    ScrollToTab();
    if (g.fit) FitView();
    else if (g.imgW) KeepInView();
    LayoutVideo();
    UpdateTitle();
    Invalidate();
}

static void ActivateTab(int i) {
    if (i < 0 || i >= static_cast<int>(g.tabs.size()) || g.inplace.on) return;
    if (i != g.tab) {
        StashActive();
        g.tab = i;
        g.showHelp = false;
        g.toast.clear();  // was about the other one
        RestorePage(Page(g.tabs[i]));
    }
    TabsChanged();
}

static void StepTab(int delta) {
    const int n = static_cast<int>(g.tabs.size());
    if (!n || (n == 1 && g.tab == 0)) return;
    ActivateTab(g.tab < 0 ? (delta > 0 ? 0 : n - 1) : ((g.tab + delta) % n + n) % n);
}

// Adds an empty tab for a capture and makes it the current one; the caller fills the screen.
static void AddTab(const std::wstring& name) {
    StashActive();
    if (g.tabs.size() >= kMaxTabs)
        for (size_t i = 0; i < g.tabs.size(); ++i)
            if (g.tabs[i].capture && !TabUnsaved(static_cast<int>(i))) {
                g.tabs.erase(g.tabs.begin() + i);
                break;
            }
    Page p;
    p.capture = true;
    p.name = name;
    for (int n = 2; std::any_of(g.tabs.begin(), g.tabs.end(), [&](const Page& o) { return o.name == p.name; }); ++n)
        p.name = name + L" (" + std::to_wstring(n) + L")";
    g.tabs.push_back(std::move(p));
    g.tab = static_cast<int>(g.tabs.size()) - 1;
    g.showHelp = false;
    g.hotTab = -1;
    ScrollToTab();
}

static std::wstring CaptureName() {
    return g.inplace.on ? g.inplace.name : CaptureTab() && !g.tabs[g.tab].name.empty() ? g.tabs[g.tab].name : TimestampName();
}

// Tab `writer` has (over)written a file: a capture in another tab that was saved there has no file any more.
static void FileWritten(const std::wstring& path, int writer) {
    for (int i = 0; i < static_cast<int>(g.tabs.size()); ++i) {
        Page& p = g.tabs[i];
        const bool live = i == g.tab;
        std::vector<std::wstring>& files = live ? g.files : p.files;
        if (i == writer || !p.capture || files.empty() || _wcsicmp(files[0].c_str(), path.c_str()) != 0) continue;
        files.clear();
        (live ? g.fileIndex : p.fileIndex) = -1;
        (live ? g.unsaved : p.unsaved) = true;
    }
}

// The capture on screen is in this file now.
static void ApplySaved(const std::wstring& path) {
    FileWritten(path, g.tab);
    g.files = { path };
    g.fileIndex = 0;
    g.unsaved = false;
    g.doc.MarkSaved();
    g.turnRev = 0;
    g.fileRev = g.doc.Rev();
    g.fileCrop = g.doc.CropRev();
    g.ownCaptures.push_back(path);
}

// Asks about unsaved content first; the tab stays if the user cancels.
static void CloseTab(int i) {
    if (i < 0 || i >= static_cast<int>(g.tabs.size()) || g.inplace.on) return;
    if (i != g.tab && TabUnsaved(i)) ActivateTab(i);
    if (i == g.tab) {
        if (!ResolveUnsaved()) {
            Invalidate();
            return;
        }
        CloseMedia();
        g.files.clear();
        g.fileIndex = -1;
        g.tab = -1;
        g.tabs.erase(g.tabs.begin() + i);
        if (!g.tabs.empty()) ActivateTab(std::min(i, static_cast<int>(g.tabs.size()) - 1));
        else g.showHelp = false;
    } else {
        g.tabs.erase(g.tabs.begin() + i);
        if (g.tab > i) --g.tab;
    }
    TabsChanged();
}

static void CloseSavedTabs() {
    EndTextEdit(true);
    for (int i = static_cast<int>(g.tabs.size()) - 1; i >= 0; --i)
        if (g.tabs[i].capture && !TabUnsaved(i)) CloseTab(i);
}

// Writes a page to `path`, or if that is empty to a new file in the capture folder (else the default one).
// Returns the file, empty on failure.
static std::wstring WritePage(const Page& p, const std::wstring& path, const std::wstring& name) {
    ComPtr<IWICBitmap> bmp = p.image;
    annotate::Pixels pixels;
    if (!p.doc.Empty() && FAILED(RenderEdited(p.image.Get(), p.doc, pixels, bmp))) return {};
    if (!path.empty()) return SUCCEEDED(SaveImageFile(bmp.Get(), path)) ? path : std::wstring();
    for (const std::wstring& dir : { g.set.saveFolder, DefaultCaptureFolder() }) {
        const std::wstring file = NewPathNamed(dir, name, L".png");
        if (SUCCEEDED(SaveImageFile(bmp.Get(), file))) return file;
    }
    return {};
}

static bool AnyCaptureUnsaved() {
    for (size_t i = 0; i < g.tabs.size(); ++i)
        if (g.tabs[i].capture && TabUnsaved(static_cast<int>(i))) return true;
    return false;
}

static bool AnythingUnsaved() {
    if (g.unsaved || EditsUnsaved()) return true;
    for (size_t i = 0; i < g.tabs.size(); ++i)
        if (TabUnsaved(static_cast<int>(i))) return true;
    return false;
}

// Saves captures without a file to the capture folder, without questions. Changed ones go to their own file, or to
// a new one if they were cropped or if `quiet`: nobody was asked, so no file may be replaced; then the edits of
// other images are kept, too.
// Returns the number of files written, or -1 if something could not be saved.
static int SaveTabs(bool quiet) {
    int saved = 0;
    bool failed = !FinishInput();
    for (int i = 0; i < static_cast<int>(g.tabs.size()); ++i) {
        if (!TabUnsaved(i) || (!quiet && !g.tabs[i].capture)) continue;
        const Page p = i == g.tab ? LivePage() : g.tabs[i];
        if (quiet && !p.unsaved && !p.doc.Dirty()) continue;  // only turned
        const bool hasFile = !p.unsaved && p.fileIndex >= 0 && p.fileIndex < static_cast<int>(p.files.size());
        const bool cropped = hasFile && p.doc.CropRev() != p.fileCrop;
        std::wstring name = hasFile ? fs::path(p.files[p.fileIndex]).stem().wstring() : p.name;
        if (cropped) name = EditedName(name, true);
        std::wstring path;
        if (hasFile && !quiet && !cropped) path = WritePage(p, p.files[p.fileIndex], name);
        if (path.empty()) path = WritePage(p, {}, name);
        if (path.empty()) {
            failed = true;
            continue;
        }
        ++saved;
        FileWritten(path, i);
        if (i == g.tab) {
            if (p.capture) ApplySaved(path);
            else g.doc.MarkSaved();
        } else {
            Page& o = g.tabs[i];
            o.doc.MarkSaved();
            o.turnRev = 0;
            if (p.capture) {
                o.files = { path };
                o.fileIndex = 0;
                o.unsaved = false;
                o.fileRev = o.doc.Rev();
                o.fileCrop = o.doc.CropRev();
                g.ownCaptures.push_back(path);
            }
        }
    }
    UpdateTitle();
    Invalidate();
    return failed ? -1 : saved;
}

static void SaveAllCaptures() {
    const int n = SaveTabs(false);
    ShowToast(n < 0 ? std::wstring(L"일부 캡처를 저장하지 못했습니다. 빨간 네모가 남은 탭을 확인하세요.")
                    : std::to_wstring(n) + L"개의 캡처를 저장했습니다: " + g.set.saveFolder);
}

// Before quitting. Returns false if the user wants to stay (or something could not be saved).
static bool ResolveAll() {
    EndTextEdit(true);
    const int viewer = ViewerTab();
    if (viewer >= 0 && TabUnsaved(viewer)) {
        ActivateTab(viewer);
        if (!ResolveUnsaved()) return false;
    }
    std::vector<int> open;
    for (int i = 0; i < static_cast<int>(g.tabs.size()); ++i) {
        const Page& p = g.tabs[i];
        if (p.capture && (i == g.tab ? g.unsaved || g.doc.Dirty() : p.unsaved || p.doc.Dirty())) open.push_back(i);
    }
    if (open.empty()) return true;
    if (open.size() == 1) {
        ActivateTab(open[0]);
        return ResolveUnsaved();
    }
    int r;
    {
        ModalScope modal;
        r = MessageBoxW(g.hwnd, (L"저장하지 않은 캡처가 " + std::to_wstring(open.size()) + L"개 있습니다.\n모두 저장할까요?\n\n저장 폴더: " +
            g.set.saveFolder).c_str(), kAppName, MB_YESNOCANCEL | MB_ICONQUESTION);
    }
    if (r == IDNO) return true;
    if (r != IDYES) return false;
    if (SaveTabs(false) >= 0) return true;
    ModalScope modal;
    MessageBoxW(g.hwnd, L"일부 캡처를 저장하지 못했습니다. 빨간 네모가 남은 탭을 확인하세요.", kAppName, MB_OK | MB_ICONERROR);
    return false;
}

// The session is ending or an installer closes us: there is no time for questions, so keep unsaved captures
// by writing them to the capture folder (or the default one if that fails).
// Returns false if something could not be saved.
static bool SaveUnsavedQuietly() {
    EndTextEdit(true);
    const bool ok = SaveTabs(true) >= 0;
    if (g.inplace.on && (g.unsaved || g.doc.Dirty())) {  // not in a tab yet
        if (WritePage(LivePage(), {}, g.inplace.name).empty()) return false;
        g.unsaved = false;
        g.doc.MarkSaved();
    }
    return ok;
}

static void ShowTabList(POINT pt) {
    HMENU menu = CreatePopupMenu();
    for (int i = 0; i < static_cast<int>(g.tabs.size()); ++i)
        AppendMenuW(menu, MF_STRING | (i == g.tab ? MF_CHECKED : 0), static_cast<UINT_PTR>(i) + 1,
            (TabName(i) + (TabUnsaved(i) ? L"\t저장 안 됨" : L"\t저장됨")).c_str());
    int cmd;
    {
        ModalScope modal;
        cmd = static_cast<int>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTALIGN, pt.x, pt.y, 0, g.hwnd, nullptr));
    }
    DestroyMenu(menu);
    if (cmd) ActivateTab(cmd - 1);
}

static void ShowTabMenu(int i, POINT pt) {
    ActivateTab(i);
    const UINT image = g.kind == MediaKind::Image && g.image ? 0 : MF_GRAYED;
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | image, ID_SAVE_EDITS, L"저장\tCtrl+S");
    AppendMenuW(menu, MF_STRING | image, ID_SAVEAS, L"다른 이름으로 저장...\tCtrl+Shift+S");
    AppendMenuW(menu, MF_STRING | image, ID_COPY, L"클립보드에 복사\tCtrl+C");
    AppendMenuW(menu, MF_STRING | (g.fileIndex >= 0 ? 0 : MF_GRAYED), ID_REVEAL, L"파일이 있는 폴더 열기");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (AnyCaptureUnsaved() ? 0 : MF_GRAYED), ID_SAVE_ALL, L"저장 안 된 캡처 모두 저장");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_CLOSE_TAB, L"탭 닫기\tCtrl+W");
    AppendMenuW(menu, MF_STRING, ID_CLOSE_SAVED, L"저장된 캡처 탭 모두 닫기");
    {
        ModalScope modal;
        TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, g.hwnd, nullptr);
    }
    DestroyMenu(menu);
}

static bool TabBarDown(int x, int y) {
    if (!InTabBar(y)) return false;
    SetFocus(g.hwnd);
    bool close = false;
    const int i = TabAt(x, y, close);
    if (i == -2) {
        POINT pt{ ClientRect().right, static_cast<LONG>(TopBarHeight() + TabBarHeight()) };
        ClientToScreen(g.hwnd, &pt);
        ShowTabList(pt);
    } else if (close) {
        CloseTab(i);
    } else if (i >= 0) {
        ActivateTab(i);
    }
    return true;
}

static void HandleCaptureResult(capture::Image& img) {
    if (recorder::Active()) {
        // The window stays hidden while recording: always save to the capture folder (no prompts on top
        // of the recording) and report it when the recording ends.
        ComPtr<IWICBitmap> rb;
        std::wstring path = NewCapturePath();
        const bool made = SUCCEEDED(g.wic->CreateBitmapFromMemory(img.width, img.height, GUID_WICPixelFormat32bppPBGRA,
            img.width * 4, static_cast<UINT>(img.pixels.size() * 4), reinterpret_cast<BYTE*>(img.pixels.data()), &rb));
        bool saved = made && SUCCEEDED(SaveImageFile(rb.Get(), path));
        if (made && !saved) {  // the folder used last may be gone (USB stick, network)
            path = NewTimestampPath(DefaultCaptureFolder(), L".png");
            saved = SUCCEEDED(SaveImageFile(rb.Get(), path));
        }
        if (made && g.set.copyClipboard) CopyImageToClipboard(rb.Get());
        g.recNotes += saved ? L"\n녹화 중 캡처 저장: " + path : L"\n녹화 중 캡처를 저장하지 못했습니다: " + path;
        return;
    }
    ComPtr<IWICBitmap> bmp;
    if (FAILED(g.wic->CreateBitmapFromMemory(img.width, img.height, GUID_WICPixelFormat32bppPBGRA, img.width * 4,
            static_cast<UINT>(img.pixels.size() * 4), reinterpret_cast<BYTE*>(img.pixels.data()), &bmp))) {
        ShowToast(L"캡처 이미지를 만들지 못했습니다.");
        return;
    }
    AddTab(TimestampName());
    ShowUnsavedImage(bmp);
    std::wstring msg = std::to_wstring(img.width) + L" × " + std::to_wstring(img.height) + L" 캡처";
    if (g.set.copyClipboard && SUCCEEDED(CopyImageToClipboard(bmp.Get()))) msg += L" · 클립보드에 복사됨";
    if (g.set.autoSave) {
        std::wstring path = NewCapturePath();
        if (SUCCEEDED(SaveImageFile(bmp.Get(), path))) {
            ApplySaved(path);
            UpdateTitle();
            msg += L"\n저장: " + path;
        } else {
            msg += L"\n저장하지 못했습니다: " + path;
        }
    } else {
        msg += L" · Ctrl+S로 저장";
    }
    if (g.set.editAfterCapture && g.kind == MediaKind::Image && g.image) SetEditMode(true);
    ShowToast(msg);
}

// ---------------------------------------------------------------------------
// Editing a region capture right on the screen (see App::InPlace)
// ---------------------------------------------------------------------------
static void CloakWindow(BOOL on) { DwmSetWindowAttribute(g.hwnd, DWMWA_CLOAK, &on, sizeof(on)); }  // no flicker while it changes

static void UpdateDpi(UINT dpi) {
    g.dpi = dpi / 96.0f;
    CreateFonts();
}

// Returns false (nothing changed) if the image can't be made.
static bool InPlaceBegin(capture::Image& img, capture::Choice& choice, bool wasVisible) {
    ComPtr<IWICBitmap> bmp;
    if (FAILED(g.wic->CreateBitmapFromMemory(img.width, img.height, GUID_WICPixelFormat32bppPBGRA, img.width * 4,
            static_cast<UINT>(img.pixels.size() * 4), reinterpret_cast<BYTE*>(img.pixels.data()), &bmp)))
        return false;
    App::InPlace& ip = g.inplace;
    ip.fullscreen = g.fullscreen;
    ip.name = TimestampName();
    ip.tab = g.tab;
    CloakWindow(TRUE);
    StashActive();
    ip.wasVisible = wasVisible;
    ip.backdrop = std::move(choice.backdrop);

    if (g.fullscreen) ToggleFullscreen();
    GetWindowPlacement(g.hwnd, &ip.placement);
    WINDOWPLACEMENT normal = ip.placement;  // neither minimised nor maximised
    normal.flags = 0;
    normal.showCmd = SW_SHOWNORMAL;
    SetWindowPlacement(g.hwnd, &normal);

    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    HMONITOR mon = MonitorFromRect(&choice.area, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(mon, &mi);
    ip.area = choice.area;
    ip.mon = mi.rcMonitor;
    OffsetRect(&ip.area, -vx, -vy);
    OffsetRect(&ip.mon, -vx, -vy);
    ip.on = true;
    ShowUnsavedImage(bmp);
    g.showHelp = false;
    g.toast.clear();
    SetWindowLongW(g.hwnd, GWL_STYLE, (GetWindowLongW(g.hwnd, GWL_STYLE) & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
    SetWindowPos(g.hwnd, HWND_TOPMOST, vx, vy, GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN),
        SWP_FRAMECHANGED);
    UINT dx = 96, dy = 96;
    if (SUCCEEDED(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dx, &dy))) UpdateDpi(dx);
    g.fit = false;
    g.scale = 1.0f;
    g.offX = static_cast<float>(ip.area.left);
    g.offY = static_cast<float>(ip.area.top);
    if (g.tool == Tool::Select) g.tool = Tool::Rect;
    SetEditMode(true);
    UpdateWindow(g.hwnd);
    CloakWindow(FALSE);
    SetForegroundWindow(g.hwnd);
    SetFocus(g.hwnd);
    Invalidate();
    UpdateWindow(g.hwnd);
    DwmFlush();
    if (choice.overlay) DestroyWindow(choice.overlay);
    choice.overlay = nullptr;
    return true;
}

// Turns the window back into the viewer: showing the capture in a tab of its own if it is to be kept (with or
// without a file), else as it was before.
static void InPlaceEnd(bool keep) {
    if (!g.inplace.on) return;
    Page page;
    if (keep) {
        page = LivePage();
        page.fit = true;
    }
    App::InPlace ip = std::move(g.inplace);
    CloakWindow(TRUE);
    CloseMedia();
    g.files.clear();
    g.fileIndex = -1;
    g.toast.clear();
    g.fit = true;
    const LONG style = GetWindowLongW(g.hwnd, GWL_STYLE);
    SetWindowLongW(g.hwnd, GWL_STYLE, (style & ~WS_POPUP) | WS_OVERLAPPEDWINDOW);
    SetWindowPos(g.hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED);
    SetWindowPlacement(g.hwnd, &ip.placement);
    if (ip.fullscreen && ip.wasVisible && !IsIconic(g.hwnd)) ToggleFullscreen();
    if (!ip.wasVisible) ShowWindow(g.hwnd, SW_HIDE);
    g.inplace = App::InPlace{};  // only now: until here WM_DPICHANGED must not resize the window
    UpdateDpi(GetDpiForWindow(g.hwnd));
    UpdateWindowIcons();
    if (keep) {
        AddTab(ip.name);
        page.capture = true;
        page.name = g.tabs[g.tab].name;
        g.tabs[g.tab] = page;
        RestorePage(page);
    } else if (ip.tab >= 0) {
        ActivateTab(ip.tab);
    }
    UpdateTitle();
    Invalidate();
    CloakWindow(FALSE);
    g.capturing = false;
}

static void InPlaceSave() {
    if (!FinishInput()) return;
    ComPtr<IWICBitmap> bmp;
    if (FAILED(ImageToSave(bmp))) {
        ShowToast(L"편집한 이미지를 만들지 못했습니다.");
        return;
    }
    std::wstring path;
    if (!SaveWithDialog(bmp.Get(), path)) return;  // cancelled: keep editing
    const bool copied = g.set.copyClipboard && SUCCEEDED(CopyImageToClipboard(bmp.Get()));
    ApplySaved(path);
    InPlaceEnd(true);
    const bool balloon = !IsWindowVisible(g.hwnd) || IsIconic(g.hwnd);
    ShowToast(L"저장했습니다: " + path + (copied ? L"\n클립보드에도 복사했습니다." : L"") + (balloon ? L"\n(여기를 누르면 폴더를 엽니다)" : L""));
    if (balloon) g.balloonFile = path;
}

static void InPlaceCopy() {
    if (!FinishInput()) return;
    ComPtr<IWICBitmap> bmp;
    if (FAILED(ImageToSave(bmp)) || FAILED(CopyImageToClipboard(bmp.Get()))) {
        ShowToast(L"클립보드에 복사하지 못했습니다.");
        return;
    }
    InPlaceEnd(true);
    ShowToast(L"캡처를 클립보드에 복사했습니다. 파일로는 저장하지 않았고, 탭에 남겨 두었습니다.");
}

static void InPlaceCancel() {
    EndTextEdit(true);
    if (g.doc.Rev() != 0) {
        ModalScope modal;
        if (MessageBoxW(g.hwnd, L"편집한 내용을 버리고 캡처를 취소할까요?", kAppName, MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    }
    InPlaceEnd(false);
}

// ---------------------------------------------------------------------------
// Dragging a copy of the image out to other programs
// ---------------------------------------------------------------------------
// Empty if there is no temporary folder.
static fs::path DragFolder() {
    std::error_code ec;
    const fs::path temp = fs::temp_directory_path(ec);
    return ec || !temp.is_absolute() ? fs::path() : temp / L"BeetleView-drag";
}

// Receivers may read the file long after the drop (uploads), so copies are only removed after a day.
static void CleanDragFolder(bool all) {
    const fs::path dir = DragFolder();
    if (dir.empty()) return;
    std::error_code ec;
    const auto old = fs::file_time_type::clock::now() - std::chrono::hours(24);
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code ec2;
        const auto t = fs::last_write_time(it->path(), ec2);
        if (all || (!ec2 && t < old)) fs::remove_all(it->path(), ec2);
    }
}

// File to hand over: the one on disk if it is what the screen shows, else a PNG made for this drag.
static std::wstring FileToDrag(bool& temporary) {
    temporary = false;
    const bool onDisk = !g.unsaved && g.fileIndex >= 0 && g.fileIndex < static_cast<int>(g.files.size());
    if (onDisk && g.doc.Rev() == g.fileRev && GetFileAttributesW(g.files[g.fileIndex].c_str()) != INVALID_FILE_ATTRIBUTES)
        return g.files[g.fileIndex];
    ComPtr<IWICBitmapSource> src;
    if (!CurrentImageSource(src)) return {};
    CleanDragFolder(false);
    if (DragFolder().empty()) return {};
    temporary = true;
    // A folder of its own keeps the name clean: no " (2)".
    const fs::path dir = DragFolder() / std::to_wstring(GetTickCount64());
    std::error_code ec;
    fs::create_directories(dir, ec);
    std::wstring name = onDisk ? fs::path(g.files[g.fileIndex]).stem().wstring() : CaptureName();
    if (name.size() > 60) name.resize(60);  // the whole path must stay below MAX_PATH
    while (!name.empty() && (IS_HIGH_SURROGATE(name.back()) || name.back() == L' ' || name.back() == L'.')) name.pop_back();
    if (name.empty()) name = TimestampName();
    const std::wstring path = (dir / (name + L".png")).wstring();
    return SUCCEEDED(SaveImageFile(src.Get(), path)) ? path : std::wstring();
}

// Runs the drag while the mouse button is down. When editing on the screen, the window gets out of the way,
// and a successful drop ends the capture.
static void DragOut() {
    if (!FinishInput()) return;
    bool temporary = false;
    const std::wstring path = FileToDrag(temporary);
    const auto discard = [&] {
        std::error_code ec;
        if (temporary && !path.empty()) fs::remove_all(fs::path(path).parent_path(), ec);
    };
    PIDLIST_ABSOLUTE pidl = path.empty() ? nullptr : ILCreateFromPathW(path.c_str());
    ComPtr<IShellItem> item;
    ComPtr<IDataObject> data;
    const bool ok = pidl && SUCCEEDED(SHCreateItemFromIDList(pidl, IID_PPV_ARGS(&item))) &&
                    SUCCEEDED(item->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data)));
    ILFree(pidl);
    if (!ok) {
        discard();
        ShowToast(L"내보낼 이미지를 만들지 못했습니다.");
        return;
    }
    // Released while the file was being made: starting now would drop it at once on whatever is under the cursor.
    if (GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) >= 0) {
        discard();
        ShowToast(L"놓을 곳까지 마우스 버튼을 누른 채로 끌어 주세요.");
        return;
    }
    g.hotButton = -1;
    DWORD effect = DROPEFFECT_NONE;
    HRESULT hr;
    {
        ModalScope modal;
        DragAcceptFiles(g.hwnd, FALSE);  // dropping it back on ourselves means "never mind"
        if (g.inplace.on) ShowWindow(g.hwnd, SW_HIDE);
        hr = SHDoDragDrop(g.hwnd, data.Get(), nullptr, DROPEFFECT_COPY, &effect);
        DragAcceptFiles(g.hwnd, TRUE);
    }
    // Releasing where nothing takes it also returns DRAGDROP_S_DROP, but without an effect.
    const bool dropped = hr == DRAGDROP_S_DROP && effect != DROPEFFECT_NONE;
    if (!dropped) discard();
    if (g.inplace.on) {
        if (dropped) {
            InPlaceEnd(true);
        } else {
            ShowWindow(g.hwnd, SW_SHOW);
            SetForegroundWindow(g.hwnd);
            SetFocus(g.hwnd);
        }
    }
    if (dropped) ShowToast(L"이미지 사본을 보냈습니다: " + fs::path(path).filename().wstring());
    Invalidate();
}

// True if the whole image is in view: there is nothing to move, so dragging it takes a copy out.
static bool ImageFullyVisible() {
    const RECT rc = ClientRect();
    return g.offX >= -0.5f && g.offY >= TopInset() - 0.5f && g.offX + g.imgW * g.scale <= rc.right + 0.5f &&
           g.offY + g.imgH * g.scale <= rc.bottom - (HasMediaBar() ? BarHeight() : 0.0f) + 0.5f;
}

static void DrawInPlaceBackdrop() {
    if (g.inplace.bitmap) g.rt->DrawBitmap(g.inplace.bitmap.Get());
    const RECT &a = g.inplace.area, &m = g.inplace.mon;
    const float t = std::round(2 * g.dpi);
    FillBox(D2D1::RectF(a.left - t, a.top - t, a.right + t, a.bottom + t), D2D1::ColorF(0xEB3C3C));
    const float w = 620 * g.dpi, x = (m.left + m.right - w) / 2, y = m.top + 16 * g.dpi;
    const D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + 30 * g.dpi);
    if (a.top < r.bottom + 4 * g.dpi) return;  // would cover the capture
    FillNotice(r, 4 * g.dpi);
    DrawLabel(L"영역 위에 그리세요   ·   Ctrl+Z / Ctrl+Y: 뒤로 / 앞으로   ·   Ctrl+S: 저장   ·   Ctrl+C: 복사   ·   Esc: 취소",
        g.fontUiCenter.Get(), r, D2D1::ColorF(theme::kInk));
}

static void BeginRecording(const RECT& area, bool gif, bool restore);

static void DoCapture(capture::Mode mode, bool repeat) {
    if (g.capturing) return;
    if (repeat && !g.lastCap.valid) {
        ShowToast(L"반복할 이전 캡처가 없습니다.");
        return;
    }
    g.capturing = true;
    const bool wasVisible = IsWindowVisible(g.hwnd) != FALSE, wasShown = wasVisible && !IsIconic(g.hwnd);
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
    // Not while recording (the editor would be recorded) or when captures are saved right away.
    opt.editInPlace = !recorder::Active() && g.set.editAfterCapture && g.set.editOnScreen && !g.set.autoSave;
    capture::Image img;
    capture::Choice choice;
    bool ok = repeat ? capture::Repeat(g.lastCap, opt, img) : capture::Run(mode, opt, img, g.lastCap, &choice);
    if (ok && choice.action != capture::Action::Image) {
        g.capturing = false;
        BeginRecording(choice.area, choice.action == capture::Action::Gif, hide);
        return;
    }

    if (ok && choice.overlay) {
        if (InPlaceBegin(img, choice, wasVisible)) return;  // `capturing` stays set until the editing ends
        if (choice.overlay) DestroyWindow(choice.overlay);
        if (hide) ShowWindow(g.hwnd, SW_SHOW);
        ShowToast(L"캡처 이미지를 만들지 못했습니다.");
        g.capturing = false;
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
    ro.systemSound = g.set.recSound;
    ro.microphone = g.set.recMic;
    ro.stopAfter = g.set.recLimit;
    g.recStarted = ro;
    const int w = area.right - area.left, h = area.bottom - area.top;
    if (w < 16 || h < 16) return fail(L"녹화 영역이 너무 작습니다 (최소 16 × 16).");
    if (!gif && !recorder::Mp4SizeOk(w, h))
        return fail(L"MP4는 한 변 4096 이하, 전체 4096 × 2304 픽셀 이하만 녹화할 수 있습니다. 영역을 줄이거나 GIF로 바꾸세요.");

    std::wstring path = NewTimestampPath(g.set.recordFolder, gif ? L".gif" : L".mp4");
    if (!recorder::Begin(area, ro, path, g.hwnd, WM_APP_REC_DONE)) return fail(L"녹화를 시작하지 못했습니다.");
    // Hidden for the recording: its sound would be recorded with nothing to see and no way to stop it.
    if (g.kind == MediaKind::Video && g.engine && !g.engine->IsPaused() && !IsWindowVisible(g.hwnd)) g.engine->Pause();
}

// The recorder posted WM_APP_REC_DONE: collect the result and show the recording.
static void OnRecordingDone() {
    recorder::Result r;
    if (!recorder::Finish(r)) return;
    RestoreAfterRecording();
    // Keep what was switched in the control bar (the options menu may have changed the settings, too).
    if (r.opt.countdown != g.recStarted.countdown) g.set.recCountdown = r.opt.countdown;
    if (r.opt.systemSound != g.recStarted.systemSound) g.set.recSound = r.opt.systemSound;
    if (r.opt.microphone != g.recStarted.microphone) g.set.recMic = r.opt.microphone;
    SaveSettings();
    if (r.noSound) g.recNotes += L"\n(이 PC에서 소리를 압축하지 못해 영상만 녹화했습니다)";
    if (r.systemFailed) g.recNotes += L"\n(PC 소리를 녹음하지 못했습니다: 소리 출력 장치를 확인하세요)";
    if (r.microphoneFailed) g.recNotes += L"\n(마이크를 사용할 수 없었습니다: 연결과 Windows 설정 → 개인 정보 → 마이크를 확인하세요)";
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
// `part` shows only one of the menus of the top bar, with the options that belong to it.
enum class MenuPart { All, File, Capture, Record };
static void ShowContextMenu(POINT pt, bool tray = false, MenuPart part = MenuPart::All) {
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
    AppendMenuW(recOpt, MF_SEPARATOR, 0, nullptr);
    const UINT noSound = g.set.recGif ? MF_GRAYED : 0;  // a GIF has none
    AppendMenuW(recOpt, MF_STRING | noSound | (g.set.recSound ? MF_CHECKED : 0), ID_REC_SOUND, L"PC 소리 녹음");
    AppendMenuW(recOpt, MF_STRING | noSound | (g.set.recMic ? MF_CHECKED : 0), ID_REC_MIC, L"마이크 녹음");
    AppendMenuW(recOpt, MF_SEPARATOR, 0, nullptr);
    HMENU limit = CreatePopupMenu();
    bool listed = g.set.recLimit == 0;
    AppendMenuW(limit, MF_STRING | (listed ? MF_CHECKED : 0), ID_REC_LIMIT_OFF, L"자동 종료 안 함");
    for (int i = 0; i < static_cast<int>(ARRAYSIZE(kLimits)); ++i) {
        const bool cur = g.set.recLimit == kLimits[i];
        listed = listed || cur;
        AppendMenuW(limit, MF_STRING | (cur ? MF_CHECKED : 0), ID_LIMIT_BASE + i, (duration::Format(kLimits[i]) + L" 녹화 후 종료").c_str());
    }
    AppendMenuW(limit, MF_STRING | (listed ? 0 : MF_CHECKED), ID_REC_LIMIT_ASK,
        listed ? L"직접 입력 (예: 1h20m30s)..." : (L"직접 입력: " + duration::Short(g.set.recLimit) + L"...").c_str());
    AppendMenuW(recOpt, MF_POPUP, reinterpret_cast<UINT_PTR>(limit),
        g.set.recLimit ? (L"녹화 타이머 (" + duration::Short(g.set.recLimit) + L")").c_str() : L"녹화 타이머 (꺼짐)");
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
    if (WindowsTakesPrtSc()) {
        AppendMenuW(cap, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(cap, MF_STRING, ID_PRTSC_SETTINGS, L"PrtSc 키를 Windows 캡처 도구가 사용 중 · 해결 방법...");
    }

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
    AppendMenuW(opt, MF_STRING | (g.set.autoSave ? MF_CHECKED : 0), ID_OPT_AUTOSAVE, L"묻지 않고 저장 폴더에 자동 저장");
    AppendMenuW(opt, MF_STRING | (g.set.copyClipboard ? MF_CHECKED : 0), ID_OPT_CLIPBOARD, L"클립보드에 자동 복사");
    AppendMenuW(opt, MF_STRING | (g.set.editAfterCapture ? MF_CHECKED : 0), ID_OPT_EDIT, L"캡처 후 바로 편집");
    AppendMenuW(opt, MF_STRING | (g.set.editOnScreen ? MF_CHECKED : 0) | (g.set.editAfterCapture && !g.set.autoSave ? 0 : MF_GRAYED),
        ID_OPT_ONSCREEN, L"영역 캡처는 창 대신 화면 위에서 편집");
    AppendMenuW(opt, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(opt, MF_STRING, ID_OPEN_FOLDER, L"저장 폴더 열기");
    AppendMenuW(opt, MF_STRING, ID_CHANGE_FOLDER, L"저장 폴더 변경...");

    HMENU prog = CreatePopupMenu();
    AppendMenuW(prog, MF_STRING | (g.set.trayOnClose ? MF_CHECKED : 0), ID_OPT_TRAY_CLOSE, L"창을 닫으면 트레이에 남기기");
    AppendMenuW(prog, MF_STRING | (AutostartEnabled() ? MF_CHECKED : 0), ID_OPT_AUTOSTART, L"Windows 시작 시 자동 실행");
    AppendMenuW(prog, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(prog, MF_STRING, ID_DEFAULT_APP, L"이미지 · GIF · 동영상 기본 앱으로 설정...");
    AppendMenuW(prog, MF_STRING | (RegisteredCommand().empty() ? MF_GRAYED : 0), ID_UNREGISTER_TYPES, L"파일 형식 등록 해제");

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
    const auto show = [&pt](HMENU m) {
        ModalScope modal;
        TrackPopupMenu(m, TPM_RIGHTBUTTON, pt.x, pt.y, 0, g.hwnd, nullptr);
    };
    if (part != MenuPart::All) {
        if (part == MenuPart::File) {
            AppendMenuW(menu, MF_STRING, ID_OPEN, L"열기...\tCtrl+O");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING | (g.kind == MediaKind::Image ? imageFlag : MF_GRAYED), ID_SAVE_EDITS, L"저장\tCtrl+S");
            AppendMenuW(menu, MF_STRING | imageFlag, ID_SAVEAS, L"다른 이름으로 저장...\tCtrl+Shift+S");
            AppendMenuW(menu, MF_STRING | (AnyCaptureUnsaved() ? 0 : MF_GRAYED), ID_SAVE_ALL, L"저장 안 된 캡처 모두 저장");
            AppendMenuW(menu, MF_STRING | imageFlag, ID_COPY, L"클립보드에 복사\tCtrl+C");
            AppendMenuW(menu, MF_STRING | (g.fileIndex >= 0 ? 0 : MF_GRAYED), ID_REVEAL, L"파일이 있는 폴더 열기");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING | (g.tab >= 0 ? 0 : MF_GRAYED), ID_CLOSE_TAB, L"탭 닫기\tCtrl+W");
            AppendMenuW(menu, MF_STRING, ID_CLOSE_SAVED, L"저장된 캡처 탭 모두 닫기");
            AppendMenuW(menu, MF_STRING, ID_HOME, L"처음 화면\tCtrl+N");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, ID_EXIT, L"종료");
        } else if (part == MenuPart::Capture) {
            AppendMenuW(cap, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(cap, MF_POPUP, reinterpret_cast<UINT_PTR>(opt), L"캡처 옵션");
        } else {
            AppendMenuW(rec, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(rec, MF_POPUP, reinterpret_cast<UINT_PTR>(recOpt), L"녹화 옵션");
        }
        show(part == MenuPart::File ? menu : part == MenuPart::Capture ? cap : rec);
        if (part != MenuPart::Capture) DestroyMenu(opt);  // attached to nothing
        if (part != MenuPart::Record) DestroyMenu(recOpt);
        for (HMENU m : { cap, rec, prog, menu }) DestroyMenu(m);
        return;
    }
    AppendMenuW(menu, MF_STRING, ID_OPEN, L"열기...\tCtrl+O");
    AppendMenuW(menu, MF_STRING | (g.kind == MediaKind::None ? MF_GRAYED : 0), ID_HOME, L"처음 화면\tCtrl+N");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(cap), L"화면 캡처");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(opt), L"캡처 옵션");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(rec), recActive ? L"화면 녹화 (녹화 중)" : L"화면 녹화");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(recOpt), L"녹화 옵션");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (g.edit ? MF_CHECKED : 0) | (g.kind == MediaKind::Image ? imageFlag : MF_GRAYED), ID_EDIT,
        L"이미지 편집 (도형 · 글씨 · 모자이크 · 자르기)\tE");
    AppendMenuW(menu, MF_STRING | (CanTurn() ? 0 : MF_GRAYED), ID_ROTATE_RIGHT, L"오른쪽으로 회전\tR");
    AppendMenuW(menu, MF_STRING | (CanTurn() ? 0 : MF_GRAYED), ID_ROTATE_LEFT, L"왼쪽으로 회전\tShift+R");
    if (g.kind == MediaKind::Video) {
        const UINT on = VideoLength() > 0 ? 0 : MF_GRAYED;
        AppendMenuW(menu, MF_STRING | on | (g.rangeOn ? MF_CHECKED : 0), ID_RANGE, L"구간 반복\tL");
        AppendMenuW(menu, MF_STRING | on, ID_RANGE_START, L"현재 위치를 구간 시작으로\t[");
        AppendMenuW(menu, MF_STRING | on, ID_RANGE_END, L"현재 위치를 구간 끝으로\t]");
        AppendMenuW(menu, MF_STRING | (g.trimJob ? MF_GRAYED : on), ID_SAVE_RANGE,
            g.rangeOn || !g.turns ? L"구간을 새 파일로 저장...\tCtrl+S" : L"회전한 영상을 새 파일로 저장...\tCtrl+S");
    }
    AppendMenuW(menu, MF_STRING | imageFlag, ID_COPY, L"클립보드에 복사\tCtrl+C");
    if (g.kind == MediaKind::Image) AppendMenuW(menu, MF_STRING | imageFlag, ID_SAVE_EDITS, L"저장\tCtrl+S");
    AppendMenuW(menu, MF_STRING | imageFlag, ID_SAVEAS, L"다른 이름으로 저장...\tCtrl+Shift+S");
    AppendMenuW(menu, MF_STRING | (g.fileIndex >= 0 ? 0 : MF_GRAYED), ID_REVEAL, L"파일이 있는 폴더 열기");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (g.fullscreen ? MF_CHECKED : 0), ID_FULLSCREEN, L"전체 화면\tF");
    AppendMenuW(menu, MF_STRING, ID_HELP, L"도움말\tF1");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(prog), L"프로그램 설정");
    AppendMenuW(menu, MF_STRING, ID_ABOUT, L"BeetleView 정보");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_EXIT, L"종료");

    show(menu);
    DestroyMenu(menu);  // also destroys the submenus
}

static void ToggleFullscreen();

// Brings the window back from the tray / minimised state.
static void ShowMainWindow() {
    ShowWindow(g.hwnd, IsIconic(g.hwnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g.hwnd);
    if (g.toast.empty()) HintPrtSc();
}

// Hides the window to the tray (close button). Playback stops so nothing keeps making sound.
static void HideToTray() {
    if (g.rangeDrag) {
        g.rangeWasPlaying = false;
        RangeUp(false);
        ReleaseCapture();
    }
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

// Ctrl+N: close the current file and go back to the start screen. Captures stay in their tabs.
static void GoHome() {
    if (CaptureTab()) {
        StashActive();
    } else if (g.tab >= 0) {
        if (!ResolveUnsaved()) return;
        CloseMedia();
        g.tabs.erase(g.tabs.begin() + g.tab);
        g.tab = -1;
    }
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

// Opens the file's folder in Explorer with the file selected.
static void RevealFile(const std::wstring& path) {
    PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(path.c_str());
    if (!pidl || FAILED(SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0))) ShowToast(L"파일을 찾지 못했습니다: " + path);
    ILFree(pidl);
}

static void OnCommand(UINT id) {
    if (id >= ID_LIMIT_BASE && id < ID_LIMIT_BASE + ARRAYSIZE(kLimits)) {
        g.set.recLimit = kLimits[id - ID_LIMIT_BASE];
        SaveSettings();
        return;
    }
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
    case ID_REC_SOUND: g.set.recSound = !g.set.recSound; SaveSettings(); break;
    case ID_REC_MIC: g.set.recMic = !g.set.recMic; SaveSettings(); break;
    case ID_REC_LIMIT_OFF: g.set.recLimit = 0; SaveSettings(); break;
    case ID_REC_LIMIT_ASK: {
        POINT pt{};
        GetCursorPos(&pt);
        duration::Ask({ pt.x, pt.y, pt.x + 1, pt.y + 1 }, g.set.recLimit, nullptr, [](int sec) {
            if (!sec) return;
            g.set.recLimit = sec;
            SaveSettings();
            ShowToast(L"다음 녹화부터 " + duration::Format(sec) + L" 뒤에 자동으로 끝납니다.");
        });
        break;
    }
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
    case ID_SAVE_EDITS: SaveEdits(); break;
    case ID_REVEAL: if (g.fileIndex >= 0) RevealFile(g.files[g.fileIndex]); break;
    case ID_EDIT: SetEditMode(!g.edit); break;
    case ID_SAVE_ALL: SaveAllCaptures(); break;
    case ID_CLOSE_TAB: CloseTab(g.tab); break;
    case ID_CLOSE_SAVED: CloseSavedTabs(); break;
    case ID_OPT_ONSCREEN: g.set.editOnScreen = !g.set.editOnScreen; SaveSettings(); break;
    case ID_PRTSC_SETTINGS: OpenPrtScSettings(); break;
    case ID_OPT_EDIT: g.set.editAfterCapture = !g.set.editAfterCapture; SaveSettings(); break;
    case ID_RANGE: ToggleRange(); break;
    case ID_RANGE_START: SetRangeHere(true); break;
    case ID_RANGE_END: SetRangeHere(false); break;
    case ID_SAVE_RANGE: SaveRange(); break;
    case ID_ROTATE_LEFT: Turn(-1); break;
    case ID_ROTATE_RIGHT: Turn(1); break;
    case ID_FULLSCREEN: ToggleFullscreen(); break;
    case ID_HELP: ShowHelp(!g.showHelp); break;
    case ID_HOME: GoHome(); break;
    case ID_ABOUT: ShowAbout(); break;
    case ID_TRAY_SHOW: ShowMainWindow(); break;
    case ID_EXIT:
        PostMessageW(g.hwnd, WM_CLOSE, 0, 0);
        break;
    case ID_OPT_TRAY_CLOSE: g.set.trayOnClose = !g.set.trayOnClose; SaveSettings(); break;
    case ID_DEFAULT_APP: ChooseDefaultApp(); break;
    case ID_UNREGISTER_TYPES:
        UnregisterFileTypes();
        ShowToast(L"파일 형식 등록을 해제했습니다. BeetleView로 열리던 파일은 다음에 열 때 Windows가 앱을 다시 묻습니다.");
        break;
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
    UpdateVideoNotice();
    PAINTSTRUCT ps;
    BeginPaint(g.hwnd, &ps);
    if (SUCCEEDED(CreateDeviceResources())) {
        g.rt->BeginDraw();
        g.rt->SetTransform(D2D1::Matrix3x2F::Identity());
        g.rt->Clear(g.kind == MediaKind::Video ? D2D1::ColorF(0x000000) : D2D1::ColorF(theme::kBack));
        RECT rc = ClientRect();
        D2D1_RECT_F full = D2D1::RectF(0, 0, static_cast<float>(rc.right), static_cast<float>(rc.bottom));

        if (!g.errorText.empty()) {
            DrawLabel(g.errorText, g.fontCenter.Get(), full, D2D1::ColorF(g.kind == MediaKind::Video ? 0xFF9A8A : theme::kError));
        } else if (g.kind == MediaKind::Image || g.kind == MediaKind::Gif) {
            EnsureBitmap();
            if (g.inplace.on) DrawInPlaceBackdrop();
            DrawImage();
            DrawAnnotations();
            DrawCrop();
            if (g.edit) DrawEditBar();
            if (g.kind == MediaKind::Gif) DrawMediaBar();
        } else if (g.kind == MediaKind::Video) {
            if (g.videoReady && g.engine && !g.engine->HasVideo()) {
                D2D1_RECT_F area = full;
                area.top += TopInset();
                area.bottom -= BarHeight();
                DrawLabel(L"영상 트랙이 없습니다 (오디오만 재생 중)", g.fontCenter.Get(), area, D2D1::ColorF(0xAAAAAA));
            } else if (!g.videoReady) {
                D2D1_RECT_F area = full;
                area.top += TopInset();
                area.bottom -= BarHeight();
                DrawLabel(L"불러오는 중...", g.fontCenter.Get(), area, D2D1::ColorF(0x888888));
            }
            DrawMediaBar();
        } else {
            DrawWelcome();
        }
        DrawTopBar();
        DrawTabBar();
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

// A click in the bar at the top, or anywhere while the help is open. Returns false if it was neither.
static bool TopBarDown(int x, int y, bool dbl) {
    if (dbl && g.topPressed) return true;  // the first click did it
    g.topPressed = g.showHelp || InTopBar(y);
    if (!g.topPressed) return false;
    const int b = TopButtonAt(x, y);
    EndTextEdit(true);
    SetFocus(g.hwnd);
    if (g.showHelp) {
        g.helpClickAt = GetTickCount64();
        ShowHelp(false);
    } else if (b == TB_HELP) {
        ShowHelp(true);
    } else if (b == TB_ABOUT) {
        PostMessageW(g.hwnd, WM_COMMAND, ID_ABOUT, 0);
    } else if (b >= 0) {
        const RECT r = TopButtonRect(b);
        POINT pt{ r.left, r.bottom };
        ClientToScreen(g.hwnd, &pt);
        ShowContextMenu(pt, false, b == TB_FILE ? MenuPart::File : b == TB_CAPTURE ? MenuPart::Capture : b == TB_RECORD ? MenuPart::Record : MenuPart::All);
    }
    return true;
}

static void TopBarHover(int x, int y) {
    const int hot = g.seeking || g.dragging || g.editDrag != EditDrag::None ? -1 : TopButtonAt(x, y);
    if (hot == g.hotTop) return;
    g.hotTop = hot;
    Invalidate();
    TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, g.hwnd, 0 };
    TrackMouseEvent(&tme);
}

static bool InTurnButton(int x) { return x >= ClientRect().right - BarHeight(); }
static bool InRangeButton(int x) {
    return g.kind == MediaKind::Video && !InTurnButton(x) && x >= ClientRect().right - 2 * BarHeight();
}

static bool InTrimButton(int x) {
    return g.kind == MediaKind::Video && !InTurnButton(x) && !InRangeButton(x) && x >= ClientRect().right - 3 * BarHeight();
}

static void OnKey(WPARAM vk) {
    if (EditKey(vk)) return;
    bool ctrl = GetKeyState(VK_CONTROL) < 0;
    if (g.inplace.on) {  // none of the viewer's keys
        if (ctrl && vk == 'C') InPlaceCopy();
        return;
    }
    if (g.rangeDrag) {  // nothing else in the middle of a drag
        if (vk == VK_ESCAPE) {
            RangeUp(false);
            ReleaseCapture();
        }
        return;
    }
    bool video = g.kind == MediaKind::Video;
    RECT rc = ClientRect();
    switch (vk) {
    case 'O': if (ctrl) ShowOpenDialog(); break;
    case 'C': if (ctrl) CopyCurrentImage(); break;
    case 'S':
        if (ctrl && GetKeyState(VK_SHIFT) >= 0 && OwnCaptureOutdated()) SaveEdits();  // edited, then left edit mode
        else if (ctrl) SaveAsDialog();
        break;
    case 'E': SetEditMode(!g.edit); break;
    case VK_TAB: StepTab(GetKeyState(VK_SHIFT) < 0 ? -1 : 1); break;
    case 'W': case VK_F4: if (ctrl) CloseTab(g.tab); break;
    case 'N': if (ctrl) GoHome(); break;
    case 'R':
        if (ctrl) ToggleRecording();
        else Turn(GetKeyState(VK_SHIFT) < 0 ? -1 : 1);
        break;
    case 'L': if (video) ToggleRange(); break;
    case VK_OEM_4: if (video) SetRangeHere(true); break;   // [
    case VK_OEM_6: if (video) SetRangeHere(false); break;  // ]
    case VK_LEFT: if (video) SeekBy(-5); else Navigate(-1); break;
    case VK_RIGHT: if (video) SeekBy(5); else Navigate(1); break;
    case VK_PRIOR: case VK_BACK: Navigate(-1); break;
    case VK_NEXT: Navigate(1); break;
    case VK_HOME: NavigateTo(0); break;
    case VK_END: NavigateTo(INT_MAX); break;
    case VK_SPACE: TogglePlay(); break;
    case VK_UP: if (video) { g.volume = std::min(1.0, g.volume + 0.05); g.muted = false; ApplyVolume(); Invalidate(); } break;
    case VK_DOWN: if (video) { g.volume = std::max(0.0, g.volume - 0.05); ApplyVolume(); Invalidate(); } break;
    case 'M': g.muted = !g.muted; ApplyVolume(); Invalidate(); break;
    case 'F': case VK_F11: case VK_RETURN: ToggleFullscreen(); break;
    case VK_ESCAPE:
        if (g.showHelp) ShowHelp(false);
        else if (g.fullscreen) ToggleFullscreen();
        break;
    case VK_F1: case 'H': ShowHelp(!g.showHelp); break;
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
    static bool pressed = false;
    switch (msg) {
    case WM_LBUTTONDOWN: pressed = true; return 0;
    case WM_LBUTTONUP:  // not if the press was on the help that covered the video
        if (pressed) PostMessageW(GetParent(hwnd), WM_APP_VIDEO_CLICK, 0, 0);
        pressed = false;
        return 0;
    case WM_LBUTTONDBLCLK:
        pressed = true;
        PostMessageW(GetParent(hwnd), WM_APP_VIDEO_DBLCLK, 0, 0);
        return 0;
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
        ScrollToTab();
        if (g.fit) FitView();
        LayoutTextEdit();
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
        if (g.inplace.on) return 0;  // covers all monitors; uses the DPI of the one with the capture
        g.dpi = HIWORD(wParam) / 96.0f;
        CreateFonts();
        UpdateWindowIcons();
        auto* r = reinterpret_cast<RECT*>(lParam);
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (msg == WM_SYSKEYDOWN && wParam != VK_RETURN) break;
        if (msg == WM_SYSKEYDOWN && wParam == VK_RETURN) {
            if (!g.inplace.on) ToggleFullscreen();
            return 0;
        }  // Alt+Enter
        OnKey(wParam);
        return 0;
    case WM_MOUSEWHEEL: {
        if (g.editDrag != EditDrag::None || g.inplace.on) return 0;
        EndTextEdit(true);
        int delta = GET_WHEEL_DELTA_WPARAM(wParam);
        POINT at{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ScreenToClient(hwnd, &at);
        if (InTabBar(at.y)) {
            g.tabFirst = LayoutTabs().first + (delta > 0 ? -1 : 1);
            Invalidate();
            return 0;
        }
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
        if (TopBarDown(x, y, false) || TabBarDown(x, y) || EditDown(x, y, false)) return 0;
        SetFocus(hwnd);
        if (InMediaBar(y)) {
            if (const int part = RangeHit(x, y)) {
                RangeDown(x, part);
            } else if (InRangeButton(x)) {
                ToggleRange();
            } else if (InTrimButton(x)) {
                SaveRange();
            } else if (x < BarHeight()) {
                TogglePlay();
            } else if (InTurnButton(x)) {
                Turn(1);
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
            const D2D1_POINT_2F p = ToImage(x, y, false);
            g.dragOutReady = !g.edit && g.errorText.empty() && ImageFullyVisible() && p.x >= 0 && p.y >= 0 && p.x < g.imgW && p.y < g.imgH;
            SetCapture(hwnd);
        }
        return 0;
    }
    case WM_MBUTTONDOWN: {
        bool close = false;
        const int i = g.showHelp || g.editDrag != EditDrag::None ? -1 : TabAt(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), close);
        if (i >= 0) CloseTab(i);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (g.hotButton >= 0 || g.hotTop >= 0 || g.hotTab != -1) {
            g.hotButton = g.hotTop = g.hotTab = -1;
            Invalidate();
        }
        return 0;
    case WM_SETCURSOR:
        if (g.rangeOn && LOWORD(lParam) == HTCLIENT && reinterpret_cast<HWND>(wParam) == hwnd) {
            POINT p{};
            GetCursorPos(&p);
            ScreenToClient(hwnd, &p);
            const int part = g.rangeDrag ? g.rangeDrag : RangeHit(p.x, p.y);
            if (part) {
                SetCursor(LoadCursorW(nullptr, part == RANGE_ALL ? IDC_SIZEALL : IDC_SIZEWE));
                return TRUE;
            }
        }
        if (g.edit && LOWORD(lParam) == HTCLIENT && reinterpret_cast<HWND>(wParam) == hwnd) {
            POINT p{};
            GetCursorPos(&p);
            ScreenToClient(hwnd, &p);
            SetCursor(EditCursor(p.x, p.y));
            return TRUE;
        }
        break;
    case WM_CTLCOLOREDIT:
        if (reinterpret_cast<HWND>(lParam) == g.textEdit) {  // dark text on white, light text on dark
            const uint32_t c = g.textDraft.color;
            const bool light = ((c >> 16) & 255) * 3 + ((c >> 8) & 255) * 6 + (c & 255) > 1600;
            HDC dc = reinterpret_cast<HDC>(wParam);
            SetTextColor(dc, RGB((c >> 16) & 255, (c >> 8) & 255, c & 255));
            SetBkColor(dc, light ? RGB(48, 48, 48) : RGB(255, 255, 255));
            SetDCBrushColor(dc, light ? RGB(48, 48, 48) : RGB(255, 255, 255));
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }
        break;
    case WM_APP_TEXT_END:
        if (g.textEdit && reinterpret_cast<HWND>(lParam) == g.textEdit) EndTextEdit(wParam != 0);
        return 0;
    case WM_MOUSEMOVE:
        TopBarHover(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        TabBarHover(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        if (EditMove(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam))) return 0;
        if (g.rangeDrag) {
            RangeMove(GET_X_LPARAM(lParam));
        } else if (g.seeking) {
            SeekToX(GET_X_LPARAM(lParam));
        } else if (g.dragging && g.dragOutReady) {
            if (std::abs(GET_X_LPARAM(lParam) - g.dragStart.x) > GetSystemMetrics(SM_CXDRAG) ||
                std::abs(GET_Y_LPARAM(lParam) - g.dragStart.y) > GetSystemMetrics(SM_CYDRAG)) {
                ReleaseCapture();  // also ends `dragging`
                DragOut();
            }
        } else if (g.dragging) {
            g.offX = g.dragOffX + (GET_X_LPARAM(lParam) - g.dragStart.x);
            g.offY = g.dragOffY + (GET_Y_LPARAM(lParam) - g.dragStart.y);
            g.fit = false;
            Invalidate();
        }
        return 0;
    case WM_LBUTTONUP:
    case WM_CAPTURECHANGED:
        if (g.editDrag != EditDrag::None) {
            EditUp(true);
            if (msg == WM_LBUTTONUP) ReleaseCapture();
            return 0;
        }
        if (g.rangeDrag) {
            RangeUp(true);
            if (msg == WM_LBUTTONUP) ReleaseCapture();
            return 0;
        }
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
        if (TopBarDown(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), true) || TabBarDown(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam))) return 0;
        if (g.edit) {
            EditDown(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), true);
            return 0;
        }
        if (!InMediaBar(GET_Y_LPARAM(lParam))) ToggleFullscreen();
        else if (InTurnButton(GET_X_LPARAM(lParam))) Turn(1);
        else if (const int part = RangeHit(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam))) RangeDown(GET_X_LPARAM(lParam), part);
        else if (InRangeButton(GET_X_LPARAM(lParam))) ToggleRange();
        return 0;
    case WM_APP_VIDEO_CLICK:
        if (GetTickCount64() - g.helpClickAt < GetDoubleClickTime()) return 0;  // second half of a double click on the help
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
            g.pendingOpen = p;
            PostMessageW(hwnd, WM_APP_OPEN_PENDING, 0, 0);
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
        } else if (wParam == TIMER_OPEN) {
            KillTimer(hwnd, TIMER_OPEN);
            PostMessageW(hwnd, WM_APP_OPEN_PENDING, 0, 0);
        } else if (wParam == TIMER_CLOSE) {
            if (g.modal > 0 || g.capturing) return 0;
            KillTimer(hwnd, TIMER_CLOSE);
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        } else if (wParam == TIMER_TRIM) {
            OnTrimTimer();
        } else if (wParam == TIMER_RANGE) {
            OnRangeTimer();
        } else if (wParam == TIMER_TOAST) {
            KillTimer(hwnd, TIMER_TOAST);
            g.toast.clear();
            Invalidate();
        }
        return 0;
    case WM_HOTKEY: {
        const int id = hotkeys::IdOf(wParam);
        if (g.modal > 0) return 0;  // don't hide the owner of an open dialog/menu or swap its image
        for (const auto& h : kHotkeys)
            if (h.id == id) DoCapture(h.mode, false);
        return 0;
    }
    case WM_CONTEXTMENU: {
        if (g.inplace.on) return 0;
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
            bool close = false;
            const int tab = g.showHelp ? -1 : TabAt(cp.x, cp.y, close);
            if (tab >= 0) {
                ShowTabMenu(tab, pt);
                return 0;
            }
        }
        ShowContextMenu(pt);
        return 0;
    }
    case WM_COMMAND:
        if (lParam) {  // notifications of the text being typed
            if (reinterpret_cast<HWND>(lParam) == g.textEdit) {
                if (HIWORD(wParam) == EN_CHANGE) LayoutTextEdit();
                else if (HIWORD(wParam) == EN_KILLFOCUS) PostMessageW(hwnd, WM_APP_TEXT_END, TRUE, lParam);
            }
            return 0;
        }
        OnCommand(LOWORD(wParam));
        return 0;
    // System move/size loops and the window menu are modal too: no capture hotkeys meanwhile.
    case WM_ENTERSIZEMOVE:
    case WM_ENTERMENULOOP:
        ++g.modal;
        hotkeys::LetThrough(true);
        break;
    case WM_EXITSIZEMOVE:
    case WM_EXITMENULOOP:
        if (g.modal > 0) --g.modal;
        hotkeys::LetThrough(g.modal > 0);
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
    case WM_APP_TRIM_DONE:
        OnTrimDone();
        return 0;
    case WM_APP_REC_DONE:
        if (g.modal > 0 || g.capturing) {  // a menu / dialog / capture overlay is open: handle it afterwards
            SetTimer(hwnd, TIMER_REC_DONE, 200, nullptr);
            return 0;
        }
        OnRecordingDone();
        return 0;
    case WM_APP_OPEN_PENDING:
        if (g.modal > 0 || g.capturing) {  // e.g. a save prompt about the current image: don't swap it
            SetTimer(hwnd, TIMER_OPEN, 200, nullptr);
            return 0;
        }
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
            if (g.resumeAt >= 0) {
                g.engine->SetCurrentTime(g.resumeAt);
                g.rangeFree = g.rangeOn && g.resumeAt >= g.rangeB;
            }
            g.resumeAt = -1;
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
        if ((wParam & 0xFFF0) == SC_CLOSE && g.inplace.on) {
            if (g.modal == 0) InPlaceCancel();  // else: answer the open dialog first
            return 0;
        }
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
        if (!ResolveAll()) {
            KillTimer(hwnd, TIMER_CLOSE);  // close requests that came in during the prompt are answered too
            return 0;
        }
        if (g.trimJob) {
            ModalScope modal;
            if (MessageBoxW(hwnd, L"영상을 아직 저장하고 있습니다. 저장을 그만두고 끝낼까요?", kAppName, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) {
                KillTimer(hwnd, TIMER_CLOSE);
                return 0;
            }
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
        else if (g.trimJob) ShutdownBlockReasonCreate(hwnd, L"영상을 저장하고 있습니다.");
        else if (AnythingUnsaved()) ShutdownBlockReasonCreate(hwnd, L"캡처를 저장하고 있습니다.");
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
            if (g.trimJob) g.trimJob->cancel = true;  // may take too long to finish
            const bool recording = recorder::Active();
            if (recording) recorder::Stop();  // let the encoder finish while the capture is written
            SaveUnsavedQuietly();
            CancelTrim();  // leaves no unfinished file behind
            if (recording) {
                recorder::Result r;
                recorder::Finish(r);
            }
            TrayRemove();
            hotkeys::Stop();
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
        case NIN_BALLOONUSERCLICK:
            if (!g.balloonFile.empty()) RevealFile(g.balloonFile);
            else if (g.balloonPrtSc && g.modal == 0 && !g.capturing) OpenPrtScSettings();
            break;
        case WM_CONTEXTMENU:
            if (g.modal == 0 && !g.capturing) ShowContextMenu({ GET_X_LPARAM(wParam), GET_Y_LPARAM(wParam) }, true);
            break;
        default:
            break;
        }
        return 0;
    case WM_DESTROY:
        CancelTrim();
        TrayRemove();
        hotkeys::Stop();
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

    if (FAILED(OleInitialize(nullptr))) return 1;  // COM (apartment threaded) plus drag & drop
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
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));  // until UpdateWindowIcons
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
    vc.lpfnWndProc = NoticeWndProc;
    vc.style = 0;
    vc.lpszClassName = kNoticeClass;
    RegisterClassExW(&vc);

    g.dpi = GetDpiForSystem() / 96.0f;
    g.hwnd = CreateWindowExW(WS_EX_ACCEPTFILES, kMainClass, kAppName, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, static_cast<int>(1160 * g.dpi), static_cast<int>(750 * g.dpi),
        nullptr, nullptr, hInst, nullptr);
    if (!g.hwnd) return 1;
    g.dpi = GetDpiForWindow(g.hwnd) / 96.0f;
    UpdateWindowIcons();
    ImmAssociateContext(g.hwnd, nullptr);  // letter shortcuts must work in Hangul mode too
    CreateFonts();
    LoadSettings();
    BOOL noAnim = TRUE;  // hide/show instantly so captures never contain a fading viewer window
    DwmSetWindowAttribute(g.hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &noAnim, sizeof(noAnim));
    // Title bar in the colours of the window (Windows 11; ignored by Windows 10)
    const COLORREF caption = theme::Gdi(theme::kPanel), captionText = theme::Gdi(theme::kInk), frame = theme::Gdi(theme::kGold);
    DwmSetWindowAttribute(g.hwnd, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
    DwmSetWindowAttribute(g.hwnd, DWMWA_TEXT_COLOR, &captionText, sizeof(captionText));
    DwmSetWindowAttribute(g.hwnd, DWMWA_BORDER_COLOR, &frame, sizeof(frame));

    g.videoWnd = CreateWindowExW(0, kVideoClass, nullptr, WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 1, 1,
        g.hwnd, nullptr, hInst, nullptr);

    g.noticeWnd = CreateWindowExW(0, kNoticeClass, nullptr, WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 1, 1, g.hwnd, nullptr, hInst, nullptr);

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
    bool plainKey = false;
    const std::wstring failedKeys = RegisterCaptureHotkeys(plainKey);
    CleanDragFolder(false);
    if (HasRunEntry()) WriteRunEntry();  // keep the Run entry pointing at this exe (moved / reinstalled)
    if (RegisteredExeMissing()) RegisterFileTypes();

    if (argv) {
        if (argc > 1 && argv[1][0] != L'\0' && !startInTray) OpenPath(argv[1]);
        LocalFree(argv);
    }
    if (plainKey) HintPrtSc(failedKeys);
    else ShowToast(failedKeys);

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }

    if (fgHook) UnhookWinEvent(fgHook);
    g = App{};  // release COM objects before shutdown
    MFShutdown();
    OleUninitialize();
    if (instanceMutex) CloseHandle(instanceMutex);
    return 0;
}
