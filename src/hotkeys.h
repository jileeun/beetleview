// Capture hotkeys (PrtSc with modifiers) that also work when another program registered the same keys first.
#pragma once

#include <windows.h>

#include <vector>

namespace hotkeys {

struct Key {
    int id;     // 1..99; `target` gets WM_HOTKEY, see IdOf
    UINT mods;  // MOD_ALT | MOD_CONTROL | MOD_SHIFT, exactly these held
};

// Takes PrtSc with these modifiers before any other program gets it. Call from the thread of `target`.
// Returns the ids that will not work at all; empty if every key works.
std::vector<int> Start(HWND target, const std::vector<Key>& keys);
void Stop();  // same thread

// Id of the key, from the wParam of WM_HOTKEY; 0 if it was not PrtSc. Call once for each message.
int IdOf(WPARAM hotkey);

// While on, `target` ignores the keys: they go to the other programs as if we were not there.
void LetThrough(bool on);

// Whether the keys are taken before other programs (and Windows) see them. If not, only those that nobody else had
// registered work.
bool First();

}  // namespace hotkeys
