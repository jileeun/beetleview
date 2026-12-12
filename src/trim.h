// Saves a part of a video to a new file without encoding anything again: the container, the codecs and the quality
// stay what they were. Handles the MP4 family (mp4, m4v, mov, 3gp, 3g2) and Matroska (mkv, webm).
#pragma once
#include <atomic>
#include <string>

namespace trim {

struct Job {
    std::wstring src, dst;
    double from = 0, to = 0;  // seconds, as Windows plays the file (it ignores the edit lists of an MP4)
    int turns = 0;            // clockwise quarter turns to add (MP4 family only)
    std::atomic<bool> cancel{ false };
    std::atomic<int> percent{ 0 };

    // Results
    bool ok = false;
    std::wstring error;         // why not; empty if cancelled
    double start = 0;           // where the new file begins: the key frame at or before `from`
    bool turnsIgnored = false;
};

bool Supported(const std::wstring& path);  // by its extension
void Run(Job& job);                        // blocks; meant for a thread of its own

}  // namespace trim
