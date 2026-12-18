#include "app/EngineHost.h"

#include "audio/bridge/BridgeSet.h"
#include "base/Log.h"
#include "base/threads/Spawn.h"
#include "engine/parallel/ForkJoin.h"
#include "model/InputCodes.h"

#include <algorithm>
#include <cmath>

namespace app
{
namespace
{
// Device channel pairs in order; the desktop's map stops after OUT 7/8, the unit's codec group goes on with PHONES and
// FILTER SEND (platform/imx6/audio/CodecGroup.h: its logical channels 8/9 and 10/11).
constexpr engine::OutPort kPairs[] = {engine::OutPort::Main,  engine::OutPort::Out34,  engine::OutPort::Out56,
                                      engine::OutPort::Out78, engine::OutPort::Phones, engine::OutPort::FilterSend};
constexpr int kDesktopPairs = 4;
} // namespace

EngineHost::EngineHost(int outputChannels, int inputChannels, double rate, ChannelMap map,
                       ::fx::Instances fxInstances)
{
    const bool unit = map == ChannelMap::UnitCodecs;
    unit_ = unit;
    pairs_ = std::clamp(outputChannels / 2, 1, unit ? static_cast<int>(std::size(kPairs)) : kDesktopPairs);
    // The unit: LINE IN L/R, then the analog filter's return L/R (model/InputCodes.h kInReturnL/R).
    inputs_ = std::clamp(inputChannels, 0, unit ? model::input::kInReturnR + 1 : model::input::kInLineR + 1);
    engine::EngineConfig config;
    config.sampleRate = base::kEngineRate;
    config.fxInstances = fxInstances;
    if (std::abs(rate - base::kEngineRate) > 0.5)
        APP_LOG_WARN("engine", "the device runs at %.0f Hz, the engine at %.0f Hz: pitch and tempo are off until the "
                               "device rate converter exists",
                     rate, base::kEngineRate);
    config.topology.outputs = 0;
    for (int k = 0; k < pairs_; ++k)
        config.topology.outputs |= engine::bit(kPairs[k]);
    availableOutputs_ = config.topology.outputs;
    config.topology.inputs = static_cast<std::uint8_t>((1u << inputs_) - 1);
    config.topology.analogLoop = unit && pairs_ == static_cast<int>(std::size(kPairs)) &&
                                 inputs_ == model::input::kInReturnR + 1;
    config.topology.invertAnalogReturn = config.topology.analogLoop;
    // The unit's measured loop round-trip lag (Prophet-6 --dsi-probe v2: 804 frames, 18.23 ms): the clickless crossfade.
    config.topology.analogLoopLatencyFrames = config.topology.analogLoop ? 804 : 0;
    engine_ = std::make_unique<engine::Engine>();
    engine_->prepare(config);
    bridge_ = std::make_unique<engine::bridge::EngineBridge>(*engine_);
    sync_ = std::make_unique<domain::EngineSync>(*bridge_, engine_->fx());
    triggers_ = std::make_unique<domain::PadTriggers>(*bridge_);
}

int EngineHost::residentFxInstances() const noexcept
{
    int total = 0;
    for (int s = 0; s < engine::fxbank::kFxSlots; ++s)
        total += engine_->fx().slot(s).instanceCount();
    return total;
}

void EngineHost::poll()
{
    bridge_->collect();
    if (! engine_)
        return;
    auto& xy = engine_->xyFx();
    const std::uint64_t block = engine_->blockIndex();
    if (xy.needsHistoryRing())
    {
        auto ring = xy.makeHistoryRing();
        xy.installHistoryRing(ring.release(), block);
    }
    if (xy.needsEchoTank())
    {
        auto tank = xy.makeEchoTank();
        xy.installEchoTank(tank.release(), block);
    }
    (void) xy.collectRetired(block);
    xy.routeOutput(availableOutputs_, 0);
}

base::Result<void> EngineHost::attachPanel(hal::Panel& panel)
{
    auto r = panel.start(triggers_.get());
    padsDirect_ = r.ok();
    return r;
}

bool EngineHost::startDspHelper(const base::threads::ThreadMap& map)
{
    if (dspHelperActive())
        return true;
    forkJoin_ = std::make_unique<engine::parallel::ForkJoin>();
    auto t = base::threads::spawn(
        map, base::threads::Role::Dsp, [fj = forkJoin_.get()] { fj->workerLoop(); }, "dsp");
    if (! t)
    {
        APP_LOG_WARN("engine", "dsp helper thread failed: %s (%s)", t.error().message.c_str(),
                     t.error().detail.c_str());
        forkJoin_.reset();
        return false;
    }
    dspThread_ = std::move(t.value());
    engine_->setForkJoin(forkJoin_.get());
    return true;
}

void EngineHost::stopDspHelper() noexcept
{
    if (engine_)
        engine_->setForkJoin(nullptr);
    if (forkJoin_)
        forkJoin_->stop();
    if (dspThread_.joinable())
        dspThread_.join();
    forkJoin_.reset();
}

EngineHost::~EngineHost()
{
    // The device is stopped before the host goes (Bootstrap): the bridge frees what it holds, then the engine.
    stopDspHelper();
    sync_.reset();
    triggers_.reset(); // the panel was stopped first (Bootstrap)
    bridge_.reset();
    engine_.reset();
}

void EngineHost::prepare(const hal::AudioFormat& format)
{
    (void) format;
}

void EngineHost::process(const hal::AudioIO& io) noexcept
{
    // The secondaries (plan §8.2): drift control and their converted inputs before the engine, their outputs after.
    auto* secondaries = bridges_.load(std::memory_order_acquire);
    if (secondaries != nullptr)
        secondaries->beginPeriod(io.frames, io.periodIndex, io.wakeNs);
    out_.fill(nullptr);
    in_.fill(nullptr);
    const int devOut = static_cast<int>(io.outputs.size());
    for (int k = 0; k < pairs_; ++k)
        for (int side = 0; side < 2; ++side)
        {
            const int dev = 2 * k + side;
            if (dev < devOut)
                out_[static_cast<std::size_t>(2 * static_cast<int>(kPairs[k]) + side)] = io.outputs[static_cast<std::size_t>(dev)];
        }
    // A mono device: MAIN L only; the right side goes nowhere.
    for (int c = 0; c < std::min(inputs_, static_cast<int>(io.inputs.size())); ++c)
        in_[static_cast<std::size_t>(c)] = io.inputs[static_cast<std::size_t>(c)];
    // The desktop's analog filter loop: FILTER SEND on its device pair (replacing a fixed pair there), the return from
    // its input pair (engine inputs kInReturnL/R). Both or neither: the engine runs the loop only with both.
    const int sendPair = sendPair_.load(std::memory_order_relaxed);
    const int returnPair = returnPair_.load(std::memory_order_relaxed);
    const int devIn = static_cast<int>(io.inputs.size());
    int loopFirst = -1;
    if (sendPair > 0 && returnPair > 0 && 2 * sendPair <= devOut && 2 * returnPair <= devIn)
    {
        loopFirst = 2 * (sendPair - 1);
        for (int k = 0; k < pairs_; ++k)
            if (2 * k == loopFirst)
                out_[static_cast<std::size_t>(2 * static_cast<int>(kPairs[k]))] =
                    out_[static_cast<std::size_t>(2 * static_cast<int>(kPairs[k]) + 1)] = nullptr;
        constexpr int fs = 2 * static_cast<int>(engine::OutPort::FilterSend);
        out_[fs] = io.outputs[static_cast<std::size_t>(loopFirst)];
        out_[fs + 1] = io.outputs[static_cast<std::size_t>(loopFirst + 1)];
        in_[model::input::kInReturnL] = io.inputs[static_cast<std::size_t>(2 * (returnPair - 1))];
        in_[model::input::kInReturnR] = io.inputs[static_cast<std::size_t>(2 * (returnPair - 1) + 1)];
    }
    if (secondaries != nullptr)
        secondaries->collectInputs(in_.data(), engine::Engine::kInputs);
    engine::AudioIO e;
    e.in = in_.data();
    e.numIn = engine::Engine::kInputs;
    e.out = out_.data();
    e.numOut = engine::Engine::kOutputs;
    e.frames = io.frames;
    e.timeNs = io.wakeNs; // the MIDI time anchor (plan §9.1) and the device's output latency (0: two periods)
    e.outputLatencyFrames = outputLatency_.load(std::memory_order_relaxed);
    engine_->process(e);
    if (secondaries != nullptr)
        secondaries->endPeriod(out_.data(), engine::Engine::kOutputs, io.frames);
    // Device channels beyond the mapped pairs are silent (the desktop's send pair is the engine's).
    for (int c = 2 * pairs_; c < devOut; ++c)
        if (c != loopFirst && c != loopFirst + 1)
        {
            float* out = io.outputs[static_cast<std::size_t>(c)];
            std::fill(out, out + io.frames, 0.0f);
        }
}
} // namespace app
