#include "viewmodel/FeedsView.h"
#include "viewmodel/TransportView.h"
#include "viewmodel/UiStateView.h"
#include "viewmodel/XyFxView.h"

#include <cmath>
#include <iterator>
#include <type_traits>

namespace viewmodel
{
static_assert(std::is_default_constructible_v<MeterSnapshot>);
static_assert(std::is_default_constructible_v<PlayheadSnapshot>);
static_assert(std::is_default_constructible_v<TrackSummary>);
static_assert(std::is_default_constructible_v<RackSummary>);
static_assert(std::is_default_constructible_v<SceneBpmPrompt>);
static_assert(std::is_default_constructible_v<XyFxView>);
static_assert(std::is_default_constructible_v<TransportBpmView>);
static_assert(std::is_default_constructible_v<RackCursorView>);
static_assert(std::is_trivially_copyable_v<SceneBpmPrompt>);
static_assert(std::is_trivially_copyable_v<TransportBpmView>);
static_assert(std::is_trivially_copyable_v<RackCursorView>);

bool sameSceneBpmPrompt(const SceneBpmPrompt& a, const SceneBpmPrompt& b) noexcept
{
    return a.pending == b.pending && a.scene == b.scene && a.pattern == b.pattern && a.bpm == b.bpm;
}

TransportBpmView projectTransportBpm(double projectTempo, float feedBpm, int syncSource, float syncBpm,
                                     bool syncLost) noexcept
{
    // The followed source (midi_rt::SyncSource order): its badge, lost state and tempo (UID-630).
    static constexpr std::string_view kSyncBadges[] = {{}, "LINK", "MIDI", "MIDI", "AUDIO"};
    TransportBpmView out;
    out.effectiveBpm =
        (feedBpm > 0.0f && std::isfinite(feedBpm)) ? static_cast<double>(feedBpm) : projectTempo;
    const auto src = syncSource >= 0 ? static_cast<std::size_t>(syncSource) : std::size_t {0};
    out.syncBadge = src < std::size(kSyncBadges) ? kSyncBadges[src] : std::string_view {};
    out.syncLost = ! out.syncBadge.empty() && syncLost;
    if (! out.syncBadge.empty() && syncBpm > 0.0f && std::isfinite(syncBpm))
        out.effectiveBpm = static_cast<double>(syncBpm);
    return out;
}
} // namespace viewmodel
