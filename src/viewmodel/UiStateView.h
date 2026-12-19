// Pure UI state projection structs shared between app and gui (zero gui/app dependencies).
#pragma once

#include "base/Compiler.h"

#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string_view>

namespace viewmodel
{
// A short fixed text (BPM "120.0", position "001:01:01"): set with printf-style formatting, read as a view.
template <std::size_t N> struct FixedText
{
    char text[N] {};
    int length = 0;
    FixedText() = default;
    FixedText(std::string_view s) { set(s); } // NOLINT: implicit from literals in fixtures
    void set(std::string_view s) noexcept
    {
        length = static_cast<int>(s.size() < N - 1 ? s.size() : N - 1);
        for (int i = 0; i < length; ++i)
            text[i] = s[static_cast<std::size_t>(i)];
        text[length] = 0;
    }
    APP_PRINTF_FORMAT(2, 3) void format(const char* fmt, ...) noexcept
    {
        std::va_list args;
        va_start(args, fmt);
        const int n = std::vsnprintf(text, N, fmt, args);
        va_end(args);
        length = n < 0 ? 0 : (n < static_cast<int>(N) ? n : static_cast<int>(N) - 1);
    }
    std::string_view view() const noexcept { return {text, static_cast<std::size_t>(length)}; }
};

struct TrackSummary
{
    std::string_view name {};                     // sample / source name; empty = empty track
    std::string_view typeBadge = "SMPL";          // SMPL / THRU / MIDI / AS-1
    std::string_view stretchBadge = "OFF";        // OFF / RSMPL / M.TMP
    std::string_view loopGlyph = "\xE2\x86\x92";  // → one shot (home.md "Tile status glyphs")
    bool hasContent = false;
    bool muted = false, soloed = false, missing = false;
    bool unsavedTake = false; // plays a recorded take not saved yet: the tile's UNSAVED TAKE badge (sampling.md W3)
    double lastHitMs = -1e9;  // trigger flash start (pad hit or meter feed)
    // SET SCALE's selected key (the manual's 1.6: the key last selected by pressing a pad, drawn white): the pitch that
    // pad played, as semitones over the track's PITCH (SAMPLE) or the MIDI note (MIDI / AS-1); kNoKey = none yet.
    static constexpr int kNoKey = -10000;
    int scaleKey = kNoKey;
    float levelDb = -120.0f; // mini level
    float loading = -1.0f;   // 0–1 while the pool loads the track's sample (UI-410), < 0 = not loading
    int activePattern = 1;
    int rackBus = -1;
    int deviceCount = 0;
};

struct RackSummary
{
    FixedText<24> name {};
    int colour = -1;
    int volume = 100;
    int pan = 0;
    int sendA = 0;
    int sendB = 0;
    bool mute = false, solo = false, hasContent = false;
    int assignedTrackCount = 0;
    int deviceCount = 0;
    float levelDb = -120.0f;
    float peakDb = -120.0f;
    float grDb = 0.0f;
};

// Pending SCENE BPM confirmation when scene.bpmPolicy == ASK (1) and a scene switch targets a scene with a
// distinct BPM (SCN-004/SCN-005). Single writer: app/views/FrameArea (commands: scene.bpmPrompt.apply,
// scene.bpmPrompt.ignore, scene.bpmPrompt.cancel).
struct SceneBpmPrompt
{
    bool pending = false;
    std::int8_t scene = -1;   // 0-based target scene (0..15)
    std::int8_t pattern = -1; // 0-based target pattern (0..15)
    float bpm = 0.0f;         // target scene BPM (> 0 when pending)
};

bool sameSceneBpmPrompt(const SceneBpmPrompt& a, const SceneBpmPrompt& b) noexcept;
} // namespace viewmodel
