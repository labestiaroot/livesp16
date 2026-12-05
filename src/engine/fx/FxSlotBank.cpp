// FxSlotBank — see FxSlotBank.h.
#include "engine/fx/FxSlotBank.h"

#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Plugin.h"

#include <bit>
#include <cstring>

namespace engine::fxbank
{
namespace
{
constexpr int kK = base::kKnobs;

float clamp01(float v) noexcept
{
    return v >= 0.0f ? (v <= 1.0f ? v : 1.0f) : 0.0f; // NaN -> 0 (FX-057)
}
} // namespace

FxSlotBank::FxSlotBank()
{
    for (auto& s : slots_)
        s = std::make_unique<::fx::FxProcessor>(); // rt-ok: message thread, construction
    for (int t = 0; t < base::kTracks; ++t)
    {
        auto& h = hooks_[static_cast<std::size_t>(t)];
        h.bank = this;
        h.target = Hook::Target::Track;
        h.busIndex = t;
    }
    for (int r = 0; r < base::kRackBuses; ++r)
    {
        auto& h = hooks_[static_cast<std::size_t>(base::kTracks + r)];
        h.bank = this;
        h.target = Hook::Target::Rack;
        h.busIndex = r;
    }
    {
        auto& hs = hooks_[static_cast<std::size_t>(base::kTracks + base::kRackBuses)];
        hs.bank = this;
        hs.target = Hook::Target::Send;
        hs.busIndex = 0;
        auto& hm = hooks_[static_cast<std::size_t>(base::kTracks + base::kRackBuses + 1)];
        hm.bank = this;
        hm.target = Hook::Target::Master;
        hm.busIndex = 0;
    }
    ctx_.triggerOffset.fill(-1);
}

FxSlotBank::~FxSlotBank() = default;

void FxSlotBank::Hook::process(float* l, float* r) noexcept
{
    switch (target)
    {
    case Target::Track:
        bank->processTrackChain(busIndex, l, r);
        break;
    case Target::Rack:
        bank->processRackChain(busIndex, l, r);
        break;
    case Target::Send:
        if (! bank->processSendChain(l, r)) // idle between fillHooks and now: keep the contract (silence)
        {
            std::memset(l, 0, sizeof(float) * base::kBlockFrames);
            std::memset(r, 0, sizeof(float) * base::kBlockFrames);
        }
        break;
    case Target::Master:
        bank->processMasterChain(l, r);
        break;
    }
}

void FxSlotBank::updateActiveBit(int s) noexcept
{
    const auto w = static_cast<std::size_t>(s >> 6);
    const std::uint64_t bit = std::uint64_t {1} << (s & 63);
    const auto& p = slot(s);
    if (! p.idle())
        activeSlotsMask_[w] |= bit;
    else
        activeSlotsMask_[w] &= ~bit;
    if (! p.idle() || p.current() >= 0 || p.pending() >= 0)
        occupiedMask_[w] |= bit;
    else
        occupiedMask_[w] &= ~bit;
}

void FxSlotBank::rebuildActiveMask() noexcept
{
    activeSlotsMask_.fill(0);
    occupiedMask_.fill(0);
    for (int s = 0; s < kFxSlots; ++s)
        updateActiveBit(s);
}

void FxSlotBank::fillHooks(mix::Hooks& h) noexcept
{
    if (! anyActive())
    {
        h.insert.fill(nullptr);
        h.rackFx.fill(nullptr);
        h.sendFx = nullptr;
        h.masterFx = nullptr;
        return;
    }
    for (int t = 0; t < base::kTracks; ++t)
        h.insert[static_cast<std::size_t>(t)] = insertIdle(t) ? nullptr : &hooks_[static_cast<std::size_t>(t)];
    for (int r = 0; r < base::kRackBuses; ++r)
        h.rackFx[static_cast<std::size_t>(r)] =
            rackIdle(r) ? nullptr : &hooks_[static_cast<std::size_t>(base::kTracks + r)];
    h.sendFx = sendIdle() ? nullptr : &hooks_[static_cast<std::size_t>(base::kTracks + base::kRackBuses)];
    h.masterFx = masterIdle() ? nullptr : &hooks_[static_cast<std::size_t>(base::kTracks + base::kRackBuses + 1)];
}

std::uint32_t FxSlotBank::claimTailTracks(BlockBuffers& b) noexcept
{
    std::uint32_t claimed = 0;
    if (! anyActive())
        return 0;
    for (int t = 0; t < base::kTracks; ++t)
        if (((b.activeTracks >> t) & 1u) == 0 && ! insertIdle(t))
        {
            b.track[static_cast<std::size_t>(t)].clear();
            claimed |= 1u << t;
        }
    return claimed;
}

std::uint16_t FxSlotBank::claimTailRacks(BlockBuffers& b) noexcept
{
    std::uint16_t claimed = 0;
    if (! anyActive())
        return 0;
    for (int r = 0; r < base::kRackBuses; ++r)
        if (((b.activeRacksMask >> r) & 1u) == 0 && ! rackIdle(r))
        {
            b.rackBus[static_cast<std::size_t>(r)].clear();
            b.activeRacksMask = static_cast<std::uint16_t>(b.activeRacksMask | (1u << r));
            claimed = static_cast<std::uint16_t>(claimed | (1u << r));
        }
    return claimed;
}

void FxSlotBank::build(const ::fx::EffectRegistry& registry, std::span<const std::string_view> enabledFlags,
                       ::fx::Instances instances)
{
    instances_ = instances;
    insertTypes_ = ::fx::listFor(registry, ::fx::SlotKind::Insert, enabledFlags);
    sendTypes_ = ::fx::listFor(registry, ::fx::SlotKind::Send, enabledFlags);
    masterTypes_ = ::fx::listFor(registry, ::fx::SlotKind::Master, enabledFlags);
    for (int k = 0; k < 3; ++k)
    {
        const auto list =
            types(k == 0 ? ::fx::SlotKind::Insert : (k == 1 ? ::fx::SlotKind::Send : ::fx::SlotKind::Master));
        auto& t = pluginType_[static_cast<std::size_t>(k)];
        t = -1;
        for (std::size_t i = 0; i < list.size() && t < 0; ++i)
            if (::fx::isPluginEffect(*list[i]))
                t = static_cast<std::int8_t>(i);
    }
    for (int s = 0; s < kFxSlots; ++s)
    {
        const auto list = types(kindOf(s));
        slot(s).build(kindOf(s), list, instances);
        auto& st = state_[static_cast<std::size_t>(s)];
        st = SlotParams {};
        st.stored.assign(list.size() * kK, 0.0f); // rt-ok: message thread, build()
        sidechain_[static_cast<std::size_t>(s)] = {};
        attachPlugin(s);
    }
    rebuildActiveMask();
}

::fx::effects::Plugin* FxSlotBank::pluginEffect(int s) const noexcept
{
    const auto k = kindOf(s);
    const int t = pluginType_[k == ::fx::SlotKind::Insert ? 0u : (k == ::fx::SlotKind::Send ? 1u : 2u)];
    return t < 0 ? nullptr : static_cast<::fx::effects::Plugin*>(slot(s).effect(t)); // isPluginEffect: its class
}

void FxSlotBank::attachPlugin(int s) noexcept
{
    if (auto* p = pluginEffect(s); p != nullptr && p->node() != plugins_[static_cast<std::size_t>(s)])
        p->setNode(plugins_[static_cast<std::size_t>(s)]);
}

void FxSlotBank::setPlugin(int s, ::fx::HostedEffect* node) noexcept
{
    if (! validSlot(s))
        return;
    auto& cell = plugins_[static_cast<std::size_t>(s)];
    ::fx::HostedEffect* old = cell;
    if (old == node)
        return;
    cell = node;
    attachPlugin(s);
    if (old != nullptr)
        old->drop(ctx_); // never run again here
}

void FxSlotBank::clearPlugins() noexcept
{
    for (int s = 0; s < kFxSlots; ++s)
    {
        plugins_[static_cast<std::size_t>(s)] = nullptr;
        if (auto* p = pluginEffect(s))
            p->setNode(nullptr);
    }
}

std::unique_ptr<::fx::EffectBase> FxSlotBank::acquireInstance(int s, int type)
{
    if (! validSlot(s))
        return nullptr;
    const auto* desc = slot(s).descriptor(type);
    if (desc == nullptr)
        return nullptr;
    return devicePool_.acquire(desc);
}

::fx::EffectBase* FxSlotBank::takeReleased() noexcept
{
    for (auto& s : slots_)
        if (s->hasReleased())
            return s->takeReleased();
    return nullptr;
}

void FxSlotBank::retireReleased(std::uint64_t blockIndex) noexcept
{
    while (devicePool_.canRetire())
    {
        auto* e = takeReleased();
        if (e == nullptr)
            break;
        if (! devicePool_.retire(e, nullptr, blockIndex))
            break;
    }
}

std::span<const ::fx::EffectDescriptor* const> FxSlotBank::types(::fx::SlotKind k) const noexcept
{
    return k == ::fx::SlotKind::Insert ? insertTypes_ : (k == ::fx::SlotKind::Send ? sendTypes_ : masterTypes_);
}

bool FxSlotBank::prepare(double sampleRate, int maxBlock)
{
    for (auto& s : slots_)
        if (! s->prepare(sampleRate, maxBlock))
            return false;
    devicePool_.prepare(sampleRate, maxBlock, ::fx::allocationModeOf(instances_));
    const auto f = ::fx::flagsFor(mode_);
    for (int u = 0; u < kSendUnits; ++u)
        slot(sendSlot(u)).setDisabled(f.sendDisabled);
    for (int u = 0; u < kMasterUnits; ++u)
        slot(masterSlot(u)).setDisabled(f.masterDisabled);
    midiMask_ = 0;
    if (metered_ >= 0)
        slot(metered_).setMetered(true);
    rebuildActiveMask();
    return true;
}

float FxSlotBank::stored(int s, int type, int k) const noexcept
{
    if (! validSlot(s) || type < 0 || k < 0 || k >= kK)
        return 0.0f;
    const auto& st = state_[static_cast<std::size_t>(s)];
    const auto i = static_cast<std::size_t>(type * kK + k);
    return i < st.stored.size() ? st.stored[i] : 0.0f;
}

void FxSlotBank::push(int s, int type, int k) noexcept
{
    const auto& st = state_[static_cast<std::size_t>(s)];
    float v = st.effective[k];
    if (((st.modMask >> k) & 1u) != 0 && st.modType == type)
        v = clamp01(v + st.amount[k]); // FX-084
    slot(s).setParam(type, k, v);
}

void FxSlotBank::retype(int s, int type) noexcept
{
    auto& st = state_[static_cast<std::size_t>(s)];
    st.lockMask = 0;
    if (type < 0)
        return;
    for (int k = 0; k < kK; ++k)
    {
        st.effective[k] = st.stored[static_cast<std::size_t>(type * kK + k)];
        push(s, type, k);
    }
}

void FxSlotBank::setType(int s, int type) noexcept
{
    if (! validSlot(s))
        return;
    auto& proc = slot(s);
    const int before = proc.pending();
    proc.requestType(type);
    if (proc.pending() != before)
        retype(s, proc.pending());
    updateActiveBit(s);
}

void FxSlotBank::setBypass(int s, bool on) noexcept
{
    if (! validSlot(s))
        return;
    slot(s).setBypass(on);
    updateActiveBit(s);
}

void FxSlotBank::setKnob(int s, int type, int k, float v01) noexcept
{
    if (! validSlot(s) || type < 0 || type >= slot(s).typeCount() || k < 0 || k >= kK)
        return;
    auto& proc = slot(s);
    auto& st = state_[static_cast<std::size_t>(s)];
    const float v = clamp01(v01);
    st.stored[static_cast<std::size_t>(type * kK + k)] = v;
    if (type != proc.pending())
        proc.setParam(type, k, v);           // the type's own instance keeps its last value (FX-006)
    else if (((st.lockMask >> k) & 1u) == 0) // FX-081: an edit during a lock changes only the stored value
    {
        st.effective[k] = v;
        push(s, type, k);
    }
    updateActiveBit(s);
}

void FxSlotBank::setOption(int s, int type, int which, int v) noexcept
{
    if (! validSlot(s))
        return;
    slot(s).setOption(type, which, v);
    updateActiveBit(s);
}

void FxSlotBank::setSidechain(int s, model::SidechainSource src) noexcept
{
    if (! validSlot(s))
        return;
    sidechain_[static_cast<std::size_t>(s)] = src.clamped();
    if (sidechainGraph_ != nullptr)
        sidechainGraph_->compile(sidechain_);
}

void FxSlotBank::applyScene(const FxSlotState& scene) noexcept
{
    for (int s = 0; s < kFxSlots; ++s)
    {
        const auto& in = scene.slot[static_cast<std::size_t>(s)];
        auto& proc = slot(s);
        auto& st = state_[static_cast<std::size_t>(s)];
        sidechain_[static_cast<std::size_t>(s)] = in.sidechain.clamped();
        proc.requestType(in.type);
        proc.setBypass(in.bypass != 0);
        const int t = proc.pending();
        if (t < 0)
        {
            st.lockMask = 0;
            continue;
        }
        for (int k = 0; k < kK; ++k)
            st.stored[static_cast<std::size_t>(t * kK + k)] = clamp01(in.params[k]);
        for (int i = 0; i < kSlotOptions; ++i)
            if (((in.optionMask >> i) & 1u) != 0)
                proc.setOption(t, i, in.options[i]);
        retype(s, t);
    }
    if (sidechainGraph_ != nullptr)
        sidechainGraph_->compile(sidechain_);
    setFxMode(::fx::fxModeFromValue(scene.fxMode));
    setQuirkProfile(scene.quirkMask);
    rebuildActiveMask();
}

void FxSlotBank::applyStepLocks(int track, const FxStepLocks& locks) noexcept
{
    if (track < 0 || track >= base::kTracks)
        return;
    for (int u = 0; u < 2; ++u)
    {
        const int s = insertSlot(track, u);
        const int t = slot(s).pending();
        auto& st = state_[static_cast<std::size_t>(s)];
        if (t < 0)
        {
            st.lockMask = 0;
            continue;
        }
        const std::uint8_t mask = locks.type[u] == t ? locks.mask[u] : 0; // FX-080
        for (int k = 0; k < kK; ++k)
        {
            const bool locked = ((mask >> k) & 1u) != 0;
            const float v = locked ? clamp01(locks.value[u][k]) : st.stored[static_cast<std::size_t>(t * kK + k)];
            if (v != st.effective[k])
            {
                st.effective[k] = v;
                push(s, t, k);
            }
        }
        st.lockMask = mask;
        updateActiveBit(s);
    }
}

void FxSlotBank::setModulation(int track, int unit, int type, int k, float amount) noexcept
{
    if (track < 0 || track >= base::kTracks || unit < 0 || unit >= kInsertUnits || k < 0 || k >= kK)
        return;
    const int s = insertSlot(track, unit);
    auto& st = state_[static_cast<std::size_t>(s)];
    if (st.modType != type) // the destination moved to another type: the old one's values return unmodulated
    {
        const std::uint8_t old = st.modMask;
        const int oldType = st.modType;
        st.modMask = 0;
        st.modType = static_cast<std::int8_t>(type);
        if (oldType >= 0 && oldType == slot(s).pending())
            for (int j = 0; j < kK; ++j)
                if (((old >> j) & 1u) != 0)
                    push(s, oldType, j);
    }
    const auto bit = static_cast<std::uint8_t>(1u << k);
    const bool was = (st.modMask & bit) != 0;
    if (amount == 0.0f)
        st.modMask = static_cast<std::uint8_t>(st.modMask & ~bit);
    else
        st.modMask = static_cast<std::uint8_t>(st.modMask | bit);
    st.amount[k] = amount;
    if (type == slot(s).pending() && (was || amount != 0.0f))
    {
        push(s, type, k); // FX-085: another type's destination does nothing
        updateActiveBit(s);
    }
}

void FxSlotBank::setFxMode(::fx::FxMode m) noexcept
{
    mode_ = m;
    const auto f = ::fx::flagsFor(mode_);
    for (int u = 0; u < kSendUnits; ++u)
    {
        const int s = sendSlot(u);
        slot(s).setDisabled(f.sendDisabled);
        updateActiveBit(s);
    }
    for (int u = 0; u < kMasterUnits; ++u)
    {
        const int s = masterSlot(u);
        slot(s).setDisabled(f.masterDisabled);
        updateActiveBit(s);
    }
}

void FxSlotBank::setQuirkProfile(std::uint32_t mask) noexcept
{
    for (auto& s : slots_)
        s->setQuirkProfile(mask);
    rebuildActiveMask();
}

void FxSlotBank::setMeteredSlot(int s) noexcept
{
    const int next = validSlot(s) ? s : -1;
    if (next == metered_)
        return;
    if (metered_ >= 0)
        slot(metered_).setMetered(false);
    metered_ = next;
    if (metered_ >= 0)
        slot(metered_).setMetered(true);
    spectrumTap_.releaseOwnership();
}

void FxSlotBank::onTransportStart() noexcept
{
    if (! restartLfos_ || ! anyActive())
        return;
    for (int w = 0; w < 3; ++w)
    {
        std::uint64_t m = activeSlotsMask_[static_cast<std::size_t>(w)];
        while (m != 0)
        {
            const int bit = std::countr_zero(m);
            const int s = (w << 6) + bit;
            if (s < kFxSlots)
                slot(s).retrigger();
            m &= m - 1;
        }
    }
}

void FxSlotBank::silenceAndClear() noexcept
{
    for (int w = 0; w < 3; ++w)
    {
        std::uint64_t m = occupiedMask_[static_cast<std::size_t>(w)] | activeSlotsMask_[static_cast<std::size_t>(w)];
        while (m != 0)
        {
            const int bit = std::countr_zero(m);
            const int s = (w << 6) + bit;
            if (s < kFxSlots)
            {
                slot(s).silenceAndClear();
                updateActiveBit(s);
            }
            m &= m - 1;
        }
    }
}

const ::fx::ProcessContext& FxSlotBank::beginBlock(const ::fx::ProcessContext& ctx, bool startedThisBlock) noexcept
{
    ++blockIndex_;
    triggerFlash_ = ctx.triggerMask;
    if (startedThisBlock)
        onTransportStart();
    if (ctx.midiTrackMask != midiMask_) // FX-002: inserts of a MIDI track are disabled
    {
        const auto changed = static_cast<std::uint16_t>(ctx.midiTrackMask ^ midiMask_);
        for (int t = 0; t < base::kTracks; ++t)
            if (((changed >> t) & 1u) != 0)
            {
                const bool midi = ((ctx.midiTrackMask >> t) & 1u) != 0;
                for (int u = 0; u < kInsertUnits; ++u)
                {
                    const int s = insertSlot(t, u);
                    slot(s).setDisabled(midi);
                    updateActiveBit(s);
                }
            }
        midiMask_ = ctx.midiTrackMask;
    }
    ctx_ = ctx;
    return ctx_;
}

void FxSlotBank::processSlotUnit(int s, float* l, float* r, bool isSend) noexcept
{
    auto& p = slot(s);
    if (p.idle())
        return;
    const auto& sc = sidechain_[static_cast<std::size_t>(s)];
    bool ran = false;
    if (sidechainGraph_ != nullptr && sc.isActive())
    {
        ::fx::ProcessContext local = ctx_;
        sidechainGraph_->resolveKey(s, local.sidechainL, local.sidechainR);
        ran = p.process(l, r, local);
    }
    else
    {
        ran = p.process(l, r, ctx_);
    }
    if (ran && s == metered_)
        spectrumTap_.pushStereoBlock(l, r);
    (void) isSend;
    updateActiveBit(s);
}

void FxSlotBank::processTrackChain(int track, float* l, float* r) noexcept
{
    if (track < 0 || track >= base::kTracks || insertIdle(track))
        return;
    const int base = insertSlot(track, 0);
    for (int u = 0; u < kInsertUnits; ++u)
        processSlotUnit(base + u, l, r, false);
}

void FxSlotBank::processRackChain(int rack, float* l, float* r) noexcept
{
    if (rack < 0 || rack >= base::kRackBuses || rackIdle(rack))
        return;
    const int base = rackSlot(rack, 0);
    for (int u = 0; u < kRackUnits; ++u)
        processSlotUnit(base + u, l, r, false);
}

bool FxSlotBank::processSendChain(float* l, float* r) noexcept
{
    if (sendIdle())
        return false;
    bool active = false;
    for (int u = 0; u < kSendUnits; ++u)
    {
        const int s = sendSlot(u);
        auto& p = slot(s);
        if (p.idle())
            continue;
        const auto& sc = sidechain_[static_cast<std::size_t>(s)];
        bool ran = false;
        if (sidechainGraph_ != nullptr && sc.isActive())
        {
            ::fx::ProcessContext local = ctx_;
            sidechainGraph_->resolveKey(s, local.sidechainL, local.sidechainR);
            ran = p.process(l, r, local);
        }
        else
        {
            ran = p.process(l, r, ctx_);
        }
        if (ran && s == metered_)
            spectrumTap_.pushStereoBlock(l, r);
        updateActiveBit(s);
        active = active || ran;
    }
    return active;
}

void FxSlotBank::processMasterChain(float* l, float* r) noexcept
{
    if (masterIdle())
        return;
    for (int u = 0; u < kMasterUnits; ++u)
        processSlotUnit(masterSlot(u), l, r, false);
}

void FxSlotBank::publish(FxMeterFeed& f) const noexcept
{
    f.blockIndex = blockIndex_;
    f.meteredSlot = static_cast<std::int16_t>(metered_);
    f.triggerFlash = triggerFlash_;
    f.runningMask = activeSlotsMask_;
    f.current.fill(-1);
    for (int w = 0; w < 3; ++w)
    {
        std::uint64_t m = occupiedMask_[static_cast<std::size_t>(w)] | activeSlotsMask_[static_cast<std::size_t>(w)];
        while (m != 0)
        {
            const int bit = std::countr_zero(m);
            const int s = (w << 6) + bit;
            if (s < kFxSlots)
                f.current[static_cast<std::size_t>(s)] = static_cast<std::int8_t>(slot(s).current());
            m &= m - 1;
        }
    }
    if (metered_ >= 0)
    {
        const auto& p = slot(metered_);
        f.inPeak = p.inPeak();
        f.outPeak = p.outPeak();
        f.telemetry[0] = p.telemetry(0);
        f.telemetry[1] = p.telemetry(1);
    }
    else
        f.inPeak = f.outPeak = f.telemetry[0] = f.telemetry[1] = 0.0f;
}
} // namespace engine::fxbank
