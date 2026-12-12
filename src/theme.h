// Colours of the user interface (0xRRGGBB): ivory silk, champagne, fern green, gold and pearl.
#pragma once

#include <windows.h>

#include <cstdint>

namespace theme {

constexpr uint32_t kBack = 0xFBF7EF;      // window background
constexpr uint32_t kPanel = 0xF1E7D6;     // toolbars, control bars
constexpr uint32_t kButton = 0xE6D7BD;    // buttons on a panel, hovered tools
constexpr uint32_t kButtonHot = 0xD9C49E; // hovered buttons
constexpr uint32_t kPearl = 0xFFFDF8;     // notices and labels, text on kFern
constexpr uint32_t kGold = 0xC59B45;      // thin lines, frames
constexpr uint32_t kFern = 0x2F7A54;      // accent: title, active tool, progress
constexpr uint32_t kInk = 0x3A2E26;       // text
constexpr uint32_t kInkSoft = 0x7D6C5B;   // secondary text
constexpr uint32_t kDisabled = 0xB9AB97;
constexpr uint32_t kTrack = 0xD9CAB0;     // empty part of a progress bar
constexpr uint32_t kCheck1 = 0xCABDAA;   // checkerboard behind transparent images: white and dark both show up
constexpr uint32_t kCheck2 = 0xB9AB97;
constexpr uint32_t kError = 0xB3402F;
constexpr uint32_t kUnsaved = 0xE0352B;  // marks on tabs: red = not saved, blue = saved
constexpr uint32_t kSaved = 0x2B6FE0;

constexpr COLORREF Gdi(uint32_t c) { return RGB((c >> 16) & 255, (c >> 8) & 255, c & 255); }

}  // namespace theme
