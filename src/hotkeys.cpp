// RegisterHotKey gives a key to whoever asked first, so a program started earlier (PicPick, OneDrive, ...) or Windows'
// own Snipping Tool would keep PrtSc. A low-level keyboard hook sees the key before that and swallows it.
//
// The hook does not start the capture itself: a program may only come to the foreground after real input reached it.
// So it replaces PrtSc by a key that no keyboard has (kStandIn) with the same modifiers still held, and that key is
// registered as a normal hotkey, which brings WM_HOTKEY and the right to come to the foreground.
//
// Low-level hooks are not called while a window of an elevated program is in front. PrtSc is registered as well, if
// it is free, for that case.
#include "hotkeys.h"

#include <algorithm>
#include <atomic>
#include <cwchar>
#include <future>
#include <thread>

namespace hotkeys {
namespace {

constexpr WORD kStandIn = 0x9B;       // unassigned virtual key (not 0xE8: AutoHotkey sends that one)
constexpr int kStandInId = 100;       // added to the id of the key
constexpr UINT kRenewMs = 30000;
constexpr ULONGLONG kRepeatMs = 2500;  // a held key repeats within 2 s even with the slowest Filter Keys setting

// Set before the hook thread starts, constant while it runs
HWND s_target = nullptr;
std::vector<Key> s_keys;
std::vector<int> s_standIns;  // ids whose stand-in is registered

std::thread s_thread;
DWORD s_threadId = 0;
bool s_first = false;
std::atomic<int> s_sent{ 0 };  // stand-ins on their way to the window
std::atomic<bool> s_letThrough{ false };

// Hook thread only
HHOOK s_hook = nullptr;
bool s_swallow = false;      // what was decided for the current press of PrtSc
bool s_down = false;
UINT s_mods = 0;  // held at that press
ULONGLONG s_lastDown = 0;

bool Held(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

bool Contains(const std::vector<int>& ids, int id) { return std::find(ids.begin(), ids.end(), id) != ids.end(); }

UINT Mods() {
    return (Held(VK_MENU) ? MOD_ALT : 0) | (Held(VK_CONTROL) ? MOD_CONTROL : 0) | (Held(VK_SHIFT) ? MOD_SHIFT : 0) |
           (Held(VK_LWIN) || Held(VK_RWIN) ? MOD_WIN : 0);
}

// Remote desktop and virtual machine windows send PrtSc to the other computer with a hook of their own.
bool RemoteInFront() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    HANDLE process = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
    if (!process) return false;
    wchar_t path[MAX_PATH * 2] = L"";
    DWORD len = ARRAYSIZE(path);
    const bool known = QueryFullProcessImageNameW(process, 0, path, &len) != FALSE;
    CloseHandle(process);
    if (!known) return false;
    const wchar_t* slash = wcsrchr(path, L'\\');
    const wchar_t* name = slash ? slash + 1 : path;
    for (auto exe : { L"mstsc.exe", L"msrdc.exe", L"vmconnect.exe", L"vmware.exe", L"vmplayer.exe", L"vmware-view.exe", L"VirtualBoxVM.exe" })
        if (_wcsicmp(name, exe) == 0) return true;
    return false;
}

// Returns false if PrtSc with these modifiers is not ours now. (Win+PrtSc belongs to Windows and is not in the list.)
bool Fire(UINT mods) {
    if (s_letThrough || RemoteInFront()) return false;
    for (const Key& k : s_keys) {
        if (k.mods != mods) continue;
        INPUT in[2]{};
        in[0].type = in[1].type = INPUT_KEYBOARD;
        in[0].ki.wVk = in[1].ki.wVk = kStandIn;
        in[1].ki.dwFlags = KEYEVENTF_KEYUP;
        if (Contains(s_standIns, k.id)) {
            ++s_sent;
            if (SendInput(2, in, sizeof(INPUT)) == 2) return true;
            --s_sent;
        }
        PostMessageW(s_target, WM_HOTKEY, k.id, 0);
        return true;
    }
    return false;
}

LRESULT CALLBACK OnKey(int code, WPARAM msg, LPARAM lp) {
    if (code == HC_ACTION && reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp)->vkCode == VK_SNAPSHOT) {
        if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
            // A held key repeats: same decision, no new capture. The key-up can get lost (lock screen, elevated
            // window), so a late one is a new press. So is one with a modifier added: pressing another key ends the
            // repeating. Releasing a modifier does not.
            const ULONGLONG now = GetTickCount64();
            const UINT mods = Mods();
            if (!s_down || now - s_lastDown > kRepeatMs || (mods & ~s_mods)) {
                s_mods = mods;
                s_swallow = Fire(mods);
            }
            s_down = true;
            s_lastDown = now;
            if (s_swallow) return 1;
        } else {
            const bool swallow = s_down && s_swallow;
            s_down = false;
            if (swallow) return 1;
        }
    }
    return CallNextHookEx(nullptr, code, msg, lp);
}

// Own thread: the keyboard waits for the hook, so it must never depend on what the window is doing.
void HookThread(std::promise<bool> ready) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    MSG m;
    PeekMessageW(&m, nullptr, WM_USER, WM_USER, PM_NOREMOVE);  // creates the message queue, for Stop
    s_hook = SetWindowsHookExW(WH_KEYBOARD_LL, OnKey, GetModuleHandleW(nullptr), 0);
    ready.set_value(s_hook != nullptr);
    if (!s_hook) return;
    // The newest hook is asked first, and Windows silently drops hooks it finds too slow: renew it now and then.
    SetTimer(nullptr, 0, kRenewMs, nullptr);
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (m.message != WM_TIMER) continue;
        if (HHOOK fresh = SetWindowsHookExW(WH_KEYBOARD_LL, OnKey, GetModuleHandleW(nullptr), 0)) {
            UnhookWindowsHookEx(s_hook);
            s_hook = fresh;
        }
    }
    UnhookWindowsHookEx(s_hook);
    s_hook = nullptr;
}

}  // namespace

std::vector<int> Start(HWND target, const std::vector<Key>& keys) {
    Stop();
    s_target = target;
    s_keys = keys;
    std::vector<int> failed;
    for (const Key& k : keys) {
        if (!RegisterHotKey(target, k.id, k.mods | MOD_NOREPEAT, VK_SNAPSHOT)) failed.push_back(k.id);
        if (RegisterHotKey(target, kStandInId + k.id, k.mods | MOD_NOREPEAT, kStandIn)) s_standIns.push_back(k.id);
    }
    std::promise<bool> ready;
    std::future<bool> hooked = ready.get_future();
    s_thread = std::thread(HookThread, std::move(ready));
    s_threadId = GetThreadId(s_thread.native_handle());
    s_first = hooked.get();
    if (s_first) failed.clear();
    return failed;
}

void Stop() {
    if (s_thread.joinable()) {
        PostThreadMessageW(s_threadId, WM_QUIT, 0, 0);
        s_thread.join();
    }
    s_first = false;
    for (const Key& k : s_keys) {
        UnregisterHotKey(s_target, k.id);
        UnregisterHotKey(s_target, kStandInId + k.id);
    }
    s_keys.clear();
    s_standIns.clear();
    s_sent = 0;
}

int IdOf(WPARAM hotkey) {
    const int id = static_cast<int>(hotkey);
    if (id <= kStandInId) return id;
    if (s_sent <= 0) return 0;  // another program sent the stand-in
    --s_sent;
    return id - kStandInId;
}

void LetThrough(bool on) { s_letThrough = on; }

bool First() { return s_first; }

}  // namespace hotkeys
