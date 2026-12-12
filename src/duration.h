// Lengths of time as people type them (1h20m30s), and a small window to enter one.
#pragma once

#include <windows.h>
#include <functional>
#include <string>

namespace duration {

constexpr int kMax = 24 * 3600;

// "1h20m30s", "1시간 20분", "1:20:30", "20:30" (minutes:seconds), or a plain number of minutes.
// Returns seconds, or 0 if it isn't a length between 1 second and 24 hours.
int Parse(const std::wstring& text);
std::wstring Format(int seconds);  // "1시간 20분 30초"
std::wstring Short(int seconds);   // "1h20m30s"

// Opens the window (one at a time) next to `near`. Not modal: `done` gets the seconds when it is confirmed, or 0
// when it is cancelled; extra(seconds) adds to the explanation. The length must be longer than minimum(). It is left out of screen recordings.
void Ask(const RECT& near, int current, std::function<int()> minimum, std::function<void(int)> done,
         std::function<std::wstring(int)> extra = nullptr);
bool IsOpen();
void Dismiss();  // closes the window without calling `done`

}  // namespace duration
