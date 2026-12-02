// FxSlotBank — see FxSlotBank.h.
#include "engine/fx/FxSlotBank.h"

#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Plugin.h"

#include <cstring>

namespace engine::fxbank
{
namespace
{
constexpr int kK = base::kKnobs;

float clamp01(float v) noexcept
{
    return v >= 0.0f ? (v <= 1.0f ? v : 1.0f) : 0.0f; // NaN → 0 (FX-057)
}
} // namespace

FxSlotBank::FxSlotBank()
{
    for (auto& s : slots_)
        s = std::make_unique<::fx::FxProcessor>(); // rt-ok: message thread, construction
    for (int i = 0; i < base::kTracks + 2; ++i)
    {
        auto& h = hooks_[static_cast<std::size_t>(i)];
        h.bank = this;
        h.which = i < base::kTracks ? i : (i == base::kTracks ? kSendSlot : kMasterSlot);
    }
    ctx_.triggerOffset.fill(-1);
}

FxSlotBank::~FxSlotBank() = default;

void FxSlotBank::Hook::process(float* l, float* r) noexcept
{
    if (which < base::kTracks)
        bank->processInsert(which, l, r);
    else if (which == kSendSlot)
    {
        if (! bank->processSend(l, r)) // idle between fillHooks and now: keep the contract (silence)
        {
            std::memset(l, 0, sizeof(float) * base::kBlockFrames);
            std::memset(r, 0, sizeof(float) * base::kBlockFrames);
        }
    }
    else
        bank->processMaster(l, r);
}

void FxSlotBank::fillHooks(mix::Hooks& h) noexcept
{
    for (int t = 0; t < base::kTracks; ++t)
        h.insert[static_cast<std::size_t>(t)] = insertIdle(t) ? nullptr : &hooks_[static_cast<std::size_t>(t)];
    h.sendFx = sendIdle() ? nullptr : &hooks_[base::kTracks];
    h.masterFx = masterIdle() ? nullptr : &hooks_[base::kTracks + 1];
}

std::uint32_t FxSlotBank::claimTailTracks(BlockBuffers& b) noexcept
{
    std::uint32_t claimed = 0;
    for (int t = 0; t < base::kTracks; ++t)
        if (((b.activeTracks >> t) & 1u) == 0 && ! insertIdle(t))
        {
            b.track[static_cast<std::size_t>(t)].clear();
            claimed |= 1u << t;
        }
    return claimed;
}

void FxSlotBank::build(const ::fx::EffectRegistry& registry, std::span<const std::string_view> enabledFlags,
                       ::fx::Instances instances)
{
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
        st = SlotParams{};
        st.stored.assign(list.size() * kK, 0.0f); // rt-ok: message thread, build()
        attachPlugin(s);
    }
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

::fx::EffectBase* FxSlotBank::takeReleased() noexcept
{
    for (auto& s : slots_)
        if (s->hasReleased())
            return s->takeReleased();
    return nullptr;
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
    const auto f = ::fx::flagsFor(mode_);
    slot(kSendSlot).setDisabled(f.sendDisabled);
    slot(kMasterSlot).setDisabled(f.masterDisabled);
    midiMask_ = 0;
    if (metered_ >= 0)
        slot(metered_).setMetered(true);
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
}

void FxSlotBank::setBypass(int s, bool on) noexcept
{
    if (validSlot(s))
        slot(s).setBypass(on);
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
}

void FxSlotBank::setOption(int s, int type, int which, int v) noexcept
{
    if (validSlot(s))
        slot(s).setOption(type, which, v);
}

void FxSlotBank::applyScene(const FxSlotState& scene) noexcept
{
    for (int s = 0; s < kFxSlots; ++s)
    {
        const auto& in = scene.slot[static_cast<std::size_t>(s)];
        auto& proc = slot(s);
        auto& st = state_[static_cast<std::size_t>(s)];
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
    setFxMode(::fx::fxModeFromValue(scene.fxMode));
    setQuirkProfile(scene.quirkMask);
}

void FxSlotBank::applyStepLocks(int track, const FxStepLocks& locks) noexcept
{
    if (track < 0 || track >= base::kTracks)
        return;
    for (int u = 0; u < kInsertUnits; ++u)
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
        push(s, type, k); // FX-085: another type's destination does nothing
}

void FxSlotBank::setFxMode(::fx::FxMode m) noexcept
{
    mode_ = m;
    const auto f = ::fx::flagsFor(mode_);
    slot(kSendSlot).setDisabled(f.sendDisabled);
    slot(kMasterSlot).setDisabled(f.masterDisabled);
}

void FxSlotBank::setQuirkProfile(std::uint32_t mask) noexcept
{
    for (auto& s : slots_)
        s->setQuirkProfile(mask);
}

void FxSlotBank::setMeteredSlot(int s) noexcept
{
    if (metered_ >= 0)
        slot(metered_).setMetered(false);
    metered_ = validSlot(s) ? s : -1;
    if (metered_ >= 0)
        slot(metered_).setMetered(true);
}

void FxSlotBank::onTransportStart() noexcept
{
    if (! restartLfos_)
        return;
    for (auto& s : slots_)
        s->retrigger();
}

void FxSlotBank::silenceAndClear() noexcept
{
    for (auto& s : slots_)
        s->silenceAndClear();
}

const ::fx::ProcessContext& FxSlotBank::beginBlock(const ::fx::ProcessContext& ctx, bool startedThisBlock) noexcept
{
    ++blockIndex_;
    triggerFlash_ = ctx.triggerMask;
    if (startedThisBlock)
        onTransportStart();
    if (ctx.midiTrackMask != midiMask_) // FX-002: both inserts of a MIDI track are disabled
    {
        const auto changed = static_cast<std::uint16_t>(ctx.midiTrackMask ^ midiMask_);
        for (int t = 0; t < base::kTracks; ++t)
            if (((changed >> t) & 1u) != 0)
            {
                const bool midi = ((ctx.midiTrackMask >> t) & 1u) != 0;
                for (int u = 0; u < kInsertUnits; ++u)
                    slot(insertSlot(t, u)).setDisabled(midi);
            }
        midiMask_ = ctx.midiTrackMask;
    }
    ctx_ = ctx;
    return ctx_;
}

void FxSlotBank::publish(FxMeterFeed& f) const noexcept
{
    f.blockIndex = blockIndex_;
    f.meteredSlot = static_cast<std::int8_t>(metered_);
    f.triggerFlash = triggerFlash_;
    f.runningMask = 0;
    for (int s = 0; s < kFxSlots; ++s)
    {
        const auto& p = slot(s);
        f.current[static_cast<std::size_t>(s)] = static_cast<std::int8_t>(p.current());
        if (! p.idle())
            f.runningMask |= std::uint64_t{1} << s;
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
