#include "app/UiSync.h"

#include "domain/Performer.h"
#include "domain/SceneOps.h"
#include "dsp/GainLaw.h"
#include "gui/core/Feeds.h"
#include "gui/core/UiState.h"
#include "gui/popups/InputSourcesView.h"
#include "model/Project.h"
#include "viewmodel/FeedsView.h"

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
                 std::uint64_t projectRevision, bool dirty) noexcept
{
    st.dirty = dirty;
    const int playingScene =
        feed != nullptr ? (feed->scene & (base::kScenes - 1)) : (p.settings.currentScene & (base::kScenes - 1));
    st.scene = playingScene + 1;
    st.pattern = (feed != nullptr ? feed->pattern : (p.settings.currentPattern & (base::kPatterns - 1))) + 1;
    st.patternScope = std::clamp(static_cast<int>(p.settings.patternScope), 0, 2);
    st.sceneLaunchQuantize = std::clamp(static_cast<int>(p.settings.patternQuantize), 0, 4);
    // PR-SSOT-RACK (W7) LCD/pads rack SSOT: with focusedScene >= 0 this is editScene 1:1 (SurfaceHost::focusedScene
    // feeds surface::editScene), so the TRACKS the LCD paints are the exact rack the pads act on and the lamps
    // answer while P != F; with focusedScene < 0 in Global Rack View the UI-only preview cursor (Selector turn, zero
    // audio commands) owns it while the pads paint racks (LampModel::paintScenePads), so the LCD's tracks and the
    // pads can never show two different racks at once.
    const int preview =
        (st.previewRack >= 0 && st.previewRack < base::kScenes) ? st.previewRack : -1;
    const int viewScene = (st.focusedScene >= 0 && st.focusedScene < base::kScenes) ? st.focusedScene
                        : (preview >= 0 ? preview : playingScene);
    const auto& scene = p.scenes[static_cast<std::size_t>(viewScene)];

    const std::uint64_t inputsRevision = inputs != nullptr ? inputs->revision : 0;
    const bool revChanged = cache != nullptr && (! cache->valid || cache->projectRevision != projectRevision);
    if (revChanged)
    {
        for (int r = 0; r < base::kScenes; ++r)
            cache->sceneHasContent[static_cast<std::size_t>(r)] = domain::scenes::hasContent(p, r);
    }
    const bool staticChanged = cache == nullptr || revChanged || cache->scene != viewScene ||
                               cache->inputs != inputs || cache->inputsRevision != inputsRevision;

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
            s.muted = domain::effectiveTrackMuted(x.mute, x.solo, anySolo);
            s.soloed = x.solo;
            s.missing = false;
            s.activePattern = p.effectivePattern(viewScene, t) + 1;
            s.rackBus = viewScene;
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
        for (int u = 0; u < p.sendChainCount(); ++u)
        {
            const auto& fx = p.sendChainSlot(u);
            if (fx.type != model::EffectType::Off && ! fx.bypass)
                ++totalDevices;
        }
        for (int u = 0; u < p.sendBChainCount(); ++u)
        {
            const auto& fx = p.sendBChainSlot(u);
            if (fx.type != model::EffectType::Off && ! fx.bypass)
                ++totalDevices;
        }
        for (int u = 0; u < p.masterChainCount(); ++u)
        {
            const auto& fx = p.masterChainSlot(u);
            if (fx.type != model::EffectType::Off && ! fx.bypass)
                ++totalDevices;
        }

        for (int r = 0; r < base::kRacks; ++r)
        {
            const auto ri = static_cast<std::size_t>(r);
            const auto& scRef = p.scenes[ri];
            const auto& rb = scRef.bus;
            auto& rack = st.racks[ri];
            rack.name.set(! rb.name.empty() ? std::string_view(rb.name) : std::string_view(scRef.name));
            rack.colour = rb.colour >= 0 ? rb.colour : scRef.colour;
            rack.volume = std::clamp(rb.volume, 0, 127);
            rack.pan = std::clamp(rb.pan, -64, 64);
            rack.sendA = std::clamp(rb.sendA, 0, 127);
            rack.sendB = std::clamp(rb.sendB, 0, 127);
            rack.mute = rb.mute;
            rack.solo = rb.solo;
            int assigned = 0;
            int rackBusDevs = 0;
            int rackDevs = 0;
            for (int t = 0; t < base::kTracks; ++t)
            {
                const auto ti = static_cast<std::size_t>(t);
                const auto& tr = scRef.tracks[ti];
                if (! tr.playback.sample.empty() || tr.type != model::TrackType::Sample)
                    ++assigned;
                rackDevs += trackDeviceCount(tr);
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

    for (int r = 0; r < base::kRacks; ++r)
    {
        const auto ri = static_cast<std::size_t>(r);
        const auto& rb = p.scenes[ri].bus;
        auto& rack = st.racks[ri];
        // Single rack-meter truth: UiSync owns the instantaneous levels and mute/volume gating; the decaying
        // numeric holds live in EngineFeeds (GuiHost no longer overwrites state.rackPeakHold from the feeds).
        const bool silenced = feed == nullptr || rb.mute || rb.volume <= 0;
        const float maxPeak = (feed != nullptr && ! silenced) ? std::max(feed->rackPeak[r][0], feed->rackPeak[r][1])
                                                              : 0.0f;
        const float db = maxPeak > 1e-6f ? std::max(-120.0f, 20.0f * std::log10(maxPeak)) : -120.0f;
        rack.levelDb = db;
        rack.peakDb = db;
        rack.grDb = (feed != nullptr && ! silenced && std::isfinite(feed->rackGrDb[r])) ? feed->rackGrDb[r] : 0.0f;
    }

    if (cache != nullptr)
    {
        cache->projectRevision = projectRevision;
        cache->scene = viewScene;
        cache->inputs = inputs;
        cache->inputsRevision = inputsRevision;
        cache->valid = true;
    }

    double bpm = feed != nullptr && feed->bpm > 0 ? static_cast<double>(feed->bpm) : p.settings.tempo;
    // The followed source (midi_rt::SyncSource order): its badge, lost state and tempo (UID-630).
    static constexpr std::string_view kSyncBadges[] = {{}, "LINK", "MIDI", "MIDI", "AUDIO"};
    const auto source = feed != nullptr ? static_cast<std::size_t>(feed->syncSource) : 0;
    st.syncBadge = source < std::size(kSyncBadges) ? kSyncBadges[source] : std::string_view {};
    st.syncLost = feed != nullptr && ! st.syncBadge.empty() && feed->syncLost;
    if (feed != nullptr && ! st.syncBadge.empty() && feed->syncBpm > 0)
        bpm = static_cast<double>(feed->syncBpm);
    st.bpm.format("%.1f", bpm);
    st.playing = feed != nullptr && feed->playing;
    st.sceneTriggeredMask = feed != nullptr ? feed->sceneTriggeredMask : 0u;
    st.activeRacksMask = feed != nullptr ? feed->activeRacksMask : 0u;
    st.playingRacksMask = feed != nullptr ? feed->playingRacksMask : 0u;
    st.sleepingRacksMask = feed != nullptr ? feed->sleepingRacksMask : 0u;
    st.busSleepMask = feed != nullptr ? feed->busSleepMask : 0u;
    if (feed != nullptr)
    {
        // BAR : BEAT : STEP of the transport (4/4, 16th steps), 1-based.
        const double ppq = feed->ppq > 0 ? feed->ppq : 0.0;
        const auto steps = static_cast<long long>(std::floor(ppq * 4.0));
        st.position.format("%03lld:%02lld:%02lld", steps / 16 + 1, steps / 4 % 4 + 1, steps % 4 + 1); // lint-ok: 4/4
        // PR-D2 D-14: SEQUENCE FOLLOW — only auto-track the playhead bar when explicitly enabled (default OFF)
        // and no step key is held for parameter locking.
        if (st.sequenceFollow && feed->playing && viewScene == playingScene && st.effectiveStepHeldMask() == 0 &&
            feed->ppq >= 0.0)
        {
            const int playingPat = feed->pattern & (base::kPatterns - 1);
            const int patLen = std::clamp(scene.patterns[static_cast<std::size_t>(playingPat)].length,
                                          base::kMinPatternSteps, base::kStepsPerPattern);
            const int maxBars = std::clamp((patLen + 15) / 16, 1, 4);
            const double stepPos = heardPatternStep(feed->heardPpq, feed->patternStartPpq, feed->ppq);
            const long long whole = static_cast<long long>(std::floor(stepPos));
            const int playStep0 = static_cast<int>(((whole % patLen) + patLen) % patLen);
            st.shownBar = std::clamp(playStep0 / 16, 0, maxBars - 1);
        }
    }
    st.masterGain = dsp::GainLaw::masterGain(p.settings.masterVolume);
    st.xyFxActive = feed != nullptr && feed->xyFxActive;

    constexpr float kDspBudgetWarnThreshold = 0.80f;
    constexpr float kDspBudgetClearThreshold = 0.70f;
    constexpr std::string_view kDspBudgetNotice = "DSP budget >= 80% \xE2\x80\x94 voice/FX governor active";
    if (feed != nullptr && std::isfinite(feed->dspLoad) && feed->dspLoad >= kDspBudgetWarnThreshold)
    {
        if (! st.dspBudgetWarned)
        {
            st.dspBudgetWarned = true;
            st.notice.set(kDspBudgetNotice);
            st.pendingNoticeToast = true;
        }
    }
    else if (feed == nullptr ||
             (! feed->dspHigh && (! std::isfinite(feed->dspLoad) || feed->dspLoad < kDspBudgetClearThreshold)))
    {
        if (st.dspBudgetWarned)
        {
            st.dspBudgetWarned = false;
            if (st.notice.view() == kDspBudgetNotice)
                st.notice.set({});
        }
    }
}

void fillUiState(gui::UiState& st, const model::Project& p, const engine::UiFeed* feed,
                 const gui::popups::InputSourcesView* inputs, UiSyncCache* cache,
                 std::uint64_t projectRevision, const edit::CommandBus& bus) noexcept
{
    fillUiState(st, p, feed, inputs, cache, projectRevision, bus.dirty());
}

void fillUiState(gui::UiState& st, const model::Project& p, const engine::UiFeed* feed,
                 const gui::popups::InputSourcesView* inputs, UiSyncCache* cache,
                 std::uint64_t projectRevision, const edit::CommandBus* bus) noexcept
{
    fillUiState(st, p, feed, inputs, cache, projectRevision, bus != nullptr ? bus->dirty() : false);
}

void supplyFeeds(gui::EngineFeeds& feeds, const engine::UiFeed& feed) noexcept
{
    viewmodel::MeterSnapshot m;
    for (int t = 0; t < base::kTracks; ++t)
        for (int c = 0; c < 2; ++c)
            m.trackPeak[static_cast<std::size_t>(t)][static_cast<std::size_t>(c)] = feed.peak[t][c];
    for (int c = 0; c < 2; ++c)
    {
        m.sendPeak[static_cast<std::size_t>(c)] = feed.peak[base::kTracks][c];
        m.sendBPeak[static_cast<std::size_t>(c)] = feed.peak[base::kTracks + 1][c];
        m.masterPeak[static_cast<std::size_t>(c)] = feed.peak[base::kTracks + 2][c];
        m.headphonePeak[static_cast<std::size_t>(c)] = feed.headphonePeak[c];
    }
    for (int r = 0; r < base::kRacks; ++r)
    {
        const auto ri = static_cast<std::size_t>(r);
        for (int c = 0; c < 2; ++c)
            m.rackPeak[ri][static_cast<std::size_t>(c)] = feed.rackPeak[r][c];
        m.rackGrDb[ri] = std::isfinite(feed.rackGrDb[r]) ? feed.rackGrDb[r] : 0.0f;
    }
    viewmodel::PlayheadSnapshot ph;
    ph.trackPosition = feed.position;
    feeds.supply(m, ph);
}

double heardPatternStep(double heardPpq, double patternStartPpq, double ppq) noexcept
{
    if (heardPpq > 0.0 || patternStartPpq > 0.0)
        return (heardPpq - patternStartPpq) * 4.0;
    return ppq * 4.0;
}
} // namespace app
