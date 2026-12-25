#include "engine/mod/LfoStage.h"

#include "engine/fx/FxSlotBank.h"
#include "engine/fx/FxSlotState.h"
#include "engine/mix/Mixer.h"
#include "engine/sources/SourceBank.h"
#include "engine/voice/GlobalVoicePool.h"

#include <algorithm>
#include <bit>
#include <string_view>

namespace engine::mod
{
namespace
{
using params::ParamId;

float clampF(float v, float lo, float hi) noexcept
{
    return ! (v >= lo) ? lo : (v > hi ? hi : v);
}
std::uint8_t knobByte(int v) noexcept
{
    return static_cast<std::uint8_t>(v < 0 ? 0 : (v > 127 ? 127 : v));
} // lint-ok: knob 0–127

constexpr int kLockSlots[3] = {static_cast<int>(model::LockSlot::LfoSpeed), static_cast<int>(model::LockSlot::LfoDepth),
                               static_cast<int>(model::LockSlot::LfoPhase)};

bool padTrigger(const notes::NoteEvent& e) noexcept
{
    return e.kind == notes::NoteKind::On &&
           (e.source == notes::NoteSource::Pad || e.source == notes::NoteSource::Midi ||
            e.source == notes::NoteSource::Repeat);
}
bool stepTrigger(const notes::NoteEvent& e) noexcept
{
    return (e.kind == notes::NoteKind::On || e.kind == notes::NoteKind::Half) &&
           (e.source == notes::NoteSource::Sequencer || e.source == notes::NoteSource::Retrigger);
}

bool parseUint32(std::string_view s, std::uint32_t& out) noexcept
{
    if (s.empty())
        return false;
    std::uint64_t val = 0;
    for (const char ch : s)
    {
        if (ch < '0' || ch > '9')
            return false;
        val = val * 10u + static_cast<std::uint64_t>(ch - '0');
        if (val > 0xFFFFFFFFull)
            return false;
    }
    out = static_cast<std::uint32_t>(val);
    return true;
}

LfoTargetSlot resolveTargetSlot(std::string_view key, int depth, int fxUnit) noexcept
{
    LfoTargetSlot slot{};
    slot.depth = static_cast<std::int8_t>(std::clamp(depth, -100, 100));
    slot.fxUnit = static_cast<std::uint8_t>(std::clamp(fxUnit, 0, base::kTrackChainMax - 1));
    slot.clapParamId = 0;
    if (key.empty())
        return slot;
    constexpr std::string_view kClapFx = "clap.fx:";
    constexpr std::string_view kClapInst = "clap.inst:";
    if (key.starts_with(kClapFx))
    {
        const std::string_view rest = key.substr(kClapFx.size());
        const std::size_t sep = rest.find(':');
        if (sep != std::string_view::npos)
        {
            std::uint32_t u = 0, id = 0;
            if (parseUint32(rest.substr(0, sep), u) && parseUint32(rest.substr(sep + 1), id) &&
                u < static_cast<std::uint32_t>(base::kTrackChainMax))
            {
                slot.kind = LfoTargetKind::ClapFx;
                slot.fxUnit = static_cast<std::uint8_t>(u);
                slot.clapParamId = id;
                slot.dest = kNoDest;
                return slot;
            }
        }
        return slot;
    }
    if (key.starts_with(kClapInst))
    {
        std::uint32_t id = 0;
        if (parseUint32(key.substr(kClapInst.size()), id))
        {
            slot.kind = LfoTargetKind::ClapTrack;
            slot.clapParamId = id;
            slot.dest = kNoDest;
            return slot;
        }
        return slot;
    }
    if (const auto* spec = params::find(key); spec != nullptr)
    {
        slot.kind = LfoTargetKind::Catalogue;
        slot.dest = spec->id;
    }
    return slot;
}

bool hasMultiTargets(const LfoParams& p) noexcept
{
    for (const auto& s : p.targets)
        if (s.isActive())
            return true;
    return false;
}
constexpr int sendAccumKey(int logicalSlot, int knob) noexcept
{
    const int si = logicalSlot - fxbank::kSendASlotBase;
    if (si < 0 || si >= (fxbank::kSendBuses * fxbank::kSendUnits) || knob < 0 || knob >= base::kKnobs)
        return -1;
    return si * base::kKnobs + knob;
}
static_assert(fxbank::kSendBuses * fxbank::kSendUnits == base::kSendBuses * base::kSendChainMax);
static_assert(fxbank::kSendBuses * fxbank::kSendUnits * base::kKnobs <= 32, "send mask fits in uint32_t");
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
    for (int k = 0; k < model::kLfoTargets; ++k)
    {
        const auto& src = l.targets[static_cast<std::size_t>(k)];
        p.targets[static_cast<std::size_t>(k)] = resolveTargetSlot(src.destination, src.depth, src.fxUnit);
    }
    return p;
}

LfoParams LfoParams::fromModel(const model::Lfo& l) noexcept
{
    const params::ParamSpec* legacySpec = l.destination.empty() ? nullptr : params::find(l.destination);
    LfoParams p = fromModel(l, legacySpec != nullptr ? legacySpec->id : kNoDest);
    if (! hasMultiTargets(p) && ! l.destination.empty())
        p.targets[0] = resolveTargetSlot(l.destination, std::clamp(l.depth, -100, 100), 0);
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
    for (auto& row : appliedTarget_)
        row.fill(kNoDest);
    for (auto& row : targetAmount_)
        row.fill(0.0f);
    for (auto& row : appliedClap_)
        row.fill({});
    activeLfosMask_ = 0;
    appliedMask_ = 0;
    dirty_ = 0xFFFF;
    concurrentRacks_ = false;
    if (scene_ >= 0)
        updateActiveMask(scene_);

    for (int sc = 0; sc < kScenes; ++sc)
    {
        const auto si = static_cast<std::size_t>(sc);
        for (int t = 0; t < kTracks; ++t)
        {
            const auto tiIdx = static_cast<std::size_t>(t);
            bgLfo_[si][tiIdx].prepare(sampleRate);
            bgLocks_[si][tiIdx] = {};
            bgAppliedTarget_[si][tiIdx].fill(kNoDest);
            bgAppliedFxType_[si][tiIdx].fill(-1);
            bgAppliedClap_[si][tiIdx] = {};
            bgSpeedSet_[si][tiIdx] = -1.0f;
        }
        bgDirty_[si] = 0xFFFFu;
        bgActiveMask_[si] = 0;
        bgAppliedMask_[si] = 0;
    }
    bgActiveRacksMask_ = 0;
    bgAppliedRacksMask_ = 0;
    bgSendPrevType_.fill(-1);
    bgSendPrevMask_ = 0;
    focusedSendValid_ = false;

    seqLfoDirty_.fill(0xFFFFu);
    for (int sc = 0; sc < kScenes; ++sc)
    {
        const auto si = static_cast<std::size_t>(sc);
        std::uint16_t mask = 0;
        for (int t = 0; t < kTracks; ++t)
        {
            const auto tiIdx = static_cast<std::size_t>(t);
            seqLfo_[si][tiIdx].prepare(sampleRate);
            seqLfoVal_[si][tiIdx] = 0.0f;
            seqSpeedSet_[si][tiIdx] = -1.0f;
            if (hasSeqModTarget(params_[si][tiIdx]))
                mask = static_cast<std::uint16_t>(mask | (1u << t));
        }
        seqModMask_[si] = mask;
    }
}

void LfoStage::setParams(int scene, int track, const LfoParams& p) noexcept
{
    const int sc = scene & (kScenes - 1), t = track & (kTracks - 1);
    const auto si = static_cast<std::size_t>(sc);
    const auto tiIdx = static_cast<std::size_t>(t);
    auto& cur = params_[si][tiIdx];
    if (cur == p)
        return;
    cur = p;
    const auto bit = static_cast<std::uint16_t>(1u << t);
    if (hasSeqModTarget(p))
    {
        seqModMask_[si] = static_cast<std::uint16_t>(seqModMask_[si] | bit);
        seqLfoDirty_[si] = static_cast<std::uint16_t>(seqLfoDirty_[si] | bit);
    }
    else
    {
        seqModMask_[si] = static_cast<std::uint16_t>(seqModMask_[si] & ~bit);
        seqLfoVal_[si][tiIdx] = 0.0f;
    }

    // Background-rack state: keep dirty/active masks in sync for concurrent processing.
    bgDirty_[si] = static_cast<std::uint16_t>(bgDirty_[si] | bit);
    {
        bool bgActive = false;
        if (! p.bypass)
        {
            if (hasMultiTargets(p))
            {
                for (const auto& s : p.targets)
                {
                    if (s.isActive() && s.depth != 0)
                    {
                        bgActive = true;
                        break;
                    }
                }
            }
            else
            {
                bgActive = p.destination < kNoDest && p.depth > 0;
            }
        }
        if (bgActive)
            bgActiveMask_[si] = static_cast<std::uint16_t>(bgActiveMask_[si] | bit);
        else
            bgActiveMask_[si] = static_cast<std::uint16_t>(bgActiveMask_[si] & ~bit);
        if (bgActiveMask_[si] != 0 || bgAppliedMask_[si] != 0)
            bgActiveRacksMask_ = static_cast<std::uint16_t>(bgActiveRacksMask_ | (1u << sc));
        else
            bgActiveRacksMask_ = static_cast<std::uint16_t>(bgActiveRacksMask_ & ~(1u << sc));
    }

    if (sc == scene_)
    {
        dirty_ = static_cast<std::uint16_t>(dirty_ | bit);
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
        bgDirty_.fill(0xFFFFu);
        seqLfoDirty_.fill(0xFFFFu);
    }
}

bool LfoStage::hasSeqModTarget(const LfoParams& p) noexcept
{
    if (p.bypass)
        return false;
    if (hasMultiTargets(p))
    {
        for (const auto& s : p.targets)
        {
            if (s.isActive() && s.kind == LfoTargetKind::Catalogue && s.depth != 0 &&
                (s.dest == ParamId::SeqStepProb || s.dest == ParamId::SeqStepMute))
                return true;
        }
        return false;
    }
    return p.depth > 0 && (p.destination == ParamId::SeqStepProb || p.destination == ParamId::SeqStepMute);
}

bool LfoStage::isTrackActive(int track, const LfoParams& p) const noexcept
{
    if (p.bypass)
        return false;
    const auto& lk = locks_[ti(track)];
    if (hasMultiTargets(p))
    {
        if ((lk.mask & 2u) != 0 && model::lfo::depth01(lk.value[1]) <= 0.0f)
            return false;
        for (const auto& s : p.targets)
            if (s.isActive() && s.depth != 0)
                return true;
        return false;
    }
    if (p.destination >= kNoDest)
        return false;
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

void LfoStage::configureSeqLfo(int rack, int track, const LfoParams& p) noexcept
{
    const auto ri = static_cast<std::size_t>(rack & (kScenes - 1));
    const auto tiIdx = ti(track);
    auto& l = seqLfo_[ri][tiIdx];
    l.setShape(p.shape);
    if (p.sync)
        l.setSyncQuarters(model::lfo::syncQuarters(p.speed, p.syncTable));
    else
    {
        l.setSyncQuarters(0.0);
        auto& last = seqSpeedSet_[ri][tiIdx];
        if (last != p.speed)
        {
            l.setSpeedHz(model::lfo::speedHz(p.speed));
            last = p.speed;
        }
    }
    l.setDepth(model::lfo::depth01(static_cast<float>(p.depth)));
    l.setPhaseOffset(model::lfo::phase01(static_cast<float>(p.phase)));
    l.setSeed(model::lfo::seedOf(p.randomStart));
    l.setOneShot(p.mode == model::LfoTriggerMode::OneShot);
}

void LfoStage::prepareSeqModBlock(const BlockContext& ctx, std::uint16_t emitRacksMask) noexcept
{
    const bool start = ctx.startedThisBlock;
    for (std::uint16_t rm = emitRacksMask; rm != 0; rm = static_cast<std::uint16_t>(rm & (rm - 1u)))
    {
        const int r = std::countr_zero(rm);
        const auto ri = static_cast<std::size_t>(r);
        const std::uint16_t tMask = seqModMask_[ri];
        if (tMask == 0)
            continue;
        for (std::uint16_t tm = tMask; tm != 0; tm = static_cast<std::uint16_t>(tm & (tm - 1u)))
        {
            const int t = std::countr_zero(tm);
            const auto tiIdx = static_cast<std::size_t>(t);
            const auto bit = static_cast<std::uint16_t>(1u << t);
            if ((seqLfoDirty_[ri] & bit) != 0)
            {
                configureSeqLfo(r, t, params_[ri][tiIdx]);
                seqLfoDirty_[ri] = static_cast<std::uint16_t>(seqLfoDirty_[ri] & ~bit);
            }
            auto& l = seqLfo_[ri][tiIdx];
            if (start)
                l.restartAt(ctx.ppqStart);
            seqLfoVal_[ri][tiIdx] = l.advanceBlock(ctx.bpm, ctx.ppqStart, ctx.playing);
        }
    }
}

void LfoStage::evalSeqMod(int rack, int track, float& probDeltaPct, bool& stepMuted) const noexcept
{
    probDeltaPct = 0.0f;
    stepMuted = false;
    const int r = rack & (kScenes - 1);
    const int t = track & (kTracks - 1);
    const auto ri = static_cast<std::size_t>(r);
    const auto tiIdx = static_cast<std::size_t>(t);
    if (((seqModMask_[ri] >> t) & 1u) == 0)
        return;
    const LfoParams& p = params_[ri][tiIdx];
    if (p.bypass)
        return;
    const float val = seqLfoVal_[ri][tiIdx];
    if (hasMultiTargets(p))
    {
        for (const auto& slot : p.targets)
        {
            if (! slot.isActive() || slot.kind != LfoTargetKind::Catalogue || slot.depth == 0)
                continue;
            const int clampedDepth = std::clamp<int>(slot.depth, -100, 100);
            if (slot.dest == ParamId::SeqStepProb)
            {
                probDeltaPct += val * static_cast<float>(clampedDepth);
            }
            else if (slot.dest == ParamId::SeqStepMute)
            {
                const float d = static_cast<float>(clampedDepth) / 100.0f;
                const float absD = d < 0.0f ? -d : d;
                const float signedVal = d > 0.0f ? val : -val;
                if (signedVal > (1.0f - absD))
                    stepMuted = true;
            }
        }
    }
    else
    {
        const float d = model::lfo::depth01(static_cast<float>(p.depth));
        if (d > 0.0f)
        {
            if (p.destination == ParamId::SeqStepProb)
                probDeltaPct += val * d * 100.0f;
            else if (p.destination == ParamId::SeqStepMute)
            {
                if (val > (1.0f - d))
                    stepMuted = true;
            }
        }
    }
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

void LfoStage::process(const BlockContext& ctx, int scene, std::span<const notes::NoteEvent> events, ModMatrix& matrix,
                       TrackPlugModPush pushTrack, FxPlugModPush pushFx, void* plugUser,
                       const fxbank::FxSlotBank* fx) noexcept
{
    scene &= kScenes - 1;
    focusedSendValid_ = true;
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
    std::array<std::uint8_t, kTracks> frame{};
    for (const auto& e : events)
    {
        if (e.track >= kTracks)
            continue;
        const int er = e.rack & (kScenes - 1);
        const auto eri = static_cast<std::size_t>(er);
        const auto t = static_cast<std::size_t>(e.track);
        if (((seqModMask_[eri] >> e.track) & 1u) != 0)
        {
            const auto& seqP = params_[eri][t];
            if (seqP.mode != model::LfoTriggerMode::Free)
            {
                const bool seqPad = seqP.triggerOn != model::LfoTriggerOn::Step && padTrigger(e);
                const bool seqStep = seqP.triggerOn != model::LfoTriggerOn::Pad && stepTrigger(e);
                if (seqPad || seqStep)
                    seqLfo_[eri][t].restartAt(ctx.ppqStart + ppqPerFrame * e.frame);
            }
        }
        if (concurrentRacks_ && er != scene)
            continue;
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

        const std::array<params::ParamId, model::kLfoTargets> prevCat = appliedTarget_[i];
        std::array<params::ParamId, model::kLfoTargets> nextCat{};
        nextCat.fill(kNoDest);
        std::array<float, model::kLfoTargets> nextAmt{};
        std::array<ActiveClapSlot, model::kLfoTargets> wantClap{};

        const bool multi = hasMultiTargets(p);
        if (! p.bypass)
        {
            if (multi)
            {
                const auto& lk = locks_[i];
                const float lockScale = (lk.mask & 2u) != 0 ? model::lfo::depth01(lk.value[1]) : 1.0f;
                for (int s = 0; s < model::kLfoTargets; ++s)
                {
                    const auto si = static_cast<std::size_t>(s);
                    const auto& slot = p.targets[si];
                    if (! slot.isActive())
                        continue;
                    const float signedDepth =
                        (static_cast<float>(std::clamp<int>(slot.depth, -100, 100)) / 100.0f) * lockScale;
                    if (signedDepth == 0.0f)
                        continue;
                    const float amt = v * signedDepth;
                    if (slot.kind == LfoTargetKind::Catalogue)
                    {
                        if (slot.dest == ParamId::SeqStepProb || slot.dest == ParamId::SeqStepMute)
                            continue;
                        nextCat[si] = slot.dest;
                        nextAmt[si] = amt;
                    }
                    else
                    {
                        auto& w = wantClap[si];
                        w.active = true;
                        w.kind = slot.kind;
                        w.rack = static_cast<std::uint8_t>(scene);
                        w.fxUnit = static_cast<std::uint8_t>(std::clamp<int>(slot.fxUnit, 0, base::kTrackChainMax - 1));
                        w.clapParamId = slot.clapParamId;
                        w.lastVal = clampF(0.5f + 0.5f * amt, 0.0f, 1.0f);
                        nextAmt[si] = amt;
                    }
                }
            }
            else if (p.destination < kNoDest && l.depth() > 0.0f && p.destination != ParamId::SeqStepProb &&
                     p.destination != ParamId::SeqStepMute) // legacy single-target path (LFO-009 / FX-084)
            {
                nextCat[0] = p.destination;
                nextAmt[0] = v * l.depth();
            }
        }

        // Release previously applied catalogue destinations that are no longer active in any slot.
        for (int s = 0; s < model::kLfoTargets; ++s)
        {
            const params::ParamId oldDest = prevCat[static_cast<std::size_t>(s)];
            if (oldDest >= kNoDest)
                continue;
            bool dupPrev = false;
            for (int k = 0; k < s; ++k)
                if (prevCat[static_cast<std::size_t>(k)] == oldDest)
                    dupPrev = true;
            if (dupPrev)
                continue;
            bool stillUsed = false;
            for (int k = 0; k < model::kLfoTargets; ++k)
                if (nextCat[static_cast<std::size_t>(k)] == oldDest)
                    stillUsed = true;
            if (! stillUsed)
                matrix.clear(t, oldDest, ModSource::Lfo);
        }

        bool anyApplied = false;
        appliedTarget_[i].fill(kNoDest);
        targetAmount_[i].fill(0.0f);

        // Sum offsets across slots sharing a ParamId and apply once per unique destination.
        for (int s = 0; s < model::kLfoTargets; ++s)
        {
            const params::ParamId dest = nextCat[static_cast<std::size_t>(s)];
            if (dest >= kNoDest)
                continue;
            bool alreadySet = false;
            for (int k = 0; k < s; ++k)
                if (nextCat[static_cast<std::size_t>(k)] == dest)
                    alreadySet = true;
            if (alreadySet)
                continue;
            float sumAmt = 0.0f;
            for (int k = s; k < model::kLfoTargets; ++k)
                if (nextCat[static_cast<std::size_t>(k)] == dest)
                    sumAmt += nextAmt[static_cast<std::size_t>(k)];
            if (matrix.set(t, dest, ModSource::Lfo, ModKind::Offset, sumAmt))
            {
                anyApplied = true;
                for (int k = s; k < model::kLfoTargets; ++k)
                    if (nextCat[static_cast<std::size_t>(k)] == dest)
                    {
                        appliedTarget_[i][static_cast<std::size_t>(k)] = dest;
                        targetAmount_[i][static_cast<std::size_t>(k)] = nextAmt[static_cast<std::size_t>(k)];
                    }
            }
        }

        // Apply CLAP slots (ClapFx / ClapTrack) with clean single-shot spring-back release on change/disable.
        for (int s = 0; s < model::kLfoTargets; ++s)
        {
            const auto si = static_cast<std::size_t>(s);
            auto& prev = appliedClap_[i][si];
            auto want = wantClap[si];
            if (want.active && want.kind == LfoTargetKind::ClapFx)
            {
                const int wantPslot =
                    fx != nullptr ? fx->insertSlotForRack(static_cast<int>(want.rack), t, want.fxUnit) : -1;
                want.fxSlot = (wantPslot >= 0 && wantPslot < base::kSparseTotalFxChainSlots)
                                  ? static_cast<std::int16_t>(wantPslot)
                                  : static_cast<std::int16_t>(-1);
            }
            const bool sameClap = want.active && prev.active && prev.kind == want.kind && prev.rack == want.rack &&
                                  prev.clapParamId == want.clapParamId &&
                                  (prev.kind != LfoTargetKind::ClapFx ||
                                   (prev.fxUnit == want.fxUnit && prev.fxSlot == want.fxSlot));
            if (prev.active && ! sameClap)
            {
                StripPlugMod rel{};
                rel.clapId = prev.clapParamId;
                rel.value01 = 0.0f;
                rel.base01 = 0.0f;
                rel.kind = StripPlugKind::Mod;
                rel.scene = prev.rack;
                rel.track = static_cast<std::uint8_t>(t);
                rel.flags = kStripModRelease;
                if (prev.kind == LfoTargetKind::ClapFx)
                {
                    const int pslot =
                        fx != nullptr ? fx->insertSlotForRack(static_cast<int>(prev.rack), t, prev.fxUnit) : -1;
                    if (pslot >= 0 && pslot < base::kSparseTotalFxChainSlots && pslot == prev.fxSlot)
                    {
                        rel.scope = StripPlugScope::FxSlot;
                        rel.fxSlot = static_cast<std::uint16_t>(pslot);
                        if (pushFx != nullptr)
                            pushFx(plugUser, pslot, rel);
                    }
                }
                else
                {
                    rel.scope = StripPlugScope::TrackInstrument;
                    rel.fxSlot = 0;
                    if (pushTrack != nullptr)
                        pushTrack(plugUser, static_cast<int>(prev.rack), t, rel);
                }
                prev = {};
            }
            if (want.active)
            {
                if (want.kind == LfoTargetKind::ClapFx)
                {
                    if (want.fxSlot >= 0 && want.fxSlot < base::kSparseTotalFxChainSlots)
                    {
                        if (! prev.active || prev.lastVal != want.lastVal)
                        {
                            StripPlugMod ev{};
                            ev.clapId = want.clapParamId;
                            ev.value01 = want.lastVal;
                            ev.base01 = 0.0f;
                            ev.kind = StripPlugKind::Mod;
                            ev.scene = want.rack;
                            ev.track = static_cast<std::uint8_t>(t);
                            ev.flags = kStripModActive;
                            ev.scope = StripPlugScope::FxSlot;
                            ev.fxSlot = static_cast<std::uint16_t>(want.fxSlot);
                            if (pushFx != nullptr)
                                pushFx(plugUser, static_cast<int>(want.fxSlot), ev);
                        }
                        prev = want;
                        targetAmount_[i][si] = nextAmt[si];
                        anyApplied = true;
                    }
                    else
                    {
                        prev = {};
                    }
                }
                else
                {
                    if (! prev.active || prev.lastVal != want.lastVal)
                    {
                        StripPlugMod ev{};
                        ev.clapId = want.clapParamId;
                        ev.value01 = want.lastVal;
                        ev.base01 = 0.0f;
                        ev.kind = StripPlugKind::Mod;
                        ev.scene = want.rack;
                        ev.track = static_cast<std::uint8_t>(t);
                        ev.flags = kStripModActive;
                        ev.scope = StripPlugScope::TrackInstrument;
                        ev.fxSlot = 0;
                        if (pushTrack != nullptr)
                            pushTrack(plugUser, static_cast<int>(want.rack), t, ev);
                    }
                    prev = want;
                    targetAmount_[i][si] = nextAmt[si];
                    anyApplied = true;
                }
            }
        }

        applied_[i] = appliedTarget_[i][0];
        amount_[i] = targetAmount_[i][0];
        if (anyApplied)
            appliedMask_ = static_cast<std::uint16_t>(appliedMask_ | bit);
        else
            appliedMask_ = static_cast<std::uint16_t>(appliedMask_ & ~bit);
    }
    dirty_ = 0;
}

void LfoStage::processBackgroundRacks(const BlockContext& ctx, int focusedScene,
                                      std::span<const notes::NoteEvent> events, fxbank::FxSlotBank& fx,
                                      ParamStateSink& sink, TrackPlugModPush pushTrack, FxPlugModPush pushFx,
                                      void* plugUser) noexcept
{
    focusedScene &= (kScenes - 1);
    const bool start = ctx.startedThisBlock;
    const double ppqPerFrame = ctx.frames > 0 ? (ctx.ppqEnd - ctx.ppqStart) / ctx.frames : 0.0;

    // If a background rack just became focused, release its background-applied modulation so the focused
    // ModMatrix owns it cleanly.
    if (bgAppliedMask_[static_cast<std::size_t>(focusedScene)] != 0)
    {
        const auto fsi = static_cast<std::size_t>(focusedScene);
        for (int t = 0; t < kTracks; ++t)
        {
            const auto tiIdx = static_cast<std::size_t>(t);
            const auto bit = static_cast<std::uint16_t>(1u << t);
            if ((bgAppliedMask_[fsi] & bit) == 0)
                continue;
            const std::array<params::ParamId, model::kLfoTargets> prevCat = bgAppliedTarget_[fsi][tiIdx];
            const std::array<std::int8_t, model::kLfoTargets> prevFx = bgAppliedFxType_[fsi][tiIdx];
            for (int s = 0; s < model::kLfoTargets; ++s)
            {
                const params::ParamId oldDest = prevCat[static_cast<std::size_t>(s)];
                if (oldDest >= kNoDest)
                    continue;
                bool dupPrev = false;
                for (int k = 0; k < s; ++k)
                    if (prevCat[static_cast<std::size_t>(k)] == oldDest)
                        dupPrev = true;
                if (dupPrev)
                    continue;
                const FxKnob knob = fxKnobOf(oldDest);
                if (knob.unit >= 0)
                {
                    const std::int8_t pt = prevFx[static_cast<std::size_t>(s)];
                    if (pt >= 0)
                    {
                        switch (knob.scope)
                        {
                        case FxKnobScope::Track:
                            fx.setTrackModulation(focusedScene, t, knob.unit, static_cast<int>(pt), knob.k, 0.0f);
                            break;
                        case FxKnobScope::Rack:
                            fx.setSlotModulation(fxbank::rackSlot(focusedScene, knob.unit), static_cast<int>(pt),
                                                 knob.k, 0.0f);
                            break;
                        case FxKnobScope::SendA:
                        case FxKnobScope::SendB:
                            break; // deferred to end-of-block cross-rack Send accumulator commit
                        }
                    }
                }
                else
                    sink.releaseRack(focusedScene, t, oldDest);
            }
            for (int s = 0; s < model::kLfoTargets; ++s)
            {
                auto& prevClap = bgAppliedClap_[fsi][tiIdx][static_cast<std::size_t>(s)];
                if (! prevClap.active)
                    continue;
                StripPlugMod rel{};
                rel.clapId = prevClap.clapParamId;
                rel.value01 = 0.0f;
                rel.base01 = 0.0f;
                rel.kind = StripPlugKind::Mod;
                rel.scene = prevClap.rack;
                rel.track = static_cast<std::uint8_t>(t);
                rel.flags = kStripModRelease;
                if (prevClap.kind == LfoTargetKind::ClapFx)
                {
                    const int pslot = fx.insertSlotForRack(static_cast<int>(prevClap.rack), t, prevClap.fxUnit);
                    if (pslot >= 0 && pslot < base::kSparseTotalFxChainSlots && pslot == prevClap.fxSlot)
                    {
                        rel.scope = StripPlugScope::FxSlot;
                        rel.fxSlot = static_cast<std::uint16_t>(pslot);
                        if (pushFx != nullptr)
                            pushFx(plugUser, pslot, rel);
                    }
                }
                else
                {
                    rel.scope = StripPlugScope::TrackInstrument;
                    rel.fxSlot = 0;
                    if (pushTrack != nullptr)
                        pushTrack(plugUser, static_cast<int>(prevClap.rack), t, rel);
                }
                prevClap = {};
            }
            bgAppliedTarget_[fsi][tiIdx].fill(kNoDest);
            bgAppliedFxType_[fsi][tiIdx].fill(-1);
            bgAppliedClap_[fsi][tiIdx].fill({});
        }
        bgAppliedMask_[fsi] = 0;
        bgAppliedRacksMask_ = static_cast<std::uint16_t>(bgAppliedRacksMask_ & ~(1u << focusedScene));
    }

    std::uint16_t pendingLockRacks = 0;
    for (const auto& e : events)
    {
        if (e.track >= kTracks || e.source != notes::NoteSource::Sequencer)
            continue;
        if (e.kind != notes::NoteKind::On && e.kind != notes::NoteKind::Half && e.kind != notes::NoteKind::LockOnly)
            continue;
        const int er = e.rack & (kScenes - 1);
        if (er == focusedScene)
            continue;
        if (e.locks != nullptr)
        {
            float v = 0.0f;
            if (e.locks->get(kLockSlots[0], v) || e.locks->get(kLockSlots[1], v) || e.locks->get(kLockSlots[2], v))
                pendingLockRacks = static_cast<std::uint16_t>(pendingLockRacks | (1u << er));
        }
        else if (bgLocks_[static_cast<std::size_t>(er)][static_cast<std::size_t>(e.track)].mask != 0)
        {
            pendingLockRacks = static_cast<std::uint16_t>(pendingLockRacks | (1u << er));
        }
    }

    const std::uint16_t candidateRacks = static_cast<std::uint16_t>(
        (bgActiveRacksMask_ | bgAppliedRacksMask_ | pendingLockRacks) & ~(1u << focusedScene));
    if (candidateRacks == 0 && bgSendPrevMask_ == 0)
        return;

    SendModAccum nextSend{};
    nextSend.type.fill(-1);
    if (focusedSendValid_ && scene_ == focusedScene && appliedMask_ != 0)
    {
        for (std::uint16_t fm = appliedMask_; fm != 0; fm = static_cast<std::uint16_t>(fm & (fm - 1u)))
        {
            const int ft = std::countr_zero(fm);
            const auto fi = static_cast<std::size_t>(ft);
            for (int s = 0; s < model::kLfoTargets; ++s)
            {
                const auto si = static_cast<std::size_t>(s);
                const params::ParamId dest = appliedTarget_[fi][si];
                if (dest >= kNoDest)
                    continue;
                const FxKnob knob = fxKnobOf(dest);
                if (knob.unit < 0 || (knob.scope != FxKnobScope::SendA && knob.scope != FxKnobScope::SendB))
                    continue;
                const int ls =
                    knob.scope == FxKnobScope::SendA ? fxbank::sendASlot(knob.unit) : fxbank::sendBSlot(knob.unit);
                const int type = fx.slot(ls).pending();
                const int key = sendAccumKey(ls, knob.k);
                if (type >= 0 && key >= 0)
                {
                    const auto ki = static_cast<std::size_t>(key);
                    nextSend.amount[ki] += targetAmount_[fi][si];
                    nextSend.type[ki] = static_cast<std::int8_t>(type);
                    nextSend.activeMask |= (std::uint32_t{1} << static_cast<unsigned>(key));
                }
            }
        }
    }

    for (std::uint16_t rm = candidateRacks; rm != 0; rm = static_cast<std::uint16_t>(rm & (rm - 1u)))
    {
        const int r = std::countr_zero(rm);
        const auto ri = static_cast<std::size_t>(r);

        // Process events belonging to rack r: sequencer restarts, step locks.
        std::uint16_t restart = 0;
        std::array<std::uint8_t, kTracks> frame{};
        frame.fill(0);
        for (const auto& e : events)
        {
            if (e.track >= kTracks)
                continue;
            if ((e.rack & (kScenes - 1)) != r)
                continue;
            const int t = e.track & (kTracks - 1);
            const auto tiIdx = static_cast<std::size_t>(t);
            const auto bit = static_cast<std::uint16_t>(1u << t);

            if (e.source == notes::NoteSource::Sequencer &&
                (e.kind == notes::NoteKind::On || e.kind == notes::NoteKind::Half ||
                 e.kind == notes::NoteKind::LockOnly))
            {
                auto& lk = bgLocks_[ri][tiIdx];
                std::uint8_t mask = 0, hold = 0;
                for (int k = 0; k < 3; ++k)
                {
                    float v = 0.0f;
                    const auto lbit = static_cast<std::uint8_t>(1u << k);
                    if (e.locks != nullptr && e.locks->get(kLockSlots[k], v))
                    {
                        mask = static_cast<std::uint8_t>(mask | lbit);
                        lk.value[k] = clampF(v, 0.0f, model::lfo::kKnobMax);
                        if (e.locks->change != nullptr && e.locks->change[kLockSlots[k]] != 0)
                            hold = static_cast<std::uint8_t>(hold | lbit);
                    }
                    else if ((lk.hold & lbit) != 0)
                    {
                        mask = static_cast<std::uint8_t>(mask | lbit);
                        hold = static_cast<std::uint8_t>(hold | lbit);
                    }
                }
                auto trackActive = [&](int rack, int track) noexcept -> bool
                {
                    const auto& pp = params_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)];
                    if (pp.bypass)
                        return false;
                    const auto& llk = bgLocks_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)];
                    if (hasMultiTargets(pp))
                    {
                        if ((llk.mask & 2u) != 0 && model::lfo::depth01(llk.value[1]) <= 0.0f)
                            return false;
                        for (const auto& ss : pp.targets)
                            if (ss.isActive() && ss.depth != 0)
                                return true;
                        return false;
                    }
                    if (pp.destination >= kNoDest)
                        return false;
                    const float depth = (llk.mask & 2u) != 0 ? llk.value[1] : static_cast<float>(pp.depth);
                    return model::lfo::depth01(depth) > 0.0f;
                };
                if (mask != lk.mask || mask != 0)
                {
                    bgDirty_[ri] = static_cast<std::uint16_t>(bgDirty_[ri] | bit);
                    lk.mask = mask;
                    lk.hold = hold;
                    if (trackActive(r, t))
                        bgActiveMask_[ri] = static_cast<std::uint16_t>(bgActiveMask_[ri] | bit);
                    else
                        bgActiveMask_[ri] = static_cast<std::uint16_t>(bgActiveMask_[ri] & ~bit);
                    if (bgActiveMask_[ri] != 0 || bgAppliedMask_[ri] != 0)
                        bgActiveRacksMask_ = static_cast<std::uint16_t>(bgActiveRacksMask_ | (1u << r));
                    else
                        bgActiveRacksMask_ = static_cast<std::uint16_t>(bgActiveRacksMask_ & ~(1u << r));
                }
                else
                {
                    lk.mask = mask;
                    lk.hold = hold;
                }
            }

            const auto& p = params_[ri][tiIdx];
            if (p.mode == model::LfoTriggerMode::Free)
                continue;
            const bool pad = p.triggerOn != model::LfoTriggerOn::Step && padTrigger(e);
            const bool step = p.triggerOn != model::LfoTriggerOn::Pad && stepTrigger(e);
            if (pad || step)
            {
                restart = static_cast<std::uint16_t>(restart | bit);
                frame[tiIdx] = e.frame;
            }
        }

        if (bgDirty_[ri] == 0 && restart == 0 && ! start && bgActiveMask_[ri] == 0 && bgAppliedMask_[ri] == 0)
        {
            if (bgAppliedMask_[ri] != 0)
                bgAppliedRacksMask_ = static_cast<std::uint16_t>(bgAppliedRacksMask_ | (1u << r));
            else
                bgAppliedRacksMask_ = static_cast<std::uint16_t>(bgAppliedRacksMask_ & ~(1u << r));
            continue;
        }

        constexpr std::uint16_t kAllMask = static_cast<std::uint16_t>((1u << kTracks) - 1u);
        const std::uint16_t workMask = static_cast<std::uint16_t>(bgDirty_[ri] | restart | bgActiveMask_[ri] |
                                                                  bgAppliedMask_[ri] | (start ? kAllMask : 0u));
        const auto& sp = params_[ri];

        for (std::uint16_t m = workMask; m != 0; m = static_cast<std::uint16_t>(m & (m - 1u)))
        {
            const int t = std::countr_zero(m);
            const auto i = static_cast<std::size_t>(t);
            const auto bit = static_cast<std::uint16_t>(1u << t);
            auto& l = bgLfo_[ri][i];
            const LfoParams& p = sp[i];
            auto& lk = bgLocks_[ri][i];

            if ((bgDirty_[ri] & bit) != 0)
            {
                const float speed = (lk.mask & 1u) != 0 ? lk.value[0] : p.speed;
                const float depth = (lk.mask & 2u) != 0 ? lk.value[1] : static_cast<float>(p.depth);
                const float phase = (lk.mask & 4u) != 0 ? lk.value[2] : static_cast<float>(p.phase);
                l.setShape(p.shape);
                if (p.sync)
                    l.setSyncQuarters(model::lfo::syncQuarters(speed, p.syncTable));
                else
                {
                    l.setSyncQuarters(0.0);
                    auto& last = bgSpeedSet_[ri][i];
                    if (last != speed)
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
            if (start)
                l.restartAt(ctx.ppqStart);
            if ((restart & bit) != 0)
                l.restartAt(ctx.ppqStart + ppqPerFrame * static_cast<double>(frame[i]));
            const float val = l.advanceBlock(ctx.bpm, ctx.ppqStart, ctx.playing);

            const std::array<params::ParamId, model::kLfoTargets> prevCat = bgAppliedTarget_[ri][i];
            const std::array<std::int8_t, model::kLfoTargets> prevFx = bgAppliedFxType_[ri][i];
            std::array<params::ParamId, model::kLfoTargets> nextCat{};
            nextCat.fill(kNoDest);
            std::array<float, model::kLfoTargets> nextAmt{};
            nextAmt.fill(0.0f);
            std::array<ActiveClapSlot, model::kLfoTargets> wantClap{};

            const bool multi = hasMultiTargets(p);
            if (! p.bypass)
            {
                if (multi)
                {
                    const float lockScale = (lk.mask & 2u) != 0 ? model::lfo::depth01(lk.value[1]) : 1.0f;
                    for (int s = 0; s < model::kLfoTargets; ++s)
                    {
                        const auto si = static_cast<std::size_t>(s);
                        const auto& slot = p.targets[si];
                        if (! slot.isActive())
                            continue;
                        if (slot.kind == LfoTargetKind::Catalogue &&
                            (slot.dest == ParamId::SeqStepProb || slot.dest == ParamId::SeqStepMute))
                            continue;
                        const float signedDepth =
                            (static_cast<float>(std::clamp<int>(slot.depth, -100, 100)) / 100.0f) * lockScale;
                        if (signedDepth == 0.0f)
                            continue;
                        const float amt = val * signedDepth;
                        if (slot.kind == LfoTargetKind::Catalogue)
                        {
                            nextCat[si] = slot.dest;
                            nextAmt[si] = amt;
                        }
                        else
                        {
                            auto& w = wantClap[si];
                            w.active = true;
                            w.kind = slot.kind;
                            w.rack = static_cast<std::uint8_t>(r);
                            w.fxUnit =
                                static_cast<std::uint8_t>(std::clamp<int>(slot.fxUnit, 0, base::kTrackChainMax - 1));
                            w.clapParamId = slot.clapParamId;
                            w.lastVal = clampF(0.5f + 0.5f * amt, 0.0f, 1.0f);
                            nextAmt[si] = amt;
                        }
                    }
                }
                else if (p.destination < kNoDest && l.depth() > 0.0f && p.destination != ParamId::SeqStepProb &&
                         p.destination != ParamId::SeqStepMute)
                {
                    nextCat[0] = p.destination;
                    nextAmt[0] = val * l.depth();
                }
            }

            // Release previously applied catalogue destinations no longer active.
            for (int s = 0; s < model::kLfoTargets; ++s)
            {
                const params::ParamId oldDest = prevCat[static_cast<std::size_t>(s)];
                if (oldDest >= kNoDest)
                    continue;
                bool dupPrev = false;
                for (int k = 0; k < s; ++k)
                    if (prevCat[static_cast<std::size_t>(k)] == oldDest)
                        dupPrev = true;
                if (dupPrev)
                    continue;
                bool stillUsed = false;
                for (int k = 0; k < model::kLfoTargets; ++k)
                    if (nextCat[static_cast<std::size_t>(k)] == oldDest)
                        stillUsed = true;
                if (stillUsed)
                    continue;
                const FxKnob knob = fxKnobOf(oldDest);
                const std::int8_t pt = prevFx[static_cast<std::size_t>(s)];
                if (knob.unit >= 0)
                {
                    if (pt >= 0)
                    {
                        switch (knob.scope)
                        {
                        case FxKnobScope::Track:
                            fx.setTrackModulation(r, t, knob.unit, static_cast<int>(pt), knob.k, 0.0f);
                            break;
                        case FxKnobScope::Rack:
                            fx.setSlotModulation(fxbank::rackSlot(r, knob.unit), static_cast<int>(pt), knob.k, 0.0f);
                            break;
                        case FxKnobScope::SendA:
                        case FxKnobScope::SendB:
                            break; // deferred to end-of-block cross-rack Send accumulator commit
                        }
                    }
                }
                else
                    sink.releaseRack(r, t, oldDest);
            }

            bool anyApplied = false;
            bgAppliedTarget_[ri][i].fill(kNoDest);
            bgAppliedFxType_[ri][i].fill(-1);

            // Apply active catalogue targets, summing offsets across shared ParamIds.
            for (int s = 0; s < model::kLfoTargets; ++s)
            {
                const params::ParamId dest = nextCat[static_cast<std::size_t>(s)];
                if (dest >= kNoDest)
                    continue;
                bool alreadySet = false;
                for (int k = 0; k < s; ++k)
                    if (nextCat[static_cast<std::size_t>(k)] == dest)
                        alreadySet = true;
                if (alreadySet)
                    continue;
                float sumAmt = 0.0f;
                for (int k = s; k < model::kLfoTargets; ++k)
                    if (nextCat[static_cast<std::size_t>(k)] == dest)
                        sumAmt += nextAmt[static_cast<std::size_t>(k)];

                const FxKnob knob = fxKnobOf(dest);
                if (knob.unit >= 0)
                {
                    std::int8_t appliedType = -1;
                    switch (knob.scope)
                    {
                    case FxKnobScope::Track:
                    {
                        const int pslot = fx.insertSlotForRack(r, t, knob.unit);
                        const int type = pslot >= 0 ? fx.physicalSlot(pslot).pending() : -1;
                        if (type >= 0)
                        {
                            const float amount = sumAmt;
                            fx.setTrackModulation(r, t, knob.unit, type, knob.k, amount);
                            appliedType = static_cast<std::int8_t>(type);
                            anyApplied = true;
                        }
                        break;
                    }
                    case FxKnobScope::Rack:
                    {
                        const int ls = fxbank::rackSlot(r, knob.unit);
                        const int type = ls >= 0 ? fx.slot(ls).pending() : -1;
                        if (type >= 0)
                        {
                            const float amount = sumAmt;
                            fx.setSlotModulation(ls, type, knob.k, amount);
                            appliedType = static_cast<std::int8_t>(type);
                            anyApplied = true;
                        }
                        break;
                    }
                    case FxKnobScope::SendA:
                    {
                        const int ls = fxbank::sendASlot(knob.unit);
                        const int type = ls >= 0 ? fx.slot(ls).pending() : -1;
                        const int key = sendAccumKey(ls, knob.k);
                        if (type >= 0 && key >= 0)
                        {
                            const auto ki = static_cast<std::size_t>(key);
                            nextSend.amount[ki] += sumAmt;
                            nextSend.type[ki] = static_cast<std::int8_t>(type);
                            nextSend.activeMask |= (std::uint32_t{1} << static_cast<unsigned>(key));
                            appliedType = static_cast<std::int8_t>(type);
                            anyApplied = true;
                        }
                        break;
                    }
                    case FxKnobScope::SendB:
                    {
                        const int ls = fxbank::sendBSlot(knob.unit);
                        const int type = ls >= 0 ? fx.slot(ls).pending() : -1;
                        const int key = sendAccumKey(ls, knob.k);
                        if (type >= 0 && key >= 0)
                        {
                            const auto ki = static_cast<std::size_t>(key);
                            nextSend.amount[ki] += sumAmt;
                            nextSend.type[ki] = static_cast<std::int8_t>(type);
                            nextSend.activeMask |= (std::uint32_t{1} << static_cast<unsigned>(key));
                            appliedType = static_cast<std::int8_t>(type);
                            anyApplied = true;
                        }
                        break;
                    }
                    }
                    for (int k = s; k < model::kLfoTargets; ++k)
                        if (nextCat[static_cast<std::size_t>(k)] == dest)
                        {
                            bgAppliedTarget_[ri][i][static_cast<std::size_t>(k)] = dest;
                            bgAppliedFxType_[ri][i][static_cast<std::size_t>(k)] = appliedType;
                        }
                }
                else
                {
                    if (sink.modulateRack(r, t, dest, ModValue{sumAmt, 0.0f, false}))
                    {
                        anyApplied = true;
                        for (int k = s; k < model::kLfoTargets; ++k)
                            if (nextCat[static_cast<std::size_t>(k)] == dest)
                            {
                                bgAppliedTarget_[ri][i][static_cast<std::size_t>(k)] = dest;
                                bgAppliedFxType_[ri][i][static_cast<std::size_t>(k)] = -1;
                            }
                    }
                }
            }

            // CLAP targets.
            for (int s = 0; s < model::kLfoTargets; ++s)
            {
                const auto si = static_cast<std::size_t>(s);
                auto& prevClap = bgAppliedClap_[ri][i][si];
                auto want = wantClap[si];
                if (want.active && want.kind == LfoTargetKind::ClapFx)
                {
                    const int wantPslot = fx.insertSlotForRack(r, t, want.fxUnit);
                    want.fxSlot = (wantPslot >= 0 && wantPslot < base::kSparseTotalFxChainSlots)
                                      ? static_cast<std::int16_t>(wantPslot)
                                      : static_cast<std::int16_t>(-1);
                }
                const bool sameClap = want.active && prevClap.active && prevClap.kind == want.kind &&
                                      prevClap.rack == want.rack && prevClap.clapParamId == want.clapParamId &&
                                      (prevClap.kind != LfoTargetKind::ClapFx ||
                                       (prevClap.fxUnit == want.fxUnit && prevClap.fxSlot == want.fxSlot));
                if (prevClap.active && ! sameClap)
                {
                    StripPlugMod rel{};
                    rel.clapId = prevClap.clapParamId;
                    rel.value01 = 0.0f;
                    rel.base01 = 0.0f;
                    rel.kind = StripPlugKind::Mod;
                    rel.scene = prevClap.rack;
                    rel.track = static_cast<std::uint8_t>(t);
                    rel.flags = kStripModRelease;
                    if (prevClap.kind == LfoTargetKind::ClapFx)
                    {
                        const int pslot = fx.insertSlotForRack(static_cast<int>(prevClap.rack), t, prevClap.fxUnit);
                        if (pslot >= 0 && pslot < base::kSparseTotalFxChainSlots && pslot == prevClap.fxSlot)
                        {
                            rel.scope = StripPlugScope::FxSlot;
                            rel.fxSlot = static_cast<std::uint16_t>(pslot);
                            if (pushFx != nullptr)
                                pushFx(plugUser, pslot, rel);
                        }
                    }
                    else
                    {
                        rel.scope = StripPlugScope::TrackInstrument;
                        rel.fxSlot = 0;
                        if (pushTrack != nullptr)
                            pushTrack(plugUser, static_cast<int>(prevClap.rack), t, rel);
                    }
                    prevClap = {};
                }
                if (want.active)
                {
                    if (want.kind == LfoTargetKind::ClapFx)
                    {
                        if (want.fxSlot >= 0 && want.fxSlot < base::kSparseTotalFxChainSlots)
                        {
                            if (! prevClap.active || prevClap.lastVal != want.lastVal)
                            {
                                StripPlugMod ev{};
                                ev.clapId = want.clapParamId;
                                ev.value01 = want.lastVal;
                                ev.base01 = 0.0f;
                                ev.kind = StripPlugKind::Mod;
                                ev.scene = want.rack;
                                ev.track = static_cast<std::uint8_t>(t);
                                ev.flags = kStripModActive;
                                ev.scope = StripPlugScope::FxSlot;
                                ev.fxSlot = static_cast<std::uint16_t>(want.fxSlot);
                                if (pushFx != nullptr)
                                    pushFx(plugUser, static_cast<int>(want.fxSlot), ev);
                            }
                            prevClap = want;
                            anyApplied = true;
                        }
                        else
                        {
                            prevClap = {};
                        }
                    }
                    else
                    {
                        if (! prevClap.active || prevClap.lastVal != want.lastVal)
                        {
                            StripPlugMod ev{};
                            ev.clapId = want.clapParamId;
                            ev.value01 = want.lastVal;
                            ev.base01 = 0.0f;
                            ev.kind = StripPlugKind::Mod;
                            ev.scene = want.rack;
                            ev.track = static_cast<std::uint8_t>(t);
                            ev.flags = kStripModActive;
                            ev.scope = StripPlugScope::TrackInstrument;
                            ev.fxSlot = 0;
                            if (pushTrack != nullptr)
                                pushTrack(plugUser, static_cast<int>(want.rack), t, ev);
                        }
                        prevClap = want;
                        anyApplied = true;
                    }
                }
            }

            if (anyApplied)
                bgAppliedMask_[ri] = static_cast<std::uint16_t>(bgAppliedMask_[ri] | bit);
            else
                bgAppliedMask_[ri] = static_cast<std::uint16_t>(bgAppliedMask_[ri] & ~bit);
        }

        bgDirty_[ri] = 0;
        if (bgActiveMask_[ri] == 0 && bgAppliedMask_[ri] == 0)
            bgActiveRacksMask_ = static_cast<std::uint16_t>(bgActiveRacksMask_ & ~(1u << r));
        else
            bgActiveRacksMask_ = static_cast<std::uint16_t>(bgActiveRacksMask_ | (1u << r));
        if (bgAppliedMask_[ri] != 0)
            bgAppliedRacksMask_ = static_cast<std::uint16_t>(bgAppliedRacksMask_ | (1u << r));
        else
            bgAppliedRacksMask_ = static_cast<std::uint16_t>(bgAppliedRacksMask_ & ~(1u << r));
    }

    // Commit accumulated global SendA/SendB modulation once per block; clear keys only when no rack modulates them.
    for (std::uint32_t m = nextSend.activeMask; m != 0; m &= m - 1u)
    {
        const int key = std::countr_zero(m);
        const auto ki = static_cast<std::size_t>(key);
        const int ls = fxbank::kSendASlotBase + (key / base::kKnobs);
        const int knob = key % base::kKnobs;
        if (nextSend.type[ki] >= 0)
            fx.setSlotModulation(ls, static_cast<int>(nextSend.type[ki]), knob, nextSend.amount[ki]);
    }
    for (std::uint32_t m = bgSendPrevMask_ & ~nextSend.activeMask; m != 0; m &= m - 1u)
    {
        const int key = std::countr_zero(m);
        const auto ki = static_cast<std::size_t>(key);
        const int ls = fxbank::kSendASlotBase + (key / base::kKnobs);
        const int knob = key % base::kKnobs;
        if (bgSendPrevType_[ki] >= 0)
            fx.setSlotModulation(ls, static_cast<int>(bgSendPrevType_[ki]), knob, 0.0f);
    }
    bgSendPrevMask_ = nextSend.activeMask;
    bgSendPrevType_ = nextSend.type;
}

// ---- TrackModSink ----

bool TrackModSink::modulate(int track, params::ParamId dest, const ModValue& v) noexcept
{
    return apply(rack_, track, dest, &v);
}

void TrackModSink::release(int track, params::ParamId dest) noexcept
{
    apply(rack_, track, dest, nullptr);
}

bool TrackModSink::modulateRack(int rack, int track, params::ParamId dest, const ModValue& v) noexcept
{
    return apply(rack, track, dest, &v);
}

void TrackModSink::releaseRack(int rack, int track, params::ParamId dest) noexcept
{
    apply(rack, track, dest, nullptr);
}

bool TrackModSink::liveValue01(int rack, int track, params::ParamId dest, const ModValue& v,
                               float& out01) const noexcept
{
    const int r = (rack >= 0 && rack < kScenes) ? rack : (sources_ != nullptr ? sources_->focusedRack() : 0);
    switch (dest)
    {
    case ParamId::TrackVolume:
        if (mixer_ == nullptr || track < 0 || track >= kTracks)
            return false;
        out01 = clampF(static_cast<float>(mixer_->applied(r, track).volume) / 127.0f, 0.0f, 1.0f);
        return true;
    case ParamId::TrackPan:
        if (mixer_ == nullptr || track < 0 || track >= kTracks)
            return false;
        out01 = clampF((static_cast<float>(mixer_->applied(r, track).pan) + 64.0f) / 128.0f, 0.0f, 1.0f);
        return true;
    case ParamId::SendAmount:
        if (mixer_ == nullptr || track < 0 || track >= kTracks)
            return false;
        out01 = clampF(static_cast<float>(mixer_->applied(r, track).send) / 127.0f, 0.0f, 1.0f);
        return true;
    case ParamId::SendAmountB:
        if (mixer_ == nullptr || track < 0 || track >= kTracks)
            return false;
        out01 = clampF(static_cast<float>(mixer_->applied(r, track).sendB) / 127.0f, 0.0f, 1.0f);
        return true;
    case ParamId::RackVolume:
        if (mixer_ == nullptr)
            return false;
        out01 = clampF(static_cast<float>(mixer_->appliedRackBus(r).volume) / 127.0f, 0.0f, 1.0f);
        return true;
    case ParamId::RackPan:
        if (mixer_ == nullptr)
            return false;
        out01 = clampF((static_cast<float>(mixer_->appliedRackBus(r).pan) + 64.0f) / 128.0f, 0.0f, 1.0f);
        return true;
    case ParamId::RackSendA:
        if (mixer_ == nullptr)
            return false;
        out01 = clampF(static_cast<float>(mixer_->appliedRackBus(r).send) / 127.0f, 0.0f, 1.0f);
        return true;
    case ParamId::RackSendB:
        if (mixer_ == nullptr)
            return false;
        out01 = clampF(static_cast<float>(mixer_->appliedRackBus(r).sendB) / 127.0f, 0.0f, 1.0f);
        return true;
    case ParamId::PlaybackPitch:
    {
        if (sources_ == nullptr || track < 0 || track >= kTracks)
            return false;
        const float base = sources_->voicePool() != nullptr ? sources_->basePitchCents(r, track)
                                                            : sources_->sample(track).basePitchCents();
        const float base01 = clampF((base + kPitchSpanCents * 0.5f) / kPitchSpanCents, 0.0f, 1.0f);
        out01 = clampF(v.apply(base01), 0.0f, 1.0f);
        return true;
    }
    case ParamId::EnvAttack:
        if (sources_ == nullptr || track < 0 || track >= kTracks)
            return false;
        out01 = clampF(v.apply(static_cast<float>(sources_->envelopes().params(r, track).attack) / 127.0f), 0.0f, 1.0f);
        return true;
    case ParamId::EnvHold:
        if (sources_ == nullptr || track < 0 || track >= kTracks)
            return false;
        out01 = clampF(v.apply(static_cast<float>(sources_->envelopes().params(r, track).hold) / 128.0f), 0.0f, 1.0f);
        return true;
    case ParamId::EnvDecay:
        if (sources_ == nullptr || track < 0 || track >= kTracks)
            return false;
        out01 = clampF(v.apply(static_cast<float>(sources_->envelopes().params(r, track).decay) / 127.0f), 0.0f, 1.0f);
        return true;
    case ParamId::EnvSustain:
        if (sources_ == nullptr || track < 0 || track >= kTracks)
            return false;
        out01 = clampF(v.apply(static_cast<float>(sources_->envelopes().params(r, track).sustain) / 127.0f), 0.0f, 1.0f);
        return true;
    case ParamId::EnvRelease:
        if (sources_ == nullptr || track < 0 || track >= kTracks)
            return false;
        out01 = clampF(v.apply(static_cast<float>(sources_->envelopes().params(r, track).release) / 128.0f), 0.0f, 1.0f);
        return true;
    case ParamId::EnvVelocity:
        if (sources_ == nullptr || track < 0 || track >= kTracks)
            return false;
        out01 = clampF(v.apply(static_cast<float>(sources_->envelopes().params(r, track).velocity) / 127.0f), 0.0f, 1.0f);
        return true;
    case ParamId::SeqStepProb:
        out01 = clampF(v.apply(1.0f), 0.0f, 1.0f);
        return true;
    case ParamId::SeqStepMute:
        out01 = clampF(v.apply(0.0f), 0.0f, 1.0f);
        return true;
    case ParamId::PlaybackStart:
    case ParamId::PlaybackLength:
    case ParamId::SliceNumber:
        out01 = clampF(v.apply(0.5f), 0.0f, 1.0f);
        return true;
    default:
        return false;
    }
}

bool TrackModSink::apply(int rack, int track, params::ParamId dest, const ModValue* v) noexcept
{
    if (sources_ == nullptr || track < 0 || track >= kTracks)
        return false;
    const int r = (rack >= 0 && rack < kScenes) ? rack : sources_->focusedRack();
    switch (dest)
    {
    case ParamId::PlaybackPitch:
    {
        // Normalised over -24..+24 st; apply the matrix sum in one voice slot, clamped against the pitch the notes
        // play.
        float cents = 0.0f;
        if (v != nullptr)
        {
            const float base = sources_->voicePool() != nullptr ? sources_->basePitchCents(r, track)
                                                                : sources_->sample(track).basePitchCents();
            const float base01 = (base + kPitchSpanCents * 0.5f) / kPitchSpanCents;
            cents = v->apply(clampF(base01, 0.0f, 1.0f)) * kPitchSpanCents - kPitchSpanCents * 0.5f - base;
        }
        sources_->setTrackModCents(r, track, static_cast<int>(voice::ModSource::Lfo), cents);
        return true;
    }
    case ParamId::EnvVelocity:
        sources_->setTrackEnvModulation(r, track, AmpEnvField::Velocity, v);
        return true;
    case ParamId::EnvAttack:
        sources_->setTrackEnvModulation(r, track, AmpEnvField::Attack, v);
        return true;
    case ParamId::EnvHold:
        sources_->setTrackEnvModulation(r, track, AmpEnvField::Hold, v);
        return true;
    case ParamId::EnvRelease:
        sources_->setTrackEnvModulation(r, track, AmpEnvField::Release, v);
        return true;
    case ParamId::EnvDecay:
        sources_->setTrackEnvModulation(r, track, AmpEnvField::Decay, v);
        return true;
    case ParamId::EnvSustain:
        sources_->setTrackEnvModulation(r, track, AmpEnvField::Sustain, v);
        return true;
    case ParamId::SeqStepProb:
    case ParamId::SeqStepMute:
        return true;
    default:
        break;
    }
    if (mixer_ == nullptr)
        return false;
    switch (dest)
    {
    case ParamId::RackVolume:
    case ParamId::RackPan:
    case ParamId::RackSendA:
    case ParamId::RackSendB:
    {
        mix::Mixer::RackMod which{};
        float lo = 0.0f, range = 127.0f;
        if (dest == ParamId::RackVolume)
            which = mix::Mixer::RackMod::Volume;
        else if (dest == ParamId::RackPan)
        {
            which = mix::Mixer::RackMod::Pan;
            lo = -64.0f;
            range = 128.0f;
        }
        else if (dest == ParamId::RackSendA)
            which = mix::Mixer::RackMod::SendA;
        else
            which = mix::Mixer::RackMod::SendB;
        const auto wi = static_cast<std::size_t>(which);
        if (rack >= 0)
        {
            const float offset = v != nullptr ? v->offset01 * range : 0.0f;
            const bool overridden = v != nullptr && v->hasOverride;
            mixer_->setRackModulation(r, which, offset, overridden, overridden ? v->override01 * range + lo : 0.0f);
        }
        else
        {
            const int curRack = r;
            if (v == nullptr)
            {
                const int targetRack = lastRackModRack_[wi] >= 0 ? static_cast<int>(lastRackModRack_[wi]) : curRack;
                mixer_->setRackModulation(targetRack, which, 0.0f, false, 0.0f);
                lastRackModRack_[wi] = -1;
            }
            else
            {
                if (lastRackModRack_[wi] >= 0 && lastRackModRack_[wi] != curRack)
                    mixer_->setRackModulation(static_cast<int>(lastRackModRack_[wi]), which, 0.0f, false, 0.0f);
                const float offset = v->offset01 * range;
                const bool overridden = v->hasOverride;
                mixer_->setRackModulation(curRack, which, offset, overridden,
                                          overridden ? v->override01 * range + lo : 0.0f);
                lastRackModRack_[wi] = static_cast<std::int8_t>(curRack);
            }
        }
        return true;
    }
    case ParamId::ProjectSendVolume:
    case ParamId::ProjectSendBVolume:
    {
        const int bus = dest == ParamId::ProjectSendVolume ? 0 : 1;
        const float range = 127.0f;
        const float offset = v != nullptr ? v->offset01 * range : 0.0f;
        const bool overridden = v != nullptr && v->hasOverride;
        mixer_->setSendReturnModulation(bus, offset, overridden, overridden ? v->override01 * range : 0.0f);
        return true;
    }
    default:
        break;
    }
    mix::Mixer::StripMod which{};
    float lo = 0.0f, range = 127.0f;
    switch (dest)
    {
    case ParamId::TrackVolume:
        which = mix::Mixer::StripMod::Volume;
        break;
    case ParamId::TrackPan:
        which = mix::Mixer::StripMod::Pan;
        lo = -64.0f;
        range = 128.0f;
        break;
    case ParamId::SendAmount:
        which = mix::Mixer::StripMod::Send;
        break;
    case ParamId::SendAmountB:
        which = mix::Mixer::StripMod::SendB;
        break;
    default:
        return false;
    }
    // The mixer applies (override or its stored-or-locked value) + offset, clamped to the range.
    const float offset = v != nullptr ? v->offset01 * range : 0.0f;
    const bool overridden = v != nullptr && v->hasOverride;
    mixer_->setModulation(r, track, which, offset, overridden, overridden ? v->override01 * range + lo : 0.0f);
    return true;
}
} // namespace engine::mod
