// Lengths of time as people type them, and a small window to enter one.

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN

#include "duration.h"
#include "theme.h"

#include <shellscalingapi.h>

#include <algorithm>
#include <cwctype>
#include <vector>

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

namespace duration {

int Parse(const std::wstring& text) {
    std::wstring t;
    for (wchar_t c : text)
        if (!iswspace(c)) t += static_cast<wchar_t>(towlower(c));
    for (const auto& [from, to] : { std::pair<const wchar_t*, wchar_t>{ L"시간", L'h' }, { L"분", L'm' }, { L"초", L's' } })
        for (size_t i; (i = t.find(from)) != std::wstring::npos;) t.replace(i, wcslen(from), 1, to);

    long long total = 0, n = 0;
    int digits = 0;
    const auto digit = [&](wchar_t c) {
        if (c < L'0' || c > L'9' || ++digits > 6) return false;
        n = n * 10 + (c - L'0');
        return true;
    };
    if (t.find(L':') != std::wstring::npos) {
        std::vector<long long> parts;
        for (wchar_t c : t + L':') {
            if (c == L':') {
                if (!digits) return 0;
                parts.push_back(n);
                n = digits = 0;
            } else if (!digit(c)) {
                return 0;
            }
        }
        if (parts.size() > 3) return 0;
        for (size_t i = 0; i < parts.size(); ++i) {
            if (i > 0 && parts[i] > 59) return 0;
            total = total * 60 + parts[i];
        }
    } else {
        int last = 0;  // unit before: 3 = h, 2 = m, 1 = s
        for (wchar_t c : t) {
            const int unit = c == L'h' ? 3 : c == L'm' ? 2 : c == L's' ? 1 : 0;
            if (!unit) {
                if (!digit(c)) return 0;
                continue;
            }
            if (!digits || (last && unit >= last)) return 0;
            total += n * (unit == 3 ? 3600 : unit == 2 ? 60 : 1);
            last = unit;
            n = digits = 0;
        }
        if (digits) {  // no unit: minutes, or the next smaller one ("1h30")
            if (last == 1) return 0;
            total += n * (last == 2 ? 1 : 60);
        }
    }
    return total >= 1 && total <= kMax ? static_cast<int>(total) : 0;
}

std::wstring Format(int s) {
    std::wstring r;
    if (s >= 3600) r += std::to_wstring(s / 3600) + L"시간 ";
    if (s / 60 % 60) r += std::to_wstring(s / 60 % 60) + L"분 ";
    if (s % 60 || r.empty()) r += std::to_wstring(s % 60) + L"초 ";
    r.pop_back();
    return r;
}

std::wstring Short(int s) {
    std::wstring r;
    if (s >= 3600) r += std::to_wstring(s / 3600) + L"h";
    if (s / 60 % 60) r += std::to_wstring(s / 60 % 60) + L"m";
    if (s % 60 || r.empty()) r += std::to_wstring(s % 60) + L"s";
    return r;
}

// ---------------------------------------------------------------------------
// The window
// ---------------------------------------------------------------------------
namespace {

const wchar_t* kClass = L"BeetleViewDuration";
enum : int { IDC_TEXT = 10 };

HWND wnd = nullptr, edit = nullptr;
HFONT font = nullptr;
HBRUSH back = nullptr;
WNDPROC editProc = nullptr, buttonProc = nullptr;
std::function<int()> minimum;
std::function<void(int)> done;
std::function<std::wstring(int)> extra;
std::wstring note;
bool bad = false;

int Value() {
    wchar_t buf[64] = L"";
    GetWindowTextW(edit, buf, 64);
    return Parse(buf);
}

// 0 while what was typed can't be used; `note` says why, or what it means.
int Check() {
    const int v = Value(), low = minimum ? minimum() : 0;
    bad = false;
    if (GetWindowTextLengthW(edit) == 0) note = L"예: 1h20m30s  ·  45m  ·  90s  ·  1:20:30";
    else if (!v) bad = true, note = L"읽을 수 없는 시간입니다. 예: 1h20m30s (최대 24시간)";
    else if (v <= low) bad = true, note = L"이미 녹화한 시간(" + Format(low) + L")보다 길어야 합니다";
    else note = Format(v) + L" 녹화 후 종료" + (extra ? extra(v) : std::wstring());
    return bad ? 0 : v;
}

void Close(int result) {
    auto f = std::move(done);
    Dismiss();
    if (f) f(result);
}

void Confirm() {
    if (const int v = Check()) Close(v);
    else {
        MessageBeep(MB_ICONWARNING);
        InvalidateRect(wnd, nullptr, TRUE);
        SetFocus(edit);
    }
}

LRESULT CALLBACK ControlProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_KEYDOWN && wParam == VK_ESCAPE) return PostMessageW(wnd, WM_COMMAND, IDCANCEL, 0), 0;
    if (msg == WM_KEYDOWN && wParam == VK_RETURN) return PostMessageW(wnd, WM_COMMAND, GetDlgCtrlID(hwnd) == IDCANCEL ? IDCANCEL : IDOK, 0), 0;
    if (msg == WM_KEYDOWN && wParam == VK_TAB) return SetFocus(GetNextDlgTabItem(wnd, hwnd, GetKeyState(VK_SHIFT) < 0)), 0;
    if (msg == WM_CHAR && (wParam == VK_ESCAPE || wParam == VK_RETURN || wParam == VK_TAB)) return 0;  // would beep
    return CallWindowProcW(hwnd == edit ? editProc : buttonProc, hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_COMMAND:
        if (LOWORD(wParam) == IDC_TEXT && HIWORD(wParam) == EN_CHANGE && wnd) {
            Check();
            InvalidateRect(hwnd, nullptr, TRUE);
        } else if (LOWORD(wParam) == IDOK) {
            Confirm();
        } else if (LOWORD(wParam) == IDCANCEL) {
            Close(0);
        }
        return 0;
    case WM_CLOSE:
        Close(0);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        const HGDIOBJ old = SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        const int u = rc.right / 38;  // the client area is 380 units wide
        RECT r{ u * 2, u * 3 / 2, rc.right, u * 4 };
        SetTextColor(dc, theme::Gdi(theme::kInk));
        DrawTextW(dc, L"녹화할 시간 (지나면 자동으로 저장하고 끝냅니다)", -1, &r, DT_LEFT | DT_SINGLELINE);
        r = { u * 2, u * 15 / 2, rc.right, u * 10 };
        SetTextColor(dc, theme::Gdi(bad ? theme::kError : theme::kInkSoft));
        DrawTextW(dc, note.c_str(), -1, &r, DT_LEFT | DT_SINGLELINE);
        SelectObject(dc, old);
        EndPaint(hwnd, &ps);
        return 0;
    }
    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

}  // namespace

bool IsOpen() { return wnd != nullptr; }

void Dismiss() {
    if (!wnd) return;
    HWND h = wnd;
    wnd = nullptr;
    DestroyWindow(h);
    edit = nullptr;
    if (font) DeleteObject(font);
    font = nullptr;
    minimum = nullptr;
    done = nullptr;
    extra = nullptr;
}

void Ask(const RECT& near_, int current, std::function<int()> low, std::function<void(int)> f, std::function<std::wstring(int)> more) {
    if (wnd) Close(0);
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!back) {
        back = CreateSolidBrush(theme::Gdi(theme::kBack));
        WNDCLASSEXW wc{ sizeof(wc) };
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpfnWndProc = Proc;
        wc.hbrBackground = back;
        wc.lpszClassName = kClass;
        RegisterClassExW(&wc);
    }
    HMONITOR mon = MonitorFromRect(&near_, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(mon, &mi);
    UINT dx = 96, dy = 96;
    if (FAILED(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dx, &dy))) dx = GetDpiForSystem();
    const auto px = [&](int v) { return MulDiv(v, static_cast<int>(dx), 96); };

    RECT r{ 0, 0, px(380), px(150) };
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU, ex = WS_EX_TOPMOST | WS_EX_TOOLWINDOW;
    AdjustWindowRectExForDpi(&r, style, FALSE, ex, dx);
    const int w = r.right - r.left, h = r.bottom - r.top, gap = px(8);
    const int x = std::clamp<int>(near_.right - w, mi.rcWork.left, std::max<int>(mi.rcWork.left, mi.rcWork.right - w));
    int y = near_.top - gap - h;
    if (y < mi.rcWork.top) y = std::min<int>(near_.bottom + gap, mi.rcWork.bottom - h);
    wnd = CreateWindowExW(ex, kClass, L"녹화 타이머", style, x, y, w, h, nullptr, nullptr, inst, nullptr);
    if (!wnd) {
        if (f) f(0);
        return;
    }
    SetWindowDisplayAffinity(wnd, WDA_EXCLUDEFROMCAPTURE);
    minimum = std::move(low);
    done = std::move(f);
    extra = std::move(more);
    font = CreateFontW(-px(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Malgun Gothic");
    edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", current > 0 ? Short(current).c_str() : L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, px(20), px(40), px(340), px(28), wnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_TEXT)), inst, nullptr);
    SendMessageW(edit, EM_SETLIMITTEXT, 40, 0);
    HWND ok = CreateWindowExW(0, L"BUTTON", L"확인", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, px(184), px(108), px(84), px(30), wnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDOK)), inst, nullptr);
    HWND cancel = CreateWindowExW(0, L"BUTTON", L"취소", WS_CHILD | WS_VISIBLE | WS_TABSTOP, px(276), px(108), px(84), px(30), wnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDCANCEL)), inst, nullptr);
    for (HWND c : { edit, ok, cancel }) {
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
        const auto old = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(c, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(ControlProc)));
        (c == edit ? editProc : buttonProc) = old;
    }
    Check();
    ShowWindow(wnd, SW_SHOW);
    SetForegroundWindow(wnd);
    SetFocus(edit);
    SendMessageW(edit, EM_SETSEL, 0, -1);
}

}  // namespace duration
