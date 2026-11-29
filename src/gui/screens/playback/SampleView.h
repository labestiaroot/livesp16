// What the screens know about a track's loaded sample (v1 ui/screens/playback/SampleViews.h): its overview pyramid (the
// waveform widgets), length, rate and name — view "samples" (SampleViews, one per track). The app fills it from the
// library's pool and the model's sample references; null or an empty entry = the track reads as empty (editor and
// thumbnails drawn empty, PLAYBACK columns 2–4 still editable).
#pragma once

#include "gui/core/ScreenHost.h"
#include "gui/widgets/WaveformEditor.h"

#include "base/Limits.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace gui::screens
{
struct SampleView
{
    const WaveOverview* overview = nullptr;
    std::int64_t frames = 0;
    double sampleRate = 44100;
    std::string_view name {};
    bool empty() const noexcept { return overview == nullptr || frames <= 0; }
};

struct SampleViews
{
    std::array<SampleView, base::kTracks> tracks {};
};

// The sample of track t (1–16); an empty view when none is known.
inline SampleView sampleOf(const ScreenHost& host, int track) noexcept
{
    const auto* v = host.viewAs<SampleViews>("samples");
    return v == nullptr ? SampleView {} : v->tracks[static_cast<std::size_t>((track - 1) & (base::kTracks - 1))];
}
} // namespace gui::screens
