// The touch strip in the engine (RIB-001…007/010, FX-095; ported from v1 engine/ribbon/RibbonEngine): the four
// modes PITCH → REPEAT → USER1 → USER2, HOLD, the pad rule and the LED mask, on the audio thread, inside the block:
//
//   step 1   setMode / setHold / setItem / setPitchRange / setApplyTo   typed setters (panel, project settings)
//            onStrip(position, contact), onPadPressure(pad, pressure, pads), onPitchBend(track, value14)
//                                        the strip stream (the platform's strip reader through the bridge)
//   step 6   collect(ctx, router)        REPEAT hits for the held pads → the router, before it sorts the block
//            observe(events, pads)       after the router: the held pads (On / Off from pads), the selected track
//            publish(matrix)             before ModMatrix::applyBlock: PITCH = ModSource::Ribbon Offset on
//                                        playback.pitch, USER items = Override on their targets, of the target tracks;
//                                        incoming pitch bend (PITCH mode only, RIB-007) = ModSource::PitchBend Offset
//
// Laws (model/RibbonLaw.h): PITCH centre 64 = 0, linear to bottomCent / topCent (−200 / +200, RIB-002); REPEAT zones
// 1/4 … 1/32 from the bottom (RIB-003, our choice); USER value = bottom + (top − bottom) · position / 127 (RIB-004).
//
// Targets (our choices where the spec is silent):
//   - The strip acts while a pad is held (RIB-010); touching first and pressing a pad later applies too. A held pad =
//     a pad press the router routed to a track (PLAY / TRACK: its track, SLICE / SCALE: the selected track); MUTE
//     pads make no sound and are not held. With the preference ribbon.applyTo = SELECTED / ALL, PITCH and USER act on
//     the selected track / every track without a held pad.
//   - Release (no HOLD) springs back: the ribbon's contributions are cleared, the destinations return to their base
//     (stored or locked) value. A pad released while the strip is touched releases its track the same way.
//   - HOLD (RIB-005): the last value stays after the strip is released; the tracks that received it under HOLD keep
//     it even when their pads are released, and pads pressed later receive it too. HOLD off releases everything; a
//     MODE change cancels HOLD (and the UI turns the HOLD lamp off).
//   - REPEAT repeats the held pads when any pad is held (RIB-003, preserving pressure, scale semitones, and slice
//     locks); when no pad is held, it falls back to ribbon.applyTo (HeldPads = none, SelectedTrack = selected track,
//     AllTracks = all 16 tracks, with nominal velocity 100 when never pressed), also under HOLD (the latched rate).
//     Running: hits on the pattern's grid (k · interval from the pass start, every pass start a grid line: odd lengths,
//     CONTINUE switches; the sequencer's frame rounding); stopped: free-running from the moment REPEAT became active
//     (first hit one interval later; the pad hit itself is the first note). A rate change applies from the last hit.
//     A pad newly held skips repeats within half an interval of its own hit (no flam).
//   - Running with REPEAT engaged (touched or latched), a pad press is quantised (quantizePadHits): it does not sound
//     itself, never at once and never late: its first note is the next grid line the render has not reached yet,
//     on that line's frame. A press lifted before its line still plays that one note.
//     Velocity = the pad's last pressure (pressure 0 → 1), the hit's velocity until a pressure arrives (RIB-003).
//     A repeat replays the last pad hit of its track: its scale note (SCALE pad mode: the hit's semitones) and, in
//     the track source, its slice (SLICE pad mode). With REC armed the sequencer records the repeats (RIB-008, ours).
//
// Real-time: fixed arrays, no allocation, no locks, no virtual call; publish() touches the matrix only when the
// strip's output changed.
#pragma once

#include "engine/BlockContext.h"
#include "engine/mod/ModMatrix.h"
#include "engine/mod/StripPluginMod.h"
#include "engine/notes/NoteEvent.h"
#include "engine/notes/TrackSettings.h"
#include "model/Enums.h"
#include "model/RibbonLaw.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>

namespace engine::mod
{
using RibbonMode = model::ribbon::Mode;
using RibbonApplyTo = model::ribbon::ApplyTo;
using RibbonRepeatZones = model::ribbon::RepeatZones;
using RibbonRepeatPriority = model::ribbon::RepeatPriority;

enum class RibbonPlugKind : std::uint8_t
{
    Catalogue = 0,
    ClapTrack = 1,
    ClapFx = 2,
    MidiCc = 3
};

struct RibbonItem
{
    params::ParamId target = kNoDest; // kNoDest = empty slot
    float bottom01 = 0.0f, top01 = 1.0f;
    RibbonPlugKind plugKind = RibbonPlugKind::Catalogue;
    std::uint8_t ccNo = 0;
    std::uint8_t channel = 0; // 0 = track default, 1..16 explicit
    std::uint8_t flags = 0;   // bit 0: modulatable hint, bit 1: stepped
    std::uint16_t scope = 0;  // FX slot 0..173
    std::uint32_t clapId = 0; // CLAP param_id
};

class Ribbon
{
public:
    using Mode = RibbonMode;
    using ApplyTo = RibbonApplyTo;
    using RepeatZones = RibbonRepeatZones;
    using RepeatPriority = RibbonRepeatPriority;
    using UserItem = RibbonItem;
    static constexpr int kMaxHits = kTracks; // REPEAT: ≤ 1 hit per track per block (1/32 at 300 BPM = 1102 frames)
    static constexpr int kMaxOut = 1 + model::ribbon::kUserItems; // per track: the pitch offset or 8 USER items

    // ---- message thread (engine set-up) ----
    void prepare(double sampleRate) noexcept;

    // ---- audio thread ----
    void onStrip(int position, bool contact) noexcept;
    // A pad's pressure, routed like a press (NoteRouter): PLAY / TRACK = the pad's track, SLICE / SCALE = the selected
    // track, MUTE = none.
    void onPadPressure(int pad, int pressure, const notes::PadState& pads) noexcept;
    void onPressure(int track, int pressure) noexcept;
    void onPitchBend(int track, int value14) noexcept; // RIB-007, MID-032; 8192 = centre
    void setFocusedRack(int rack) noexcept { focusedRack_ = rack & (kScenes - 1); }
    int focusedRack() const noexcept { return focusedRack_; }
    void setMode(Mode) noexcept; // a change cancels HOLD (RIB-005)
    void setHold(bool) noexcept;
    void setApplyTo(ApplyTo) noexcept;
    void setRepeatZones(RepeatZones) noexcept;
    void setRepeatPriority(RepeatPriority) noexcept;
    void setPitchRange(int bottomCents, int topCents) noexcept;
    void setItem(int set, int item, const UserItem&) noexcept;

    // Step 5's timing (BlockBuffers::timing; the current pattern's pass length in quarters): the grid REPEAT follows
    // while running. Never called (tests): the plain PPQ grid from 0.
    void setGrid(double patternStartPpq, double lengthQuarters, bool boundary, double boundaryPpq,
                 bool preCount) noexcept;
    // Step 6, before collect: with REPEAT engaged and the transport running, takes this block's pad presses out of the
    // router (Router: NoteRouter's takePending) — each one's first note becomes its track's next grid hit.
    template <class Router> void quantizePadHits(const BlockContext& ctx, Router& router) noexcept
    {
        if (! quantizing(ctx))
            return;
        router.takePending(
            [&](const notes::NoteEvent& e)
            {
                if (e.source != notes::NoteSource::Pad || e.kind != notes::NoteKind::On || e.track >= kTracks ||
                    (e.rack & (kScenes - 1)) != focusedRack_)
                    return false;
                deferPress(e);
                return true;
            });
    }
    // Step 6, before the router: this block's REPEAT hits (frame-accurate), at most kMaxHits; returns the count.
    void stopRepeats() noexcept;
    int collectHits(const BlockContext&, std::span<notes::NoteEvent, kMaxHits> out) noexcept;
    template <class Sink> // NoteRouter (push(const NoteEvent&) → bool) or a test sink
    void collect(const BlockContext& ctx, Sink& sink) noexcept
    {
        std::array<notes::NoteEvent, kMaxHits> hits;
        const int n = collectHits(ctx, hits);
        for (int i = 0; i < n; ++i)
            if (! sink.push(hits[static_cast<std::size_t>(i)]))
                ++dropped_;
    }
    // Step 6, before router_.process(): PITCH NoteKind::Bend (±2.0 st) and USER MidiCc NoteKind::Cc for Plugin tracks.
    template <class Sink>
    void collectExpression(const BlockContext& ctx, Sink& sink, std::uint16_t pluginTracksMask = 0xFFFFu) noexcept;
    // Step 7, in Engine::stepModulation(): USER1/USER2 ClapTrack and ClapFx StripPlugMod events with spring-back
    // release.
    template <class TrackPush, class FxPush>
    void collectStripMods(TrackPush&& pushTrack, FxPush&& pushFx, std::uint16_t pluginTracksMask = 0xFFFFu) noexcept;
    // Step 6, after the router: the block's applied events (held pads) and the pad state (selected track).
    void observe(std::span<const notes::NoteEvent> events, const notes::PadState& pads) noexcept;
    // Before ModMatrix::applyBlock: the changes of the strip's contributions (set / clear of the Ribbon and PitchBend
    // sources). Matrix = ModMatrix (or a test double with the same set / clear signatures).
    template <class Matrix> void publish(Matrix& matrix) noexcept;

    // ---- inspection (audio thread; tests, benches, the LED mask for a LampSink) ----
    Mode mode() const noexcept { return mode_; }
    bool hold() const noexcept { return hold_; }
    RepeatZones repeatZones() const noexcept { return repeatZones_; }
    RepeatPriority repeatPriority() const noexcept { return repeatPriority_; }
    bool contact() const noexcept { return contact_; }
    int position() const noexcept { return position_; }
    int effectivePosition() const noexcept; // touched, or latched under HOLD; −1 = none
    std::uint16_t heldTracks() const noexcept { return held_; }
    std::uint16_t targetTracks() const noexcept { return targets_; } // PITCH / USER act on these
    std::uint8_t ledMask() const noexcept;                           // RIB-006 (model::ribbon::ledMask)
    bool repeating() const noexcept { return repeatActive_; }
    double repeatIntervalFrames(double bpm) const noexcept; // the current zone's interval (0 = not REPEAT)
    float pitchCents() const noexcept;                      // the PITCH law at the effective position
    const UserItem& item(int set, int item) const noexcept
    {
        return items_[static_cast<std::size_t>(set & 1)]
                     [static_cast<std::size_t>(item & (model::ribbon::kUserItems - 1))];
    }
    std::uint64_t droppedHits() const noexcept { return dropped_; }
    std::uint64_t matrixRefusals() const noexcept { return refused_; } // set() refused (no free destination slot)

    // ---- SCRATCH mode (C28) ----
    bool scratchActive() const noexcept { return mode_ == Mode::Scratch && effectivePosition() >= 0; }
    float scratchPos01() const noexcept
    {
        const int p = effectivePosition();
        return p >= 0 ? static_cast<float>(p) / 127.0f : 0.0f;
    }
    bool scratchContact() const noexcept { return contact_; }
    bool scratchHold() const noexcept { return hold_; }
    std::uint16_t scratchTargets() const noexcept { return mode_ == Mode::Scratch ? targets_ : 0; }
    void setScratchLaw(bool direct) noexcept { scratchDirect_ = direct; }
    bool scratchDirect() const noexcept { return scratchDirect_; }

private:
    struct Out
    {
        params::ParamId dest = kNoDest;
        float value = 0.0f;
        bool override = false;
    };
    // The wanted contributions of every target track (≤ kMaxOut), from mode / position / items.
    int wanted(std::array<Out, kMaxOut>& out) const noexcept;
    std::uint16_t repeatTargets() const noexcept;
    std::uint16_t computeTargets() const noexcept;
    void changed() noexcept { dirty_ = true; }
    bool quantizing(const BlockContext&) const noexcept;
    void deferPress(const notes::NoteEvent&) noexcept;
    double gridAfter(double ppq, double quarters) const noexcept; // the first grid line ≥ ppq
    void releaseAll() noexcept; // HOLD off / mode change: nothing latched, nothing sticky

    static constexpr params::ParamId pitchId_ = params::ParamId::PlaybackPitch;
    double sampleRate_ = base::kEngineRate;

    Mode mode_ = Mode::Pitch;
    ApplyTo applyTo_ = ApplyTo::HeldPads;
    RepeatZones repeatZones_ = RepeatZones::Four;
    RepeatPriority repeatPriority_ = RepeatPriority::HeldFirst;
    bool hold_ = false, contact_ = false, latched_ = false, scratchDirect_ = false;
    int position_ = model::ribbon::kCentre, latchedPosition_ = model::ribbon::kCentre;
    int bottomCents_ = -200, topCents_ = 200;
    std::array<std::array<UserItem, model::ribbon::kUserItems>, model::ribbon::kUserSets> items_{};

    // Pads (observe): presses minus releases per track, the hit velocity, the last pressure (−1 = none yet).
    std::array<std::uint8_t, kTracks> heldCount_{};
    std::array<std::uint8_t, kTracks> velocity_{};
    std::array<std::int8_t, kTracks> semitones_{}; // the held pad's note (SCALE pad mode): the repeats play it too
    std::array<std::int16_t, kTracks> pressure_{};
    std::array<double, kTracks> sincePress_{}; // frames since the pad's own hit (REPEAT no-flam rule)
    std::uint16_t held_ = 0, sticky_ = 0, targets_ = 0;
    std::uint8_t selected_ = 0;

    // REPEAT.
    std::uint16_t stoppedRepeats_ = 0; // held pads silenced by STOP, until a fresh pad or strip press
    bool repeatActive_ = false;
    double phase_ = 0.0; // frames since the last repeat hit (or since REPEAT became active)
    std::uint64_t dropped_ = 0;
    struct Grid
    {
        double start = 0.0, lengthQ = 0.0; // a pass start and length (0 = no wrap: the PPQ grid from `start`)
    };
    Grid grid_{}, before_{}; // this block's pattern, the previous block's (before a boundary)
    bool gridBoundary_ = false, gridPreCount_ = false;
    double boundaryPpq_ = 0.0;
    double lastQuarters_ = 1.0;  // the rate of the last engaged block (a deferred press after the release)
    std::uint16_t deferred_ = 0; // quantised presses whose first note is still to come
    // The SLICE pad's slice of a quantised press (its lock bank lasts two blocks): the track's repeats carry it.
    static constexpr int kSliceSlot = static_cast<int>(model::LockSlot::Slice);
    std::array<std::array<float, model::kLockSlotCount>, kTracks> sliceValues_{};
    std::array<notes::LockSet, kTracks> sliceLock_{};
    std::uint16_t sliceMask_ = 0;

    // Published contributions (publish's diff).
    std::array<std::array<Out, kMaxOut>, kTracks> pub_{};
    std::array<std::uint8_t, kTracks> pubCount_{};
    std::uint16_t pubMask_ = 0, retry_ = 0;
    std::array<float, kTracks> bend_{}, bendPub_{}; // pitch bend offsets (normalised) wanted / published
    std::uint16_t bendMask_ = 0, bendPubMask_ = 0;
    std::array<float, kTracks> lastBend_{}; // Plugin Bend hysteresis (semitones)
    std::uint16_t lastBendMask_ = 0;
    std::uint8_t lastBendRack_ = 0;
    std::array<std::array<std::int16_t, kTracks>, model::ribbon::kUserItems> lastCc_{}; // 0 = unset, ccVal + 1
    struct ActiveStripPlug
    {
        RibbonPlugKind kind = RibbonPlugKind::Catalogue;
        std::uint32_t clapId = 0;
        std::uint16_t fxSlot = 0;
        std::uint16_t trackMask = 0;
        std::uint8_t rack = 0;
        std::uint8_t flags = 0;
        bool fxActive = false;
        std::array<float, kTracks> trackLastVal{};
        float fxLastVal = -1.0f;
    };
    std::array<ActiveStripPlug, model::ribbon::kUserItems> activePlugMod_{};
    bool dirty_ = true, bendDirty_ = false;
    int focusedRack_ = 0;
    std::uint64_t refused_ = 0;
};

template <class Matrix> void Ribbon::publish(Matrix& matrix) noexcept
{
    if (dirty_ || retry_ != 0)
    {
        std::uint16_t retry = 0;
        std::array<Out, kMaxOut> allWant{};
        const int allWantN = wanted(allWant);
        std::array<Out, kMaxOut> trackWant{};
        std::array<Out, kMaxOut> busWant{};
        int trackWantN = 0, busWantN = 0;
        for (int i = 0; i < allWantN; ++i)
        {
            const Out& w = allWant[static_cast<std::size_t>(i)];
            if (params::spec(w.dest).scope != params::ParamScope::Track)
                busWant[static_cast<std::size_t>(busWantN++)] = w;
            else
                trackWant[static_cast<std::size_t>(trackWantN++)] = w;
        }
        for (int t = 0; t < kTracks; ++t)
        {
            const auto bit = static_cast<std::uint16_t>(1u << t);
            const bool inTargets = (targets_ & bit) != 0, again = (retry_ & bit) != 0;
            const bool hasBusHere = (t == 0 && busWantN > 0);
            if (! inTargets && ! hasBusHere && ! (pubMask_ & bit))
                continue;
            std::array<Out, kMaxOut> want{};
            int n = 0;
            if (inTargets)
                for (int i = 0; i < trackWantN; ++i)
                    want[static_cast<std::size_t>(n++)] = trackWant[static_cast<std::size_t>(i)];
            if (hasBusHere)
                for (int i = 0; i < busWantN; ++i)
                    want[static_cast<std::size_t>(n++)] = busWant[static_cast<std::size_t>(i)];
            auto& pub = pub_[static_cast<std::size_t>(t)];
            const int had = pubCount_[static_cast<std::size_t>(t)];
            bool sameDests = had == n; // the usual case: the finger moved, the destinations did not
            for (int i = 0; i < n && sameDests; ++i)
                sameDests = pub[static_cast<std::size_t>(i)].dest == want[static_cast<std::size_t>(i)].dest;
            if (! sameDests)
                for (int i = 0; i < had; ++i) // released destinations
                {
                    bool kept = false;
                    for (int j = 0; j < n && ! kept; ++j)
                        kept = want[static_cast<std::size_t>(j)].dest == pub[static_cast<std::size_t>(i)].dest;
                    if (! kept)
                        matrix.clear(t, pub[static_cast<std::size_t>(i)].dest, ModSource::Ribbon);
                }
            for (int j = 0; j < n; ++j)
            {
                const Out& w = want[static_cast<std::size_t>(j)];
                bool same = false;
                if (sameDests)
                    same = pub[static_cast<std::size_t>(j)].value == w.value &&
                           pub[static_cast<std::size_t>(j)].override == w.override;
                else
                    for (int i = 0; i < had && ! same; ++i)
                        same = pub[static_cast<std::size_t>(i)].dest == w.dest &&
                               pub[static_cast<std::size_t>(i)].value == w.value &&
                               pub[static_cast<std::size_t>(i)].override == w.override;
                if ((! same || again) && ! matrix.set(t, w.dest, ModSource::Ribbon,
                                                      w.override ? ModKind::Override : ModKind::Offset, w.value))
                {
                    ++refused_;
                    retry = static_cast<std::uint16_t>(retry | bit);
                }
                pub[static_cast<std::size_t>(j)] = w;
            }
            pubCount_[static_cast<std::size_t>(t)] = static_cast<std::uint8_t>(n);
            pubMask_ = static_cast<std::uint16_t>(n > 0 ? (pubMask_ | bit) : (pubMask_ & ~bit));
        }
        retry_ = retry;
        dirty_ = false;
    }
    if (bendDirty_)
    {
        bendDirty_ = false;
        for (int t = 0; t < kTracks; ++t)
        {
            const auto bit = static_cast<std::uint16_t>(1u << t);
            const bool want = (bendMask_ & bit) != 0, had = (bendPubMask_ & bit) != 0;
            if (want && (! had || bendPub_[static_cast<std::size_t>(t)] != bend_[static_cast<std::size_t>(t)]))
            {
                if (matrix.set(t, pitchId_, ModSource::PitchBend, ModKind::Offset, bend_[static_cast<std::size_t>(t)]))
                {
                    bendPub_[static_cast<std::size_t>(t)] = bend_[static_cast<std::size_t>(t)];
                    bendPubMask_ = static_cast<std::uint16_t>(bendPubMask_ | bit);
                }
                else
                {
                    ++refused_;
                    bendDirty_ = true; // retried next block
                }
            }
            else if (! want && had)
            {
                matrix.clear(t, pitchId_, ModSource::PitchBend);
                bendPubMask_ = static_cast<std::uint16_t>(bendPubMask_ & ~bit);
            }
        }
    }
}

template <class Sink>
void Ribbon::collectExpression(const BlockContext& ctx, Sink& sink, std::uint16_t pluginTracksMask) noexcept
{
    (void)ctx;
    const int p = effectivePosition();
    const bool pitchEngaged = (mode_ == Mode::Pitch && p >= 0);
    const std::uint16_t activeTargets = (p >= 0 && mode_ != Mode::Repeat) ? computeTargets() : 0;
    const std::uint16_t wantPitchTargets =
        pitchEngaged ? static_cast<std::uint16_t>(activeTargets & pluginTracksMask) : 0;

    float bendSemis = 0.0f;
    if (pitchEngaged)
    {
        bendSemis = pitchCents() / 100.0f;
        if (! std::isfinite(bendSemis))
            bendSemis = 0.0f;
        bendSemis = std::clamp(bendSemis, -2.0f, 2.0f);
    }

    for (int t = 0; t < kTracks; ++t)
    {
        const auto bit = static_cast<std::uint16_t>(1u << t);
        const bool had = (lastBendMask_ & bit) != 0;
        const bool keepSameRack = pitchEngaged && (lastBendRack_ == focusedRack_) && ((wantPitchTargets & bit) != 0);
        if (had && ! keepSameRack)
        {
            notes::NoteEvent rel{};
            rel.rack = lastBendRack_;
            rel.track = static_cast<std::uint8_t>(t);
            rel.kind = notes::NoteKind::Bend;
            rel.source = notes::NoteSource::Pad;
            rel.frame = 0;
            rel.value = 0.0f;
            if (sink.push(rel))
            {
                lastBend_[static_cast<std::size_t>(t)] = 0.0f;
                lastBendMask_ = static_cast<std::uint16_t>(lastBendMask_ & ~bit);
            }
            else
            {
                ++dropped_;
            }
        }
    }

    if (pitchEngaged)
    {
        for (int t = 0; t < kTracks; ++t)
        {
            const auto bit = static_cast<std::uint16_t>(1u << t);
            if ((wantPitchTargets & bit) == 0)
                continue;
            if ((lastBendMask_ & bit) != 0 && lastBendRack_ != focusedRack_)
                continue;
            const auto ti = static_cast<std::size_t>(t);
            if (bendSemis != lastBend_[ti])
            {
                notes::NoteEvent ev{};
                ev.rack = static_cast<std::uint8_t>(focusedRack_);
                ev.track = static_cast<std::uint8_t>(t);
                ev.kind = notes::NoteKind::Bend;
                ev.source = notes::NoteSource::Pad;
                ev.frame = 0;
                ev.value = bendSemis;
                if (sink.push(ev))
                {
                    lastBend_[ti] = bendSemis;
                    lastBendRack_ = static_cast<std::uint8_t>(focusedRack_);
                    lastBendMask_ =
                        static_cast<std::uint16_t>(bendSemis != 0.0f ? (lastBendMask_ | bit) : (lastBendMask_ & ~bit));
                }
                else
                {
                    ++dropped_;
                }
            }
        }
    }

    const bool userEngaged = (p >= 0) && (mode_ == Mode::User1 || mode_ == Mode::User2);
    if (! userEngaged)
    {
        for (auto& row : lastCc_)
            row.fill(0);
        return;
    }
    const int setIdx = mode_ == Mode::User1 ? 0 : 1;
    const std::uint16_t ccTargets = static_cast<std::uint16_t>(activeTargets & pluginTracksMask);
    for (int s = 0; s < model::ribbon::kUserItems; ++s)
    {
        const auto si = static_cast<std::size_t>(s);
        const UserItem& it = items_[static_cast<std::size_t>(setIdx)][si];
        if (it.plugKind != RibbonPlugKind::MidiCc || it.ccNo > 119)
        {
            lastCc_[si].fill(0);
            continue;
        }
        float norm = model::ribbon::userValue(p, it.bottom01, it.top01);
        if (! std::isfinite(norm))
            norm = 0.0f;
        norm = std::clamp(norm, 0.0f, 1.0f);
        const int ccVal = std::clamp(static_cast<int>(std::lround(norm * 127.0f)), 0, 127);
        const std::int16_t ccToken = static_cast<std::int16_t>(ccVal + 1);
        const std::uint8_t ch =
            (it.channel >= 1 && it.channel <= base::kMidiChannels) ? static_cast<std::uint8_t>(it.channel - 1) : 0;
        for (int t = 0; t < kTracks; ++t)
        {
            const auto ti = static_cast<std::size_t>(t);
            if ((ccTargets & (1u << t)) == 0)
            {
                lastCc_[si][ti] = 0;
                continue;
            }
            if (lastCc_[si][ti] != ccToken)
            {
                notes::NoteEvent ev{};
                ev.rack = static_cast<std::uint8_t>(focusedRack_);
                ev.track = static_cast<std::uint8_t>(t);
                ev.kind = notes::NoteKind::Cc;
                ev.source = notes::NoteSource::Pad;
                ev.frame = 0;
                ev.key = it.ccNo;
                ev.channel = ch;
                ev.value = static_cast<float>(ccVal);
                if (sink.push(ev))
                    lastCc_[si][ti] = ccToken;
                else
                    ++dropped_;
            }
        }
    }
}

template <class TrackPush, class FxPush>
void Ribbon::collectStripMods(TrackPush&& pushTrack, FxPush&& pushFx, std::uint16_t pluginTracksMask) noexcept
{
    const int p = effectivePosition();
    const bool userEngaged = (p >= 0) && (mode_ == Mode::User1 || mode_ == Mode::User2);
    const int setIdx = mode_ == Mode::User1 ? 0 : 1;
    const std::uint16_t activeTargets = userEngaged ? computeTargets() : 0;
    const std::uint16_t wantTracks = static_cast<std::uint16_t>(activeTargets & pluginTracksMask);

    for (int s = 0; s < model::ribbon::kUserItems; ++s)
    {
        const auto si = static_cast<std::size_t>(s);
        auto& prev = activePlugMod_[si];
        const UserItem& it = items_[static_cast<std::size_t>(setIdx)][si];
        const bool isClapTrack = userEngaged && it.plugKind == RibbonPlugKind::ClapTrack;
        const bool isClapFx =
            userEngaged && it.plugKind == RibbonPlugKind::ClapFx && it.scope < base::kTotalFxChainSlots;

        if (prev.kind == RibbonPlugKind::ClapTrack && prev.trackMask != 0)
        {
            for (int t = 0; t < kTracks; ++t)
            {
                const auto bit = static_cast<std::uint16_t>(1u << t);
                if ((prev.trackMask & bit) == 0)
                    continue;
                const bool stillSame = isClapTrack && (prev.rack == focusedRack_) && (prev.clapId == it.clapId) &&
                                       ((wantTracks & bit) != 0);
                if (! stillSame)
                {
                    StripPlugMod rel{};
                    rel.clapId = prev.clapId;
                    rel.value01 = 0.0f;
                    rel.base01 = 0.0f;
                    rel.kind = (prev.flags & 1u) != 0 ? StripPlugKind::Mod : StripPlugKind::Value;
                    rel.scope = StripPlugScope::TrackInstrument;
                    rel.scene = prev.rack;
                    rel.track = static_cast<std::uint8_t>(t);
                    rel.fxSlot = 0;
                    rel.channel = 0;
                    rel.flags =
                        static_cast<std::uint8_t>(kStripModRelease | ((prev.flags & 2u) != 0 ? kStripModStepped : 0u));
                    pushTrack(static_cast<int>(prev.rack), t, rel);
                    prev.trackMask = static_cast<std::uint16_t>(prev.trackMask & ~bit);
                    prev.trackLastVal[static_cast<std::size_t>(t)] = -1.0f;
                }
            }
        }

        bool deferCrossRackFx = false;
        if (prev.kind == RibbonPlugKind::ClapFx && prev.fxActive)
        {
            const bool stillSameFx =
                isClapFx && (prev.rack == focusedRack_) && (prev.clapId == it.clapId) && (prev.fxSlot == it.scope);
            if (! stillSameFx)
            {
                if (isClapFx && prev.fxSlot == it.scope && prev.rack != focusedRack_)
                    deferCrossRackFx = true; // let prev.rack drain release before new rack writes targetSceneFx
                StripPlugMod rel{};
                rel.clapId = prev.clapId;
                rel.value01 = 0.0f;
                rel.base01 = 0.0f;
                rel.kind = (prev.flags & 1u) != 0 ? StripPlugKind::Mod : StripPlugKind::Value;
                rel.scope = StripPlugScope::FxSlot;
                rel.scene = prev.rack;
                rel.track = 0;
                rel.fxSlot = prev.fxSlot;
                rel.channel = 0;
                rel.flags =
                    static_cast<std::uint8_t>(kStripModRelease | ((prev.flags & 2u) != 0 ? kStripModStepped : 0u));
                pushFx(static_cast<int>(prev.fxSlot), rel);
                prev.fxActive = false;
                prev.fxLastVal = -1.0f;
            }
        }

        if (isClapTrack && wantTracks != 0)
        {
            float val01 = model::ribbon::userValue(p, it.bottom01, it.top01);
            if (! std::isfinite(val01))
                val01 = 0.0f;
            val01 = std::clamp(val01, 0.0f, 1.0f);
            for (int t = 0; t < kTracks; ++t)
            {
                const auto bit = static_cast<std::uint16_t>(1u << t);
                if ((wantTracks & bit) == 0)
                    continue;
                const auto ti = static_cast<std::size_t>(t);
                if ((prev.trackMask & bit) == 0 || prev.trackLastVal[ti] != val01)
                {
                    StripPlugMod ev{};
                    ev.clapId = it.clapId;
                    ev.value01 = val01;
                    ev.base01 = 0.0f;
                    ev.kind = (it.flags & 1u) != 0 ? StripPlugKind::Mod : StripPlugKind::Value;
                    ev.scope = StripPlugScope::TrackInstrument;
                    ev.scene = static_cast<std::uint8_t>(focusedRack_);
                    ev.track = static_cast<std::uint8_t>(t);
                    ev.fxSlot = 0;
                    ev.channel = it.channel;
                    ev.flags =
                        static_cast<std::uint8_t>(kStripModActive | ((it.flags & 2u) != 0 ? kStripModStepped : 0u));
                    pushTrack(focusedRack_, t, ev);
                    prev.trackLastVal[ti] = val01;
                    prev.trackMask = static_cast<std::uint16_t>(prev.trackMask | bit);
                }
            }
            prev.kind = RibbonPlugKind::ClapTrack;
            prev.clapId = it.clapId;
            prev.rack = static_cast<std::uint8_t>(focusedRack_);
            prev.flags = it.flags;
        }
        else if (isClapFx && ! deferCrossRackFx)
        {
            float val01 = model::ribbon::userValue(p, it.bottom01, it.top01);
            if (! std::isfinite(val01))
                val01 = 0.0f;
            val01 = std::clamp(val01, 0.0f, 1.0f);
            if (! prev.fxActive || prev.fxLastVal != val01)
            {
                StripPlugMod ev{};
                ev.clapId = it.clapId;
                ev.value01 = val01;
                ev.base01 = 0.0f;
                ev.kind = (it.flags & 1u) != 0 ? StripPlugKind::Mod : StripPlugKind::Value;
                ev.scope = StripPlugScope::FxSlot;
                ev.scene = static_cast<std::uint8_t>(focusedRack_);
                ev.track = 0;
                ev.fxSlot = it.scope;
                ev.channel = it.channel;
                ev.flags = static_cast<std::uint8_t>(kStripModActive | ((it.flags & 2u) != 0 ? kStripModStepped : 0u));
                pushFx(static_cast<int>(it.scope), ev);
                prev.fxLastVal = val01;
                prev.fxActive = true;
            }
            prev.kind = RibbonPlugKind::ClapFx;
            prev.clapId = it.clapId;
            prev.fxSlot = it.scope;
            prev.rack = static_cast<std::uint8_t>(focusedRack_);
            prev.flags = it.flags;
        }
    }
}
} // namespace engine::mod
