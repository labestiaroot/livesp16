#include "engine/voice/stretch/StretchGovernor.h"

#include "engine/fx/FxSlotBank.h"

#include <bit>

namespace engine::voice::stretch
{
// FX weights (insertCycles/reverbCycles) track the post-PR-E1C/E1D bench_fx budgets (Distortion 14k worst case,
// reverb ~1.35x); the block deadline tracks bench_engine.cpp. See StretchGovernor.h (default ctor is the spec
// reference; cortexA9Calibrated()/postE1DCalibrated() carry the calibrated pair).
GovernorDecision govern(const GovernorInput& in, const GovernorConfig& cfg) noexcept
{
    GovernorDecision d;
    const int reverb = in.reverb > 0 ? 1 : 0;
    const int inserts = in.activeInserts > 0 ? in.activeInserts : 0;
    const int players = in.masterTempoVoices > 0 ? in.masterTempoVoices : 0;
    d.score = 8 * reverb + inserts + 2 * players;
    d.tier = d.score >= cfg.lowQualityScore ? 1 : 0;
    const double voice = cfg.voiceCycles[d.tier];
    d.predictedCycles = cfg.baseCycles + inserts * cfg.insertCycles + reverb * cfg.reverbCycles + players * voice;
    d.holdNew = d.predictedCycles + voice > cfg.deadlineCycles;
    return d;
}

GovernorInput governorInput(const fxbank::FxSlotBank& bank) noexcept
{
    GovernorInput in;
    if (! bank.anyActive())
        return in;
    const auto& mask = bank.sparseActiveSlotsMask();
    for (int w = 0; w < fxbank::kSparseMaskWords; ++w)
    {
        std::uint64_t m = mask[static_cast<std::size_t>(w)];
        while (m != 0)
        {
            const int bit = std::countr_zero(m);
            const int s = (w << 6) + bit;
            if (s < fxbank::kSparseFxSlots)
            {
                const auto& slot = bank.physicalSlot(s);
                const bool hasPlugin = bank.hasPluginPhysical(s);
                if (slot.tailSleeping() || (slot.idle() && ! hasPlugin) ||
                    (slot.current() < 0 && slot.pending() < 0 && ! hasPlugin))
                {
                    m &= m - 1;
                    continue;
                }
                if (s >= fxbank::kSparseSendSlotBase && s < fxbank::kSparseMasterSlotBase)
                {
                    const auto* d = slot.descriptor(slot.current());
                    if (d != nullptr && d->id == "reverb")
                        in.reverb = 1;
                    else
                        ++in.activeInserts;
                }
                else
                {
                    ++in.activeInserts;
                }
            }
            m &= m - 1;
        }
    }
    return in;
}
} // namespace engine::voice::stretch
