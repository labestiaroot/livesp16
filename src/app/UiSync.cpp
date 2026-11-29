#include "app/UiSync.h"

#include "dsp/GainLaw.h"
#include "gui/core/Feeds.h"
#include "gui/core/UiState.h"
#include "gui/popups/InputSourcesView.h"
#include "model/Project.h"

#include <cmath>

namespace app
{
namespace
{
constexpr std::string_view kTypes[] = {"SMPL", "THRU", "MIDI", "AS-1", "PLUG"}; // model::TrackType order
constexpr std::string_view kStretch[] = {"OFF", "RSMPL", "M.TMP"};
constexpr std::string_view kLoop = "\xE2\x9F\xB2", kOneShot = "\xE2\x86\x92"; // ⟲ →

std::string_view fileName(std::string_view path) noexcept
{
    if (const auto slash = path.find_last_of('/'); slash != std::string_view::npos)
        path.remove_prefix(slash + 1);
    return path;
}
} // namespace

void fillUiState(gui::UiState& st, const model::Project& p, const engine::UiFeed* feed,
                 const gui::popups::InputSourcesView* inputs) noexcept
{
    const int current = feed != nullptr ? feed->scene : (p.settings.currentScene & (base::kScenes - 1));
    st.scene = current + 1;
    st.pattern = (feed != nullptr ? feed->pattern : (p.settings.currentPattern & (base::kPatterns - 1))) + 1;
    const auto& scene = p.scenes[static_cast<std::size_t>(current)];
    bool anySolo = false;
    for (const auto& x : scene.tracks)
        anySolo |= x.solo;
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto& x = scene.tracks[static_cast<std::size_t>(t)];
        auto& s = st.tracks[static_cast<std::size_t>(t)];
        s.typeBadge = kTypes[static_cast<std::size_t>(x.type) % std::size(kTypes)];
        s.muted = x.mute || (anySolo && ! x.solo);
        s.soloed = x.solo;
        s.missing = false;
        if (x.type == model::TrackType::Thru) // its SOURCE: the LINE IN / USB channel(s) it passes through
            s.missing = ! gui::popups::sourcePresent(inputs, x.inputSource);
        if (x.type != model::TrackType::Sample)
        {
            s.hasContent = true;
            s.name = x.name;
            s.stretchBadge = {};
            s.loopGlyph = {};
            continue;
        }
        const auto* ref = x.playback.sample.empty() ? nullptr : p.sample(x.playback.sample);
        s.hasContent = ref != nullptr || s.loading >= 0;
        std::string_view name;
        if (ref != nullptr)
            name = ref->name.empty() ? fileName(ref->path) : std::string_view(ref->name);
        s.name = name;
        s.stretchBadge = kStretch[static_cast<std::size_t>(x.playback.stretch) % std::size(kStretch)];
        s.loopGlyph = x.playback.loop ? kLoop : kOneShot;
    }
    double bpm = feed != nullptr && feed->bpm > 0 ? static_cast<double>(feed->bpm) : p.settings.tempo;
    // The followed source (midi_rt::SyncSource order): its badge, lost state and tempo (UID-630).
    static constexpr std::string_view kSyncBadges[] = {{}, "LINK", "MIDI", "MIDI", "AUDIO"};
    const auto source = feed != nullptr ? static_cast<std::size_t>(feed->syncSource) : 0;
    st.syncBadge = source < std::size(kSyncBadges) ? kSyncBadges[source] : std::string_view {};
    st.syncLost = ! st.syncBadge.empty() && feed->syncLost;
    if (! st.syncBadge.empty() && feed->syncBpm > 0)
        bpm = static_cast<double>(feed->syncBpm);
    st.bpm.format("%.1f", bpm);
    st.playing = feed != nullptr && feed->playing;
    if (feed != nullptr)
    {
        // BAR : BEAT : STEP of the transport (4/4, 16th steps), 1-based.
        const double ppq = feed->ppq > 0 ? feed->ppq : 0.0;
        const auto steps = static_cast<long long>(std::floor(ppq * 4.0));
        st.position.format("%03lld:%02lld:%02lld", steps / 16 + 1, steps / 4 % 4 + 1, steps % 4 + 1); // lint-ok: 4/4
    }
    st.masterGain = dsp::GainLaw::gain(p.settings.masterVolume);
}

void supplyFeeds(gui::EngineFeeds& feeds, const engine::UiFeed& feed) noexcept
{
    gui::MeterSnapshot m;
    for (int t = 0; t < base::kTracks; ++t)
        for (int c = 0; c < 2; ++c)
            m.trackPeak[static_cast<std::size_t>(t)][static_cast<std::size_t>(c)] = feed.peak[t][c];
    for (int c = 0; c < 2; ++c)
    {
        m.sendPeak[static_cast<std::size_t>(c)] = feed.peak[base::kTracks][c];
        m.masterPeak[static_cast<std::size_t>(c)] = feed.peak[base::kTracks + 1][c];
    }
    gui::PlayheadSnapshot ph;
    ph.trackPosition = feed.position;
    feeds.supply(m, ph);
}
} // namespace app
