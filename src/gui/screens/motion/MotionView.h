// What TRACK MENU's MOTION bar and the MOTION page know of the recorded motion (v1 ui/screens/motion/MotionLanes.h,
// which read the document's pattern): view "motion" — the selected track's locks in the current pattern. The app
// fills it from the model; null = no motion (NO MOTION).
//   slots     every lock slot of the selected track with the parameter key it drives now (the track slots by their
//             parameter, FX1 / FX2 slots by the effect the FX slot holds; v1 motion::specOf): the lanes' names and
//             values, and the ADD PARAMETER list. A slot missing here has no lane.
//   lanes     bit s = lock slot s holds a lock on one of the pattern's steps
//   added     bit s = a lane added with ADD PARAMETER that holds no point yet (popup `motion.addParameter`)
// The lock values themselves are read through ParamSource::lockOf(key, trackScope, step 1–64).
#pragma once

#include <cstdint>
#include <span>
#include <string_view>

namespace gui::screens
{
enum class MotionLayer : int
{
    Track = 0,
    Rack = 1,
    Send = 2
};

struct MotionSlot
{
    int slot = 0;             // the lock slot 0–63 (or synthetic index on Rack / Send layers)
    std::string_view key{};   // the parameter it locks or drives (catalogue key)
    std::string_view group{}; // the ADD PARAMETER list's group (the parameter's group, or FX1 / FX2)
    bool lockable = true;     // false for live-only Rack / Send bus lanes
    std::string_view label{}; // optional display label override (e.g. real FX knob label)
};

struct MotionView
{
    int length = 16;             // lint-ok: a default pattern length, not a count. The pattern's steps (≤ 64)
    std::uint64_t lanes = 0;     // bit s = lock slot s holds a lock on one of the pattern's steps
    std::uint64_t stepsMask = 0; // bit s = step s (0-based) holds at least one lock
    std::uint64_t added = 0;     // bit s = lane added with ADD PARAMETER, no point yet
    std::span<const MotionSlot> slots{};
    int playStep = 0; // 1–64 while the transport plays this pattern, 0 = none
    int layer = 0;    // MotionLayer: 0 = Track, 1 = Rack, 2 = Send
};
} // namespace gui::screens
