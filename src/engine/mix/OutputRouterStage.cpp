#include "engine/mix/OutputRouterStage.h"

#include "base/Limits.h"
#include "dsp/BlockOps.h"
#include "engine/mix/RouterKernels.h"

#include <cmath>
#include <cstring>

namespace engine::mix
{
namespace
{
constexpr int kN = kBlockFrames;
constexpr int kPhonesBit = static_cast<int>(OutPort::Phones);
constexpr unsigned kPairMask = (1u << kRouterPairs) - 1u; // OUT 1-2 … 7-8

int toIndex(float v, int lo, int hi) noexcept
{
    if (! (v == v))
        return lo;
    const int i = static_cast<int>(v < 0.0f ? v - 0.5f : v + 0.5f);
    return i < lo ? lo : (i > hi ? hi : i);
}
} // namespace

OutputRouterStage::OutputRouterStage() noexcept
{
    (void)outputTrimGain(0); // the lazy table, here (message thread)
    trim_.reset(outputTrimGain(1023));
    knob_.reset(outputTrimGain(1023));
    gate_.reset(1.0f);
}

void OutputRouterStage::prepare(double sampleRate) noexcept
{
    router_.prepare(sampleRate, {});
    router_.setPresent(static_cast<std::uint8_t>(present_ & kPairMask));
    phones_.prepare(sampleRate);
    monitor_.prepare(sampleRate);
    trim_.reset(trim_.target());
    knob_.reset(knob_.target());
    gate_.reset(gate_.target());
    buses_ = {};
    outputs_ = {};
    phonesPeak_[0] = phonesPeak_[1] = 0.0f;
    phonesClip_ = false;
}

bool OutputRouterStage::set(RoutingParam p, base::Scope scope, float value) noexcept
{
    // Scene parameters need a scene; track parameters a scene and a track; project parameters ignore the scope.
    const bool sceneOk = scope.scene.valid();
    const bool trackOk = scope.isTrack();
    const auto sc = static_cast<std::size_t>(sceneOk ? scope.scene.value() : 0);
    const auto track = static_cast<std::size_t>(trackOk ? scope.track.value() : 0);
    const bool current = sceneOk && scope.scene.value() == scene_;
    switch (p)
    {
    case RoutingParam::AssignMode:
        if (! sceneOk)
            return false;
        mode_[sc] = static_cast<std::uint8_t>(toIndex(value, 0, 1));
        if (current)
        {
            const auto m = static_cast<AssignMode>(mode_[sc]);
            router_.setMode(m);
            phones_.setMode(m);
        }
        return true;
    case RoutingParam::OutAssign:
        if (! trackOk)
            return false;
        assign_[sc][track] = static_cast<std::uint8_t>(toIndex(value, 0, kOutAssigns - 1));
        if (current)
            applyTrackAssign(static_cast<int>(track));
        return true;
    case RoutingParam::HeadphoneCue:
        if (! sceneOk)
            return false;
        cue_[sc] = static_cast<std::uint8_t>(toIndex(value, 0, kCues - 1));
        if (current)
            phones_.setCue(cue_[sc]);
        return true;
    case RoutingParam::MonitorLevel:
        monitor_.setLevel(value);
        return true;
    case RoutingParam::Monitor:
        monitor_.setOn(value >= 0.5f);
        return true;
    case RoutingParam::ThruBypass:
    {
        if (! trackOk)
            return false;
        auto& m = thruBypass_[sc];
        const auto bit = static_cast<std::uint16_t>(1u << track);
        m = static_cast<std::uint16_t>(value >= 0.5f ? (m | bit) : (m & ~bit));
        bypassDirty_ = bypassDirty_ || current;
        return true;
    }
    case RoutingParam::MainKnob:
    {
        const int i = toIndex(value, 0, 1023);
        knob_.setTarget(outputTrimGain(i), 0);
        gate_.setTarget(i == 0 ? 0.0f : 1.0f, 0);
        return true;
    }
    case RoutingParam::Count:
        break;
    }
    return false;
}

void OutputRouterStage::applyTrackAssign(int track) noexcept
{
    router_.setAssign(track,
                      outAssignFromIndex(assign_[static_cast<std::size_t>(scene_)][static_cast<std::size_t>(track)]));
}

void OutputRouterStage::setScene(int scene) noexcept
{
    if (scene < 0 || scene >= kScenes || scene == scene_)
        return;
    scene_ = scene;
    const auto m = static_cast<AssignMode>(mode_[static_cast<std::size_t>(scene)]);
    router_.setMode(m);
    phones_.setMode(m);
    phones_.setCue(cue_[static_cast<std::size_t>(scene)]);
    for (int t = 0; t < kTracks; ++t)
        applyTrackAssign(t);
    bypassDirty_ = true;
}

void OutputRouterStage::setTopology(const AudioTopology& t) noexcept
{
    const auto portMask = static_cast<std::uint8_t>(t.outputs | bit(OutPort::Main));
    if (portMask == present_)
        return;
    present_ = portMask;
    router_.setPresent(static_cast<std::uint8_t>(present_ & kPairMask));
}

void OutputRouterStage::setOutputTrim(float index) noexcept
{
    trim_.setTarget(outputTrimGain(toIndex(index, 0, 1023)), 0);
}

void OutputRouterStage::monitor(BlockBuffers& b, Mixer& m) noexcept
{
    monitor_.process(b.inputL, b.inputR, buses_);
    m.setMonitorInput(buses_.inputL, buses_.inputR);
}

void OutputRouterStage::process(BlockBuffers& b, const Mixer& m) noexcept
{
    const std::uint16_t audibleRacks = m.audibleRackMask();
    const bool focusedAudible = ((audibleRacks >> scene_) & 1u) != 0u && ! m.rackMuteSettledClosed(scene_);
    const std::uint32_t focusedValid = focusedAudible ? static_cast<std::uint32_t>(m.stripOutputMask()) : 0u;
    const TrackOutputs tracks{b.track.data(), focusedValid};
    const float* master[2] = {b.master.l, b.master.r};

    // BOMB #1: gate routedRackMask so muted / settled racks never emit audio to assigned analog outputs.
    std::uint16_t routedRackMask = 0;
    std::array<std::uint8_t, kRackBuses> rackAssigns{};
    for (std::uint32_t rm = m.rackOutputMask(); rm != 0u; rm &= rm - 1u)
    {
        const int r = __builtin_ctz(rm);
        if (((audibleRacks >> r) & 1u) == 0u || m.rackMuteSettledClosed(r))
            continue;
        const std::uint8_t oa = m.rackBus(r).outAssign;
        if (oa != 0u)
        {
            rackAssigns[static_cast<std::size_t>(r)] = oa;
            routedRackMask = static_cast<std::uint16_t>(routedRackMask | (1u << r));
        }
    }

    // BOMB #1 + #2: route direct-out tracks from ALL 16 audible racks (without double-summing focused rack tracks
    // already routed through `tracks`), plus Send A / Send B direct bus outputs.
    std::size_t extraCount = 0;
    for (std::uint32_t sm = static_cast<std::uint32_t>((b.rackStripOutRacks | m.trackOutRacksMask()) & audibleRacks);
         sm != 0u; sm &= sm - 1u)
    {
        const int r = __builtin_ctz(sm);
        if (m.rackMuteSettledClosed(r))
            continue;
        const auto ri = static_cast<std::size_t>(r);
        std::uint16_t mask = b.rackStripOut[ri];
        if (r == scene_)
            mask = static_cast<std::uint16_t>(mask & ~static_cast<std::uint16_t>(focusedValid));
        for (std::uint32_t tm = mask; tm != 0u; tm &= tm - 1u)
        {
            const int t = __builtin_ctz(tm);
            const auto ti = static_cast<std::size_t>(t);
            const std::uint8_t oa = assign_[ri][ti] != 0u ? assign_[ri][ti] : m.trackOutput(r, t);
            if (oa != 0u && extraCount < extraRoutes_.size())
                extraRoutes_[extraCount++] = {&b.rackTrack[ri][ti], outAssignFromIndex(static_cast<int>(oa))};
        }
    }
    if (m.sendReturnActive() && m.sendOutput(0) != 0u && extraCount < extraRoutes_.size())
        extraRoutes_[extraCount++] = {&m.sendReturn(), outAssignFromIndex(static_cast<int>(m.sendOutput(0)))};
    if (m.sendBReturnActive() && m.sendOutput(1) != 0u && extraCount < extraRoutes_.size())
        extraRoutes_[extraCount++] = {&m.sendBReturn(), outAssignFromIndex(static_cast<int>(m.sendOutput(1)))};

    router_.process(tracks, master, outputs_, b.rackBus.data(), routedRackMask, rackAssigns.data(),
                    std::span<const OutputRouter::ExtraRoute>(extraRoutes_.data(), extraCount));
    if (((present_ >> kPhonesBit) & 1u) == 0)
    {
        phonesPeak_[0] = phonesPeak_[1] = 0.0f;
        phonesClip_ = false;
        return; // no headphone port: nothing to compute
    }
    buses_.auxL = b.auxActive ? b.aux.l : nullptr;
    buses_.auxR = b.auxActive ? b.aux.r : nullptr;
    buses_.phonesL = b.phonesAuxActive ? b.phonesAux.l : nullptr;
    buses_.phonesR = b.phonesAuxActive ? b.phonesAux.r : nullptr;
    phones_.process(outputs_, master, buses_, phones_l_, phones_r_);
    if (phones_.sleeping())
    {
        phonesPeak_[0] = phonesPeak_[1] = 0.0f;
        phonesClip_ = false;
        return;
    }
    float pl = 0.0f, pr = 0.0f;
    for (int i = 0; i < kN; ++i)
    {
        const float al = std::fabs(phones_l_[i]);
        const float ar = std::fabs(phones_r_[i]);
        if (al > pl)
            pl = al;
        if (ar > pr)
            pr = ar;
    }
    phonesPeak_[0] = pl;
    phonesPeak_[1] = pr;
    phonesClip_ = pl >= 1.0f || pr >= 1.0f;
}

void OutputRouterStage::output(BlockBuffers& b) noexcept
{
    b.port.fill(nullptr); // FilterSend included (silent unless the analog-filter slot writes it after)
    bool silent = false;
    const float* mute = router_.muteAllGains(silent);
    const bool trimIdle = trim_.idle();
    const bool knobIdle = knob_.idle(), gateIdle = gate_.idle();
    if (! knobIdle)
        knob_.fill(knobGain_, kN);
    if (! gateIdle)
        gate_.fill(gateGain_, kN);
    if (silent)
    {
        if (! trimIdle)
            trim_.fill(nullptr, kN);
        return;
    }
    // Every output: × trim (MIX-060 / MIX-023), then × mute-all — the research device stage's order (device_out.py:
    // OutputVolume, then BulkMute), so the result is bit-exact with it (two multiplies only during a mute-all fade).
    const float tv = trim_.current();
    const bool unity = trimIdle && tv == 1.0f && mute == nullptr;
    if (! trimIdle)
        trim_.fill(gain_, kN);
    const auto emit = [&](int port, const float* l, const float* r, float* dl, float* dr) noexcept
    {
        if ((l == nullptr && r == nullptr) || ((present_ >> port) & 1u) == 0)
            return;
        // The MAIN OUT pot's factor of this port (1 = none): a constant, or a ramp (knobGain_ / gateGain_).
        const bool main = port == 0;
        const float k = main ? gate_.current() : knob_.current();
        const float* ramp = main ? (gateIdle ? nullptr : gateGain_) : (knobIdle ? nullptr : knobGain_);
        const bool knobUnity = ramp == nullptr && k == 1.0f;
        const bool rampsIdle = trimIdle && mute == nullptr && ramp == nullptr;
        const bool isPhones = port == kPhonesBit;
        const float thresh = isPhones ? base::kPhonesSleepThreshold : base::kIdleSleepThreshold;
        const bool lSilent = dsp::isBlockSilentBelow(l, kN, thresh);
        const bool rSilent = dsp::isBlockSilentBelow(r, kN, thresh);
        const bool pairSilent = rampsIdle && ((lSilent && rSilent) || tv == 0.0f || k == 0.0f);
        if (isPhones)
        {
            // SSOT-07: the HeadphoneRouter owns the phones sleep state (its own idle holdout on the same
            // -120 dBFS threshold); the stage suppresses the port on phones_.sleeping() directly instead of
            // counting a second idle counter that can drift out of phase with the router's. A wake is the
            // router's too: it renders the block before this stage runs, so the port re-emits the same block
            // the router wakes in.
            if (phones_.sleeping())
                return; // SLEEPING: b.port already initialized to nullptr
        }
        else if (pairSilent)
        {
            return; // b.port already initialized to nullptr
        }
        if (unity && knobUnity)
        {
            b.port[static_cast<std::size_t>(2 * port)] = (! isPhones && lSilent) ? nullptr : l;
            b.port[static_cast<std::size_t>(2 * port + 1)] = (! isPhones && rSilent) ? nullptr : r;
            return;
        }
        auto scaleChannel = [&](const float* src, float* dst, bool chSilent) noexcept -> const float*
        {
            if (src == nullptr || (! isPhones && rampsIdle && chSilent))
                return nullptr;
            if (trimIdle)
                routing::copyScale(dst, src, tv, kN);
            else
                routing::copyGain(dst, src, gain_, kN);
            if (mute != nullptr)
                routing::multiply(dst, mute, kN);
            if (ramp != nullptr)
                routing::multiply(dst, ramp, kN);
            else if (! knobUnity)
                routing::copyScale(dst, dst, k, kN);
            return dst;
        };
        b.port[static_cast<std::size_t>(2 * port)] = scaleChannel(l, dl, lSilent);
        b.port[static_cast<std::size_t>(2 * port + 1)] = scaleChannel(r, dr, rSilent);
    };
    for (int p = 0; p < kRouterPairs; ++p)
        emit(p, outputs_.ch[static_cast<std::size_t>(2 * p)], outputs_.ch[static_cast<std::size_t>(2 * p + 1)],
             port_[p][0], port_[p][1]);
    if (! (phones_.sleeping() && trimIdle && mute == nullptr && knobIdle))
        emit(kPhonesBit, phones_l_, phones_r_, port_[kRouterPairs][0], port_[kRouterPairs][1]);
}
} // namespace engine::mix
