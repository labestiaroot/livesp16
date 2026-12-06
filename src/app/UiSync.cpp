#include "app/UiSync.h"

#include "domain/SceneOps.h"
#include "dsp/GainLaw.h"
#include "gui/core/Feeds.h"
#include "gui/core/UiState.h"
#include "gui/popups/InputSourcesView.h"
#include "model/Project.h"

#include <algorithm>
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

int trackDeviceCount(const model::Track& tr) noexcept
{
    int devs = 0;
    for (int u = 0; u < tr.chainSlotCount(); ++u)
    {
        const auto& fx = tr.chainSlot(u);
        if (fx.type != model::EffectType::Off && ! fx.bypass)
            ++devs;
    }
    if (tr.type == model::TrackType::Plugin && ! tr.plugin.id.empty() && ! tr.plugin.bypass)
        ++devs;
    return devs;
}
} // namespace

void fillUiState(gui::UiState& st, const model::Project& p, const engine::UiFeed* feed,
                 const gui::popups::InputSourcesView* inputs, UiSyncCache* cache,
                 std::uint64_t projectRevision) noexcept
{
    const int playingScene =
        feed != nullptr ? (feed->scene & (base::kScenes - 1)) : (p.settings.currentScene & (base::kScenes - 1));
    st.scene = playingScene + 1;
    st.pattern = (feed != nullptr ? feed->pattern : (p.settings.currentPattern & (base::kPatterns - 1))) + 1;
    st.patternScope = std::clamp(static_cast<int>(p.settings.patternScope), 0, 2);
    st.sceneLaunchQuantize = std::clamp(static_cast<int>(p.settings.patternQuantize), 0, 4);
    const int viewScene = (st.focusedScene >= 0 && st.focusedScene < base::kScenes) ? st.focusedScene : playingScene;
    const auto& scene = p.scenes[static_cast<std::size_t>(viewScene)];

    const bool revChanged = cache != nullptr && (! cache->valid || cache->projectRevision != projectRevision);
    if (revChanged)
    {
        for (int r = 0; r < base::kScenes; ++r)
            cache->sceneHasContent[static_cast<std::size_t>(r)] = domain::scenes::hasContent(p, r);
    }
    const bool staticChanged =
        cache == nullptr || revChanged || cache->scene != viewScene || cache->inputs != inputs;

    if (staticChanged)
    {
        bool anySolo = false;
        for (const auto& x : scene.tracks)
            anySolo |= x.solo;
        int totalDevices = 0;
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto& x = scene.tracks[static_cast<std::size_t>(t)];
            auto& s = st.tracks[static_cast<std::size_t>(t)];
            s.typeBadge = kTypes[static_cast<std::size_t>(x.type) % std::size(kTypes)];
            s.muted = x.mute || (anySolo && ! x.solo);
            s.soloed = x.solo;
            s.missing = false;
            s.activePattern = p.effectivePattern(viewScene, t) + 1;
            s.rackBus = (x.rackBus >= 0 && x.rackBus < base::kRackBuses) ? static_cast<int>(x.rackBus) : viewScene;
            const int devs = trackDeviceCount(x);
            s.deviceCount = devs;
            totalDevices += devs;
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
        for (int u = 0; u < scene.sendChainCount(); ++u)
        {
            const auto& fx = scene.sendChainSlot(u);
            if (fx.type != model::EffectType::Off && ! fx.bypass)
                ++totalDevices;
        }
        for (int u = 0; u < scene.masterChainCount(); ++u)
        {
            const auto& fx = scene.masterChainSlot(u);
            if (fx.type != model::EffectType::Off && ! fx.bypass)
                ++totalDevices;
        }

        for (int r = 0; r < base::kRackBuses; ++r)
        {
            const auto ri = static_cast<std::size_t>(r);
            const auto& rb = scene.rackBuses[ri];
            const auto& scRef = p.scenes[ri];
            auto& rack = st.racks[ri];
            rack.name.set(! rb.name.empty() ? std::string_view(rb.name) : std::string_view(scRef.name));
            rack.colour = rb.colour >= 0 ? rb.colour : scRef.colour;
            rack.volume = std::clamp(rb.volume, 0, 127);
            rack.pan = std::clamp(rb.pan, -64, 64);
            rack.mute = rb.mute;
            rack.solo = rb.solo;
            int assigned = 0;
            int rackBusDevs = 0;
            int rackDevs = 0;
            for (int t = 0; t < base::kTracks; ++t)
            {
                const auto ti = static_cast<std::size_t>(t);
                const auto& tr = scene.tracks[ti];
                const int effRack =
                    (tr.rackBus >= 0 && tr.rackBus < base::kRackBuses) ? static_cast<int>(tr.rackBus) : viewScene;
                if (effRack == r)
                {
                    ++assigned;
                    rackDevs += st.tracks[ti].deviceCount;
                }
            }
            for (int u = 0; u < rb.chainSlotCount(); ++u)
            {
                const auto& fx = rb.chainSlot(u);
                if (fx.type != model::EffectType::Off && ! fx.bypass)
                {
                    ++rackBusDevs;
                    ++rackDevs;
                    ++totalDevices;
                }
            }
            rack.assignedTrackCount = assigned;
            rack.deviceCount = rackDevs;
            const bool scContent = cache != nullptr ? cache->sceneHasContent[ri] : domain::scenes::hasContent(p, r);
            rack.hasContent = ! rb.name.empty() || scContent || rackBusDevs > 0;
        }
        st.activeDeviceCount = totalDevices;
    }
    else
    {
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto& x = scene.tracks[static_cast<std::size_t>(t)];
            auto& s = st.tracks[static_cast<std::size_t>(t)];
            if (x.type == model::TrackType::Thru)
                s.missing = ! gui::popups::sourcePresent(inputs, x.inputSource);
            else if (x.type == model::TrackType::Sample)
                s.hasContent = s.loading >= 0 || ! s.name.empty() ||
                               (! x.playback.sample.empty() && p.sample(x.playback.sample) != nullptr);
        }
    }

    std::array<float, base::kRackBuses> rackPeak {};
    if (feed != nullptr && playingScene == viewScene)
    {
        for (int t = 0; t < base::kTracks; ++t)
        {
            const int rbIdx = st.tracks[static_cast<std::size_t>(t)].rackBus;
            if (rbIdx >= 0 && rbIdx < base::kRackBuses)
            {
                const auto rbi = static_cast<std::size_t>(rbIdx);
                rackPeak[rbi] = std::max({rackPeak[rbi], feed->peak[t][0], feed->peak[t][1]});
            }
        }
    }
    for (int r = 0; r < base::kRackBuses; ++r)
    {
        const auto ri = static_cast<std::size_t>(r);
        const auto& rb = scene.rackBuses[ri];
        auto& rack = st.racks[ri];
        const float rackGain = (rb.mute || rb.volume <= 0) ? 0.0f : dsp::GainLaw::gain(std::clamp(rb.volume, 0, 127));
        const float maxPeak = rackPeak[ri] * rackGain;
        const float db = maxPeak > 1e-6f ? std::max(-120.0f, 20.0f * std::log10(maxPeak)) : -120.0f;
        rack.levelDb = db;
        rack.peakDb = db;
        rack.grDb = 0.0f;
    }

    if (cache != nullptr)
    {
        cache->projectRevision = projectRevision;
        cache->scene = viewScene;
        cache->inputs = inputs;
        cache->valid = true;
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
    st.sceneTriggeredMask = feed != nullptr ? feed->sceneTriggeredMask : 0u;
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
