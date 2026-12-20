#include "engine/mod/LfoStage.h"

#include "engine/mix/Mixer.h"
#include "engine/sources/SourceBank.h"
#include "engine/voice/GlobalVoicePool.h"

#include <bit>

namespace engine::mod
{
namespace
{
using params::ParamId;

float clampF(float v, float lo, float hi) noexcept { return ! (v >= lo) ? lo : (v > hi ? hi : v); }
std::uint8_t knobByte(int v) noexcept { return static_cast<std::uint8_t>(v < 0 ? 0 : (v > 127 ? 127 : v)); } // lint-ok: knob 0–127

constexpr int kLockSlots[3] = {static_cast<int>(model::LockSlot::LfoSpeed), static_cast<int>(model::LockSlot::LfoDepth),
                               static_cast<int>(model::LockSlot::LfoPhase)};

bool padTrigger(const notes::NoteEvent& e) noexcept
{
    return e.kind == notes::NoteKind::On &&
           (e.source == notes::NoteSource::Pad || e.source == notes::NoteSource::Midi || e.source == notes::NoteSource::Repeat);
}
bool stepTrigger(const notes::NoteEvent& e) noexcept
{
    return (e.kind == notes::NoteKind::On || e.kind == notes::NoteKind::Half) &&
           (e.source == notes::NoteSource::Sequencer || e.source == notes::NoteSource::Retrigger);
}
} // namespace

LfoParams LfoParams::fromModel(const model::Lfo& l, params::ParamId dest) noexcept
{
    LfoParams p;
    p.speed = clampF(static_cast<float>(l.speed), 0.0f, model::lfo::kKnobMax);
    p.depth = knobByte(l.depth);
    p.phase = knobByte(l.phaseOffset);
    p.randomStart = knobByte(l.randomSeedCount);
    p.shape = static_cast<int>(l.shape) < kLfoShapes ? l.shape : LfoShape::Sine;
    p.mode = l.triggerMode;
    p.triggerOn = l.triggerOn;
    p.sync = l.sync;
    p.bypass = l.bypass;
    p.syncTable = l.syncTable;
    p.destination = dest;
    return p;
}

void LfoStage::prepare(double sampleRate) noexcept
{
    for (auto& l : lfo_)
        l.prepare(sampleRate);
    locks_ = {};
    amount_ = {};
    speedSet_.fill(-1.0f);
    applied_.fill(kNoDest); // the engine prepares the matrix (all slots cleared) together with the stage
    activeLfosMask_ = 0;
    appliedMask_ = 0;
    dirty_ = 0xFFFF;
    concurrentRacks_ = false;
    if (scene_ >= 0)
        updateActiveMask(scene_);
}

void LfoStage::setParams(int scene, int track, const LfoParams& p) noexcept
{
    const int sc = scene & (kScenes - 1), t = track & (kTracks - 1);
    auto& cur = params_[static_cast<std::size_t>(sc)][static_cast<std::size_t>(t)];
    if (cur == p)
        return;
    cur = p;
    if (sc == scene_)
    {
        dirty_ = static_cast<std::uint16_t>(dirty_ | (1u << t));
        updateActiveBit(sc, t);
    }
}

void LfoStage::setSyncTable(model::lfo::SyncTable t) noexcept
{
    if (t != table_)
    {
        table_ = t;
        for (auto& scene : params_)
            for (auto& p : scene)
                p.syncTable = t;
        dirty_ = 0xFFFF;
    }
}

bool LfoStage::isTrackActive(int track, const LfoParams& p) const noexcept
{
    if (p.bypass || p.destination >= kNoDest)
        return false;
    const auto& lk = locks_[ti(track)];
    const float depth = (lk.mask & 2u) != 0 ? lk.value[1] : static_cast<float>(p.depth);
    return model::lfo::depth01(depth) > 0.0f;
}

void LfoStage::updateActiveBit(int scene, int track) noexcept
{
    const int sc = scene & (kScenes - 1);
    const int t = track & (kTracks - 1);
    const auto bit = static_cast<std::uint16_t>(1u << t);
    if (isTrackActive(t, params_[static_cast<std::size_t>(sc)][static_cast<std::size_t>(t)]))
        activeLfosMask_ = static_cast<std::uint16_t>(activeLfosMask_ | bit);
    else
        activeLfosMask_ = static_cast<std::uint16_t>(activeLfosMask_ & ~bit);
}

void LfoStage::updateActiveMask(int scene) noexcept
{
    const int sc = scene & (kScenes - 1);
    const auto& sp = params_[static_cast<std::size_t>(sc)];
    std::uint16_t mask = 0;
    for (int t = 0; t < kTracks; ++t)
        if (isTrackActive(t, sp[static_cast<std::size_t>(t)]))
            mask = static_cast<std::uint16_t>(mask | (1u << t));
    activeLfosMask_ = mask;
}

void LfoStage::configure(int track, const LfoParams& p) noexcept
{
    auto& l = lfo_[ti(track)];
    const auto& lk = locks_[ti(track)];
    const float speed = (lk.mask & 1u) != 0 ? lk.value[0] : p.speed;
    const float depth = (lk.mask & 2u) != 0 ? lk.value[1] : static_cast<float>(p.depth);
    const float phase = (lk.mask & 4u) != 0 ? lk.value[2] : static_cast<float>(p.phase);
    l.setShape(p.shape);
    if (p.sync)
        l.setSyncQuarters(model::lfo::syncQuarters(speed, p.syncTable));
    else
    {
        l.setSyncQuarters(0.0);
        auto& last = speedSet_[ti(track)];
        if (last != speed) // exp2 on a change only (never per block)
        {
            l.setSpeedHz(model::lfo::speedHz(speed));
            last = speed;
        }
    }
    l.setDepth(model::lfo::depth01(depth));
    l.setPhaseOffset(model::lfo::phase01(phase));
    l.setSeed(model::lfo::seedOf(p.randomStart));
    l.setOneShot(p.mode == model::LfoTriggerMode::OneShot);
}

// SEQ-021: the step's LFO locks apply from its trigger; the others revert unless their last lock held.
void LfoStage::applyLocks(int track, const notes::LockSet* locks) noexcept
{
    auto& lk = locks_[ti(track)];
    std::uint8_t mask = 0, hold = 0;
    for (int k = 0; k < 3; ++k)
    {
        float v = 0.0f;
        const auto bit = static_cast<std::uint8_t>(1u << k);
        if (locks != nullptr && locks->get(kLockSlots[k], v))
        {
            mask = static_cast<std::uint8_t>(mask | bit);
            lk.value[k] = clampF(v, 0.0f, model::lfo::kKnobMax);
            if (locks->change != nullptr && locks->change[kLockSlots[k]] != 0) // 1 Hold, 2 Glide (held)
                hold = static_cast<std::uint8_t>(hold | bit);
        }
        else if ((lk.hold & bit) != 0)
        {
            mask = static_cast<std::uint8_t>(mask | bit); // held from an earlier step
            hold = static_cast<std::uint8_t>(hold | bit);
        }
    }
    if (mask != lk.mask || mask != 0)
    {
        dirty_ = static_cast<std::uint16_t>(dirty_ | (1u << (track & (kTracks - 1))));
        lk.mask = mask;
        lk.hold = hold;
        if (scene_ >= 0)
            updateActiveBit(scene_, track);
        return;
    }
    lk.mask = mask;
    lk.hold = hold;
}

void LfoStage::process(const BlockContext& ctx, int scene, std::span<const notes::NoteEvent> events,
                       ModMatrix& matrix) noexcept
{
    scene &= kScenes - 1;
    if (scene != scene_)
    {
        scene_ = scene;
        dirty_ = 0xFFFF; // the scene's own LFO settings; the phases keep running
        updateActiveMask(scene);
    }
    const auto& sp = params_[static_cast<std::size_t>(scene)];
    const bool start = ctx.startedThisBlock;
    const double ppqPerFrame = ctx.frames > 0 ? (ctx.ppqEnd - ctx.ppqStart) / ctx.frames : 0.0;

    // Triggers in frame order: locks of sequencer steps (repeats and Offs re-apply nothing), restarts (LFO-007).
    std::uint16_t restart = 0;
    std::array<std::uint8_t, kTracks> frame {};
    for (const auto& e : events)
    {
        if (e.track >= kTracks)
            continue;
        if (concurrentRacks_ && (e.rack & (kScenes - 1)) != scene)
            continue;
        const auto t = static_cast<std::size_t>(e.track);
        if (e.source == notes::NoteSource::Sequencer &&
            (e.kind == notes::NoteKind::On || e.kind == notes::NoteKind::Half || e.kind == notes::NoteKind::LockOnly))
            applyLocks(e.track, e.locks);
        const auto& p = sp[t];
        if (p.mode == model::LfoTriggerMode::Free)
            continue;
        const bool pad = p.triggerOn != model::LfoTriggerOn::Step && padTrigger(e);
        const bool step = p.triggerOn != model::LfoTriggerOn::Pad && stepTrigger(e);
        if (pad || step)
        {
            restart = static_cast<std::uint16_t>(restart | (1u << e.track));
            frame[t] = e.frame; // the block's last restart wins
        }
    }

    if (dirty_ == 0 && restart == 0 && ! start && activeLfosMask_ == 0 && appliedMask_ == 0)
        return;

    constexpr std::uint16_t kAllMask = static_cast<std::uint16_t>((1u << kTracks) - 1u);
    const std::uint16_t workMask =
        static_cast<std::uint16_t>(dirty_ | restart | activeLfosMask_ | appliedMask_ | (start ? kAllMask : 0u));
    for (std::uint16_t m = workMask; m != 0; m = static_cast<std::uint16_t>(m & (m - 1u)))
    {
        const int t = std::countr_zero(m);
        const auto i = static_cast<std::size_t>(t);
        const auto bit = static_cast<std::uint16_t>(1u << t);
        auto& l = lfo_[i];
        const LfoParams& p = sp[i];
        if ((dirty_ & bit) != 0)
            configure(t, p);
        if (start) // every mode restarts with the transport (FREE "runs from transport start"; renders repeat)
            l.restartAt(ctx.ppqStart);
        if ((restart & bit) != 0)
            l.restartAt(ctx.ppqStart + ppqPerFrame * frame[i]);
        const float v = l.advanceBlock(ctx.bpm, ctx.ppqStart, ctx.playing);

        const bool active = ! p.bypass && p.destination < kNoDest && l.depth() > 0.0f; // LFO-009
        const params::ParamId dest = active ? p.destination : kNoDest;
        if (applied_[i] < kNoDest && applied_[i] != dest)
            matrix.clear(t, applied_[i], ModSource::Lfo);
        applied_[i] = kNoDest;
        amount_[i] = 0.0f;
        appliedMask_ = static_cast<std::uint16_t>(appliedMask_ & ~bit);
        if (active && matrix.set(t, dest, ModSource::Lfo, ModKind::Offset, v * l.depth())) // FX-084: lfoOut · depth
        {
            applied_[i] = dest;
            amount_[i] = v * l.depth();
            appliedMask_ = static_cast<std::uint16_t>(appliedMask_ | bit);
        }
    }
    dirty_ = 0;
}

// ---- TrackModSink ----

bool TrackModSink::modulate(int track, params::ParamId dest, const ModValue& v) noexcept { return apply(track, dest, &v); }

void TrackModSink::release(int track, params::ParamId dest) noexcept { apply(track, dest, nullptr); }

bool TrackModSink::apply(int track, params::ParamId dest, const ModValue* v) noexcept
{
    if (sources_ == nullptr || track < 0 || track >= kTracks)
        return false;
    switch (dest)
    {
        case ParamId::PlaybackPitch:
        {
            // −24…+24 st normalised; the sum in one voice slot, clamped against the pitch the notes play (the stored
            // pitch or the step's lock), so an Override lands on its value and an Offset stays in range.
            const int rack = sources_->focusedRack();
            auto& s = sources_->sample(track);
            auto* pool = sources_->voicePool();
            float cents = 0.0f;
            if (v != nullptr)
            {
                const float base = pool != nullptr ? sources_->basePitchCents(rack, track) : s.basePitchCents();
                const float base01 = (base + kPitchSpanCents * 0.5f) / kPitchSpanCents;
                cents = v->apply(clampF(base01, 0.0f, 1.0f)) * kPitchSpanCents - kPitchSpanCents * 0.5f - base;
            }
            s.voice().setModCents(static_cast<int>(voice::ModSource::Lfo), cents);
            if (pool != nullptr)
                pool->setTrackModCents(rack, track, static_cast<int>(voice::ModSource::Lfo), cents);
            return true;
        }
        case ParamId::EnvVelocity:
            sources_->envelopes().setModulation(track, AmpEnvField::Velocity, v);
            if (auto* pool = sources_->voicePool(); pool != nullptr)
                pool->setTrackEnvModulation(sources_->focusedRack(), track, AmpEnvField::Velocity, v);
            return true;
        case ParamId::EnvAttack:
            sources_->envelopes().setModulation(track, AmpEnvField::Attack, v);
            if (auto* pool = sources_->voicePool(); pool != nullptr)
                pool->setTrackEnvModulation(sources_->focusedRack(), track, AmpEnvField::Attack, v);
            return true;
        case ParamId::EnvHold:
            sources_->envelopes().setModulation(track, AmpEnvField::Hold, v);
            if (auto* pool = sources_->voicePool(); pool != nullptr)
                pool->setTrackEnvModulation(sources_->focusedRack(), track, AmpEnvField::Hold, v);
            return true;
        case ParamId::EnvRelease:
            sources_->envelopes().setModulation(track, AmpEnvField::Release, v);
            if (auto* pool = sources_->voicePool(); pool != nullptr)
                pool->setTrackEnvModulation(sources_->focusedRack(), track, AmpEnvField::Release, v);
            return true;
        default: break;
    }
    if (mixer_ == nullptr)
        return false;
    mix::Mixer::StripMod which {};
    float lo = 0.0f, range = 127.0f;
    switch (dest)
    {
        case ParamId::TrackVolume: which = mix::Mixer::StripMod::Volume; break;
        case ParamId::TrackPan:
            which = mix::Mixer::StripMod::Pan;
            lo = -64.0f;
            range = 128.0f;
            break;
        case ParamId::SendAmount: which = mix::Mixer::StripMod::Send; break;
        default: return false;
    }
    // The mixer applies (override or its stored-or-locked value) + offset, clamped to the range: an override is
    // absolute, never relative to the stored value (a USER item on a locked step lands on its value).
    const float offset = v != nullptr ? v->offset01 * range : 0.0f;
    const bool overridden = v != nullptr && v->hasOverride;
    mixer_->setModulation(track, which, offset, overridden, overridden ? v->override01 * range + lo : 0.0f);
    return true;
}
} // namespace engine::mod
