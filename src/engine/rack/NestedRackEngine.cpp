#include "engine/rack/NestedRackEngine.h"

#include <algorithm>
#include <cmath>

namespace engine::rack
{
void NestedRackEngine::prepare(double sampleRate) noexcept
{
    fs_ = sampleRate > 0.0 ? sampleRate : 44100.0;
    pool_.prepare(fs_);
    stepPhasePpq_.fill(0.0);
    stepPos_.fill(0);
    midiCount_ = 0;
    prng_ = 0x9E3779B9u;
}

void NestedRackEngine::reset() noexcept
{
    pool_.reset();
    stepPhasePpq_.fill(0.0);
    stepPos_.fill(0);
    midiCount_ = 0;
}

DspBudgetError NestedRackEngine::setCellMachine(int cell, TrackMachine machine, bool isPolyphonicPlugin,
                                                PluginCpuTier tier, bool allowInRack64) noexcept
{
    if (cell < 0 || cell >= kCells)
        return DspBudgetError::CellMachineExceedsDspBudget;
    const auto err = DspBudgetGovernor::validateRackCell(machine, isPolyphonicPlugin, tier, allowInRack64);
    if (err != DspBudgetError::Ok)
        return err;
    auto& c = cells_[static_cast<std::size_t>(cell)];
    if (machine == TrackMachine::ExternalMidi)
        c.kind = CellEngineKind::CellMidiLane;
    else if (machine == TrackMachine::Sampler || machine == TrackMachine::Slicer)
        c.kind = CellEngineKind::CellSampler;
    else
        c.kind = CellEngineKind::CellDrumSynth;
    return DspBudgetError::Ok;
}

void NestedRackEngine::setCellConfig(int cell, const NestedCellConfig& cfg) noexcept
{
    if (cell < 0 || cell >= kCells)
        return;
    NestedCellConfig sanitized = cfg;
    sanitized.stepLength = static_cast<std::uint8_t>(std::clamp<int>(cfg.stepLength, 1, kMaxCellSteps));
    sanitized.clockScale = std::clamp(cfg.clockScale, 0.25f, 4.0f);
    sanitized.chokeGroup = static_cast<std::uint8_t>(std::min<int>(cfg.chokeGroup, 16));
    cells_[static_cast<std::size_t>(cell)] = sanitized;
}

void NestedRackEngine::setCellSample(int cell, const core::audio::SampleBuffer* sample) noexcept
{
    if (cell < 0 || cell >= kCells)
        return;
    samples_[static_cast<std::size_t>(cell)] = sample;
}

bool NestedRackEngine::cellAudible(int cell) const noexcept
{
    bool anySolo = false;
    for (const auto& c : cells_)
        if (c.solo)
        {
            anySolo = true;
            break;
        }
    const auto& c = cells_[static_cast<std::size_t>(cell)];
    if (c.muted)
        return false;
    return ! anySolo || c.solo;
}

void NestedRackEngine::triggerCell(int cell, std::uint8_t velocity) noexcept
{
    if (cell < 0 || cell >= kCells || velocity == 0)
        return;
    const auto ci = static_cast<std::size_t>(cell);
    const auto& c = cells_[ci];
    if (c.kind == CellEngineKind::Empty || ! cellAudible(cell))
        return;
    if (c.kind == CellEngineKind::CellMidiLane)
    {
        if (midiCount_ < static_cast<int>(midiEvents_.size()))
            midiEvents_[static_cast<std::size_t>(midiCount_++)] = {static_cast<std::uint8_t>(cell), c.midiChannel,
                                                                   c.midiNote, velocity};
        return;
    }

    VoiceTrigger t;
    t.cell = static_cast<std::uint8_t>(cell);
    t.velocity = velocity;
    t.chokeGroup = c.chokeGroup;
    t.priority = c.priority;
    t.synth = c.kind == CellEngineKind::CellDrumSynth ? c.synth : SynthKind::None;
    t.sample = c.kind == CellEngineKind::CellSampler ? samples_[ci] : nullptr;
    t.gain = c.gain;
    t.pan = c.pan;
    t.pitchSemitones = c.pitchSemitones;
    t.cutoffHz = c.cutoffHz;
    t.resonance = c.resonance;
    t.attackMs = c.attackMs;
    t.holdMs = c.holdMs;
    t.releaseMs = c.releaseMs;
    t.reverse = c.reverse;
    t.startFrame = c.startFrame;
    t.endFrame = c.endFrame;
    pool_.trigger(t);
}

void NestedRackEngine::advanceSequencer(double ppqStart, double ppqEnd, bool playing) noexcept
{
    midiCount_ = 0;
    if (! playing || ppqEnd <= ppqStart)
        return;

    const double deltaPpq = ppqEnd - ppqStart;
    constexpr double kStepPpq = 0.25; // 1/16 note

    for (int cell = 0; cell < kCells; ++cell)
    {
        const auto ci = static_cast<std::size_t>(cell);
        const auto& c = cells_[ci];
        if (c.kind == CellEngineKind::Empty)
            continue;

        const double len = static_cast<double>(std::clamp<int>(c.stepLength, 1, kMaxCellSteps));
        const double scaledDelta = deltaPpq * static_cast<double>(c.clockScale);
        const double oldScaled = stepPhasePpq_[ci];
        const double newScaled = oldScaled + scaledDelta;
        stepPhasePpq_[ci] = newScaled;

        const long long prevStep =
            oldScaled <= 0.0 ? -1 : static_cast<long long>(std::floor((oldScaled - 1e-12) / kStepPpq));
        const long long nextStep =
            newScaled <= 0.0 ? -1 : static_cast<long long>(std::floor((newScaled - 1e-12) / kStepPpq));
        for (long long s = prevStep + 1; s <= nextStep; ++s)
        {
            const int stepIdx = static_cast<int>(std::fmod(static_cast<double>(s), len));
            stepPos_[ci] = static_cast<std::uint8_t>(stepIdx);
            const std::uint8_t vel = c.stepVelocity[static_cast<std::size_t>(stepIdx)];
            if (vel == 0)
                continue;
            const std::uint8_t prob = c.stepProbability[static_cast<std::size_t>(stepIdx)];
            if (prob > 0 && prob < 100)
            {
                prng_ ^= prng_ << 13;
                prng_ ^= prng_ >> 17;
                prng_ ^= prng_ << 5;
                if (static_cast<int>(prng_ % 100u) >= static_cast<int>(prob))
                    continue;
            }
            triggerCell(cell, vel);
        }
    }
}

stages::StereoBlock& NestedRackEngine::targetBuffer(int cell, RackRenderOutputs& out, int& bitOut) const noexcept
{
    const auto& c = cells_[static_cast<std::size_t>(cell)];
    // INV-LTG-05: Strict PFL Cue isolation — PFL Cue NEVER mixes into MAIN or OUT 3-8.
    if (c.pflCue || c.outputOverride == CellOutputTarget::PflCue)
    {
        bitOut = 6;
        return out.pflCue;
    }
    switch (c.outputOverride)
    {
    case CellOutputTarget::RackSubMix:
        bitOut = 0;
        return out.rackSubMix;
    case CellOutputTarget::Main:
        bitOut = 1;
        return out.main;
    case CellOutputTarget::Out34:
        bitOut = 2;
        return out.out34;
    case CellOutputTarget::Out56:
        bitOut = 3;
        return out.out56;
    case CellOutputTarget::Out78:
        bitOut = 4;
        return out.out78;
    case CellOutputTarget::FilterSend:
        bitOut = 5;
        return out.filterSend;
    case CellOutputTarget::PflCue:
        bitOut = 6;
        return out.pflCue;
    }
    bitOut = 0;
    return out.rackSubMix;
}

void NestedRackEngine::render(RackRenderOutputs& out, int frames) noexcept
{
    out.clear();
    const int n = std::clamp(frames, 0, kBlockFrames);
    if (n <= 0)
        return;

    for (int v = 0; v < kPoolVoices; ++v)
    {
        const auto& voice = pool_.voice(v);
        if (! voice.active())
            continue; // Idle-Sleep: 0% CPU
        const int cell = voice.cell() & 63;
        int bit = 0;
        stages::StereoBlock& dst = targetBuffer(cell, out, bit);
        if (pool_.renderVoice(v, dst.l, dst.r, n))
            out.activeMask = static_cast<std::uint8_t>(out.activeMask | (1u << bit));
    }
}

int NestedRackEngine::activeCellCount() const noexcept
{
    std::uint64_t mask = 0;
    for (int v = 0; v < kPoolVoices; ++v)
    {
        const auto& voice = pool_.voice(v);
        if (voice.active())
            mask |= (std::uint64_t{1} << (voice.cell() & 63));
    }
    int count = 0;
    while (mask != 0)
    {
        count += static_cast<int>(mask & 1u);
        mask >>= 1;
    }
    return count;
}
} // namespace engine::rack
