// Step 6 of the engine block (plan §5.1; ported from v1 engine/sequencer/Sequencer): plays the current pattern of the
// current scene (or all unmuted Racks concurrently in v5 Multi-Rack mode) for every track into the NoteRouter, pairs
// every note it starts with its Off (plan §5.3), and records live hits.
//
//   timing     step s of a pattern sits at patternStartPpq + s × 0.25 (SEQ-002/003); odd steps (2nd, 4th, …) are
//              delayed by swing × 0.25 (SEQ-004: project.swing 0–75 % of a step); the step's offset — its own
//              (PatternData: OFF SET lock or cell micro timing), else the track's OFF SET — moves it by offset24 / 24
//              step (SEQ-005). collect() scans only the grid steps that can land in [p0, p1) (≤ 1 step early,
//              ≤ swing + 1 step late) and emits those whose final time is in [p0, p1): half-open, so every step fires
//              exactly once per pass, step 1 included on start (SEQ-014). A negative offset on step 1 fires at the end
//              of the previous pass; nothing fires before the pattern's first pass. Frame = seq::frameAt(t).
//   passes     timing.patternStartPpq is the start of the pass that holds p0 (the switcher moves it at every wrap): the
//              sequencer counts the passes of a run (Where::pass) so "recorded this pass" and a late offset across the
//              wrap ("pass −1" of the block after it) stay exact; a new pattern, a start edge or a locate begins a run.
//   switch     the boundary contract of engine/seq/ScenePatternSwitcher.h: with timing.boundary in the block the old
//              pattern (the previous block's, kept here) plays [p0, B) and frames [0, boundary.frame), the new one
//              (timing.*) [B, p1); stopped or counting in, the switch is immediate (no boundary).
//   events     FULL → NoteKind::On, HALF → Half, PARAM → LockOnly (SEQ-011), source Sequencer (TRIGGER MODE is
//              ignored for steps, SEQ-015), ducks for On / Half (SEQ-027), the cell's LockSet by pointer (owned by the
//              installed PatternData, alive ≥ 2 blocks after a swap).
//   gate       (new in v2) a track with a gate (setGateSteps: MIDI / AS-1 / PLUGIN tracks get LENGTH 0.25–64 steps, a
//              step's MidiLength lock overrides it; 0 = none, the sample tracks' default) gets every On / Half paired
//              with an Off of the same noteId, `gate` steps later at the tempo of the step (a later tempo change does
//              not move it, our choice). Pending Offs wait in a fixed min-heap of absolute frames; a refused push is
//              retried at the next block start; a full heap sends its earliest Off at once (counted). When the
//              transport stops or pauses every pending Off goes out at frame 0 of that block: no stuck notes.
//   recording  armed and playing: every live On pad / MIDI hit (the router's LiveHitSink, PAD-005, SEQ-041/048) — and
//              every touch strip REPEAT hit of the running pass (origin kOriginRepeat, RIB-008) — is placed at its
//              exact PPQ, quantised (engine/seq/Quantize.h, PAD QUANTIZE as a 1/24-step grid) and sent as
//              EngineEvent::RecordedHit {track, step, velocity, offset24; a pitched hit's semitones}; the message
//              thread writes it inside the pass's CommandGroup. A hit whose stored trigger plays later in the pass sets
//              a per-track "recorded this pass" bit, so that step does not sound a second time. ERASE held (SEQ-046)
//              removes the track's triggers as the playhead passes: EngineEvent::ErasedStep, the step is not played.
//              Pre-count blocks play nothing; a hit late in the count-in that quantises onto step 1 is recorded there
//              (SEQ-044, our choice). PAD STARTS SEQ (SEQ-047): the first hit while stopped and armed is recorded on
//              step 1 and asks the transport to start (takeStartRequest).
//
// Real-time: index arithmetic only, no search, no allocation, lock sets by pointer.
#pragma once

#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/EngineEvent.h"
#include "engine/notes/NoteRouter.h"
#include "engine/seq/PatternData.h"
#include "engine/seq/Quantize.h"

#include <array>
#include <cstdint>

namespace engine::mod
{
class LfoStage;
class ModMatrix;
} // namespace engine::mod

namespace engine::seq
{
class ScenePatternSwitcher;

constexpr std::uint32_t splitmix32(std::uint32_t x) noexcept
{
    x += 0x9E3779B9u;
    x = (x ^ (x >> 16)) * 0x85EBCA6Bu;
    x = (x ^ (x >> 13)) * 0xC2B2AE35u;
    return x ^ (x >> 16);
}

constexpr std::uint32_t stepProbHash(std::uint32_t seed, std::uint64_t passIndex, int rack, int track, int step,
                                     std::uint32_t occurrence) noexcept
{
    std::uint32_t h = splitmix32(seed);
    h = splitmix32(h ^ static_cast<std::uint32_t>(passIndex & 0xFFFFFFFFu));
    h = splitmix32(h ^ static_cast<std::uint32_t>((passIndex >> 32) & 0xFFFFFFFFu));
    const std::uint32_t packed = (static_cast<std::uint32_t>(rack & (base::kRacks - 1)) << 12) |
                                 (static_cast<std::uint32_t>(track & (base::kTracks - 1)) << 8) |
                                 static_cast<std::uint32_t>(step & (base::kStepsPerPattern - 1));
    h = splitmix32(h ^ packed);
    h = splitmix32(h ^ occurrence);
    return h;
}

struct RecordPitch // a pitched hit's semitones and/or slice lock index (EngineEvent::pitched / semitones / slice)
{
    bool pitched = false;
    std::int8_t semitones = 0;
    std::int8_t slice = -1;
};

class Sequencer final : public notes::LiveHitSink
{
public:
    static constexpr int kRacks = base::kRacks;
    static constexpr double kStepPpq = model::musictime::kQuartersPerStep;
    static constexpr int kSingleRackPendingOffs = kTracks * 16;  // lint-ok: single-rack test cap (256)
    static constexpr int kMaxPendingOffs = kRacks * kTracks * 4; // 1024: concurrent 16x16x4 overlapping notes
    static constexpr float kMaxGateSteps = 64.0f;                // MIDI LENGTH 0.25–64 steps
    static constexpr int kMaxSwing = 75;                         // project.swing %

    Sequencer() noexcept;
    Sequencer(const Sequencer&) = delete;
    Sequencer& operator=(const Sequencer&) = delete;

    // ---- message thread (set-up) ----
    void prepare(double sampleRate) noexcept;
    void setEventSink(EventSink* sink) noexcept { events_ = sink; } // EngineEvents out (null = none)
    void attachModulation(const mod::LfoStage* lfos, const mod::ModMatrix* matrix) noexcept
    {
        lfoStage_ = lfos;
        modMatrix_ = matrix;
    }
    void setRenderSeed(std::uint32_t seed, bool deterministic = true) noexcept
    {
        renderSeed_ = seed;
        deterministicRender_ = deterministic;
        activeSeed_ = deterministicRender_ ? renderSeed_ : splitmix32(liveBaseSeed_ ^ livePlayCounter_);
    }
    std::uint32_t renderSeed() const noexcept { return renderSeed_; }
    bool deterministicRender() const noexcept { return deterministicRender_; }
    double trackOriginPpq(int rack, int track) const noexcept
    {
        return trackOriginPpq_[static_cast<std::size_t>(rack & kSceneMask)]
                              [static_cast<std::size_t>(track & kTrackMask)];
    }
    const double* rackOriginsPpq(int rack) const noexcept
    {
        return trackOriginPpq_[static_cast<std::size_t>(rack & kSceneMask)].data();
    }

    // ---- audio thread ----
    // The object installed for (scene, pattern) (the engine's swap protocol retires the old one).
    void install(int scene, int pattern, const PatternData* p) noexcept
    {
        patterns_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(pattern & kPatternMask)] = p;
    }
    const PatternData* installed(int scene, int pattern) const noexcept
    {
        return patterns_[static_cast<std::size_t>(scene & kSceneMask)]
                        [static_cast<std::size_t>(pattern & kPatternMask)];
    }
    void setConcurrentRacks(bool on) noexcept { concurrentRacks_ = on; }
    bool concurrentRacks() const noexcept { return concurrentRacks_; }
    void setEmitRacksMask(std::uint16_t mask) noexcept
    {
        const auto newlyMuted = static_cast<std::uint16_t>(emitRacksMask_ & ~mask);
        newlyMutedRacksMask_ = static_cast<std::uint16_t>((newlyMutedRacksMask_ | newlyMuted) & ~mask);
        emitRacksMask_ = mask;
    }
    std::uint16_t emitRacksMask() const noexcept { return emitRacksMask_; }
    bool rackMutedAndSettled(int rack) const noexcept { return ((emitRacksMask_ >> (rack & kSceneMask)) & 1u) == 0; }
    void setActivePattern(int rack, int track, int pattern) noexcept
    {
        if (rack < 0 || rack >= kRacks || track < 0 || track >= kTracks)
            return;
        activeTrackPattern_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)] =
            static_cast<std::uint8_t>(pattern & kPatternMask);
    }
    std::uint8_t activePattern(int rack, int track) const noexcept
    {
        if (rack < 0 || rack >= kRacks || track < 0 || track >= kTracks)
            return 0;
        return activeTrackPattern_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)];
    }
    void syncPatternsFrom(const ScenePatternSwitcher& switcher) noexcept;

    void setSwing(int percent) noexcept; // project.swing 0–75 % of a step (SEQ-004)
    void setTrackOffset(int scene, int track, int offset24) noexcept;
    void setGateSteps(int scene, int track, float steps) noexcept; // 0 = no Off (sample tracks); 0.25–64
    void setRecordArmed(bool armed) noexcept;
    void setRecordQuantize(model::QuantizeUnit q) noexcept { quantize_ = q; }
    void setPadStartsSequence(bool on) noexcept { padStarts_ = on; }
    void setErase(int track, bool held) noexcept; // SEQ-046

    // Emits the due Offs and every step event whose time ∈ [p0, p1), split at the switch boundary (old pattern
    // before, new after). `timing` = BlockBuffers::timing (from the switcher and the transport).
    void collect(const BlockContext&, const BlockBuffers::Timing& timing, notes::NoteRouter&) noexcept;
    void onLiveHit(const notes::NoteEvent&, bool pitched) noexcept override; // record capture → EngineEvent
    // The ratchet stage (engine/seq/PerfStage.h) pairs its repeats through these: a step event of this block's gate
    // in frames (0 = ungated), an Off for `noteId` at absolute frame `at`, and the step's own Off moved earlier (to
    // the first repeat: one key never overlaps itself).
    std::int64_t gateFrames(const notes::NoteEvent& step) const noexcept;
    void scheduleOff(int track, std::int32_t noteId, std::int64_t at, notes::NoteRouter& router) noexcept;
    void scheduleOff(int rack, int track, std::int32_t noteId, std::int64_t at, notes::NoteRouter& router) noexcept;
    void clampOff(std::int32_t noteId, std::int64_t at) noexcept;
    bool takeStartRequest() noexcept // PAD STARTS SEQ: the engine posts Play to the transport
    {
        const bool r = startRequest_;
        startRequest_ = false;
        return r;
    }

    // ---- state (audio thread; tests after the block) ----
    int playStep() const noexcept { return playStep_; } // 0–63 of the current pattern at p0 (the playhead feed)
    bool armed() const noexcept { return armed_; }
    float swing() const noexcept { return static_cast<float>(swing_ / kStepPpq); } // 0–0.75 step
    model::QuantizeUnit recordQuantize() const noexcept { return quantize_; }
    float gateSteps(int scene, int track) const noexcept
    {
        return gate_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)];
    }
    std::uint64_t recordedThisPass(int track) const noexcept { return recordedThisPass(cur_.scene, track); }
    std::uint64_t recordedThisPass(int rack, int track) const noexcept
    {
        const auto r = static_cast<std::size_t>(rack & kSceneMask);
        const auto t = static_cast<std::size_t>(track & kTrackMask);
        return suppress_[r][t] | suppressNext_[r][t];
    }
    int eventsThisBlock() const noexcept { return pushed_; }
    std::uint64_t routerDropped() const noexcept { return routerDropped_; }
    int pendingOffs() const noexcept { return numOffs_; }
    std::uint64_t offsForced() const noexcept { return offsForced_; } // Offs sent early because the heap was full
    std::int64_t clock() const noexcept { return clock_; }            // absolute frame of the next block

private:
    static constexpr int kSceneMask = kRacks - 1, kPatternMask = base::kPatterns - 1, kTrackMask = kTracks - 1;

    // The pattern a segment plays: `start` = timing.patternStartPpq, `pass` = that pass's number since the run began,
    // `first` = no earlier pass of this run exists (a step of "pass −1" only fires when it is false).
    struct Where
    {
        int scene = 0, pattern = 0;
        double start = 0.0;
        long long pass = 0;
        bool first = true;
        bool concurrentBg = false;
    };
    struct PendingOff
    {
        std::int64_t at = 0; // absolute frame
        std::int32_t noteId = notes::kNoNote;
        std::uint8_t rack = 0;
        std::uint8_t track = 0;
    };
    struct OwnSuppressRing
    {
        static constexpr int kCap = 4;
        std::array<double, kCap> times{};
        int count = 0;
        int head = 0;

        void clear() noexcept
        {
            count = 0;
            head = 0;
        }
        void push(double t) noexcept
        {
            if (count < kCap)
            {
                const int idx = (head + count) & (kCap - 1);
                times[static_cast<std::size_t>(idx)] = t;
                ++count;
            }
            else
            {
                times[static_cast<std::size_t>(head)] = t;
                head = (head + 1) & (kCap - 1);
            }
        }
        bool consumeNear(double t, double eps = 1e-6) noexcept
        {
            for (int i = 0; i < count; ++i)
            {
                const int idx = (head + i) & (kCap - 1);
                const double d = times[static_cast<std::size_t>(idx)] - t;
                if (d >= -eps && d <= eps)
                {
                    const int tail = (head + count - 1) & (kCap - 1);
                    times[static_cast<std::size_t>(idx)] = times[static_cast<std::size_t>(tail)];
                    --count;
                    return true;
                }
            }
            return false;
        }
    };

    int pendingOffCap() const noexcept
    {
        const int c = concurrentRacks_ ? kMaxPendingOffs : kSingleRackPendingOffs;
        return c > kMaxPendingOffs ? kMaxPendingOffs : (c < 0 ? 0 : c);
    }
    Where follow(const BlockContext& ctx, const BlockBuffers::Timing& timing) const noexcept;
    void emit(const Where& w, double a, double b, bool current, notes::NoteRouter& router, int frameEnd) noexcept;
    void emitConcurrent(const Where& w, double a, double b, bool current, notes::NoteRouter& router,
                        int frameEnd) noexcept;
    bool shouldFireStep(int rack, int track, int step, std::uint64_t passIndex, std::uint32_t occurrence,
                        std::uint8_t baseProb, model::StepCondition cond) const noexcept;
    void emitOwnTrack(int rack, int pattern, int track, const PatternData& pd, double originPpq, double a, double b,
                      bool current, notes::NoteRouter& router, int frameEnd) noexcept;
    void recordOwn(int track, int velocity, double hitPpq, const Where& w, bool current, std::uint8_t origin,
                   RecordPitch pitch, const PatternData& pd) noexcept;
    void record(int track, int velocity, double hitPpq, const Where& w, bool current,
                std::uint8_t origin = EngineEvent::kOriginLive, RecordPitch pitch = {}) noexcept;
    void push(EngineEvent::Kind kind, int track, int step, int value, int offset24,
              std::uint8_t origin = EngineEvent::kOriginLive, RecordPitch pitch = {}, int scene = -1,
              int pattern = -1) noexcept;
    void clearSuppress() noexcept;
    void advancePass(int rack, int track, long long pass) noexcept;
    static long long concurrentGridBase(double startPpq) noexcept;

    static float gateOf(float trackGate, const notes::LockSet* locks) noexcept;
    static std::int64_t addSat(std::int64_t a, std::int64_t b) noexcept;
    static std::int64_t safeFrameCount(double x) noexcept;
    // Pending Offs (min-heap on `at`).
    void flushOffs(notes::NoteRouter& router, std::int64_t until, bool all) noexcept;
    void flushMutedRackOffs(notes::NoteRouter& router) noexcept;
    bool pushOff(int rack, int track, std::int32_t noteId, int frame, notes::NoteRouter& router) noexcept;
    void heapPush(const PendingOff&) noexcept;
    PendingOff heapPop() noexcept;

    EventSink* events_ = nullptr;
    std::array<std::array<const PatternData*, base::kPatterns>, kRacks> patterns_{};
    std::array<std::array<std::int8_t, kTracks>, kRacks> trackOffset_{};
    std::array<std::array<float, kTracks>, kRacks> gate_{};
    std::array<std::array<std::uint8_t, kTracks>, kRacks> activeTrackPattern_{};
    std::array<std::array<std::uint8_t, kTracks>, kRacks> prevTrackPattern_{};
    bool concurrentRacks_ = false;
    std::uint16_t emitRacksMask_ = 0xFFFFu;
    std::uint16_t newlyMutedRacksMask_ = 0;
    std::uint32_t syncedPatternVersion_ = 0;
    double swing_ = 0.0; // in PPQ
    double sampleRate_ = base::kEngineRate;
    model::QuantizeUnit quantize_ = model::QuantizeUnit::Step; // PAD QUANTIZE default 1/16 (SEQ-042)
    bool armed_ = false, padStarts_ = false, startRequest_ = false;
    std::uint16_t erase_ = 0;
    // "Recorded this pass": bit s = step s of (rack, track) must not sound again — for grid pass supBase_[r][t]
    // (suppress_) and the one after it (suppressNext_: a hit quantised onto the next pass's step 1).
    std::array<std::array<std::uint64_t, kTracks>, kRacks> suppress_{}, suppressNext_{};
    std::array<std::array<long long, kTracks>, kRacks> supBase_{};

    // The block being processed (collect → onLiveHit, same block).
    bool playing_ = false, preCount_ = false, hasPrev_ = false, boundary_ = false;
    int boundaryFrame_ = 0;
    double p0_ = 0.0, ppf_ = 0.0;
    std::int64_t blockStart_ = 0, clock_ = 0; // absolute frames of this block / the next one
    Where cur_{}, prev_{};
    Where older_{}; // the run before the current one (a pattern switch): where a hit heard before it goes
    bool hasOlder_ = false;
    int playStep_ = 0, pushed_ = 0;
    std::uint64_t routerDropped_ = 0, offsForced_ = 0;

    std::array<PendingOff, kMaxPendingOffs> offs_{};
    int numOffs_ = 0;

    // Independent track-loop (own-grid) origins, suppression rings, and probability/LFO modulation state (PR-B6A).
    std::array<std::array<OwnSuppressRing, kTracks>, kRacks> ownSuppress_{};
    std::array<std::array<double, kTracks>, kRacks> trackOriginPpq_{};
    std::array<std::array<double, kTracks>, kRacks> prevTrackOriginPpq_{};
    const mod::LfoStage* lfoStage_ = nullptr;
    const mod::ModMatrix* modMatrix_ = nullptr;
    std::uint32_t renderSeed_ = 0x53503136u;
    std::uint32_t liveBaseSeed_ = 0x13579BDFu;
    std::uint32_t livePlayCounter_ = 0;
    std::uint32_t activeSeed_ = 0x53503136u;
    bool deterministicRender_ = false;
};
} // namespace engine::seq
