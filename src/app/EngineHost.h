// The engine in the application (plan §5.1, §7): the Engine, its bridge and the model → engine forwarder, and the
// device callback that runs it. The device's physical channels map to the engine's logical ports in pairs —
// outputs 1–2 MAIN, 3–4 OUT 3/4, 5–6 OUT 5/6, 7–8 OUT 7/8 as far as the device has them; inputs 1–2 the engine's
// first inputs (LINE IN L/R, model/InputCodes.h order). The unit's codec group adds 9–10 PHONES, 11–12 FILTER SEND
// and inputs 3–4 the filter's return (ChannelMap::UnitCodecs).
//
// Threads: construct, prepare, collect and the bridge's message-thread calls on the message (UI) thread; process()
// on the device's audio thread; postNote from any thread.
#pragma once

#include "base/os/Thread.h"
#include "domain/EngineSync.h"
#include "domain/PadTriggers.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "fx/FxProcessor.h"
#include "hal/Audio.h"
#include "hal/Input.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <memory>

namespace audio::bridge
{
class BridgeSet;
}
namespace base::threads
{
class ThreadMap;
}

namespace app
{
class EngineHost final : public hal::AudioCallback
{
public:
    // How the device's channels map to the engine's ports: the desktop's fixed pairs (MAIN, OUT 3/4 … 7/8; LINE IN
    // L/R), or the unit's codec group, which goes on with PHONES and FILTER SEND (outputs 9–12) and the filter's
    // return (inputs 3/4).
    enum class ChannelMap
    {
        Desktop,
        UnitCodecs,
    };
    // The engine is prepared for `outputChannels` / `inputChannels` device channels (the topology).
    EngineHost(int outputChannels, int inputChannels, double rate, ChannelMap map = ChannelMap::Desktop,
               ::fx::Instances fxInstances = ::fx::Instances::OnDemand);
    ~EngineHost() override;

    engine::Engine& engine() noexcept { return *engine_; }
    engine::bridge::EngineBridge& bridge() noexcept { return *bridge_; }
    domain::EngineSync& sync() noexcept { return *sync_; }
    ::fx::Instances fxInstancesMode() const noexcept { return engine_->fx().slot(0).instances(); }
    int residentFxInstances() const noexcept;
    // The pads' fast path (domain/PadTriggers): the panel's reader thread posts the pad notes itself. attachPanel
    // starts the panel with it; padsDirect() tells the surface the pads no longer need the UI loop to sound. [message]
    domain::PadTriggers& triggers() noexcept { return *triggers_; }
    base::Result<void> attachPanel(hal::Panel& panel);
    bool padsDirect() const noexcept { return padsDirect_; }
    bool startDspHelper(const base::threads::ThreadMap& map);
    void stopDspHelper() noexcept;
    bool dspHelperActive() const noexcept { return forkJoin_ != nullptr && dspThread_.joinable(); }
    int outputPairs() const noexcept { return pairs_; } // device channel pairs with an engine port
    int inputChannels() const noexcept { return inputs_; }
    engine::UiFeed feed() const noexcept { return engine_->uiFeed(); }
    engine::PatternFxMapFeed patternFxMapFeed() const noexcept { return engine_->patternFxMapFeed(); }
    // Message thread, once per UI frame: frees what the engine retired, services the FX instances and XyFx supervisor.
    void poll();
    void collect() { poll(); }
    // The secondary devices' bridges around the engine (app/ExtAudioHost; null = none). The set must outlive the
    // device callback (take it out only with the device stopped, or keep it alive two periods longer).
    void setBridges(audio::bridge::BridgeSet* set) noexcept { bridges_.store(set, std::memory_order_release); }
    // The desktop's analog filter loop (UTILITY AFS SEND / AFS RETURN): the device's output pair that carries FILTER
    // SEND and the input pair read as the filter's return (1-based pairs, 0 = OFF). A send pair that is also one of the
    // fixed pairs carries the send instead. The unit's codec group has its own (ignored there). [any]
    // The device's output latency in frames (hal::AudioStats; 0 = unknown: the engine assumes two periods). [any]
    void setOutputLatency(int frames) noexcept { outputLatency_.store(std::max(frames, 0), std::memory_order_relaxed); }
    void setLoopPairs(int sendPair, int returnPair) noexcept
    {
        sendPair_.store(unit_ ? 0 : std::max(sendPair, 0), std::memory_order_relaxed);
        returnPair_.store(unit_ ? 0 : std::max(returnPair, 0), std::memory_order_relaxed);
    }

    // hal::AudioCallback
    void prepare(const hal::AudioFormat& format) override;
    void process(const hal::AudioIO& io) noexcept override;

private:
    std::unique_ptr<engine::Engine> engine_;
    std::unique_ptr<engine::bridge::EngineBridge> bridge_;
    std::unique_ptr<domain::EngineSync> sync_;
    std::unique_ptr<domain::PadTriggers> triggers_;
    std::unique_ptr<engine::parallel::ForkJoin> forkJoin_;
    base::os::Thread dspThread_;
    bool padsDirect_ = false;
    std::array<float*, engine::Engine::kOutputs> out_{};
    std::array<const float*, engine::Engine::kInputs> in_{};
    int pairs_ = 1, inputs_ = 0;
    std::uint16_t availableOutputs_ = 1;
    bool unit_ = false;
    std::atomic<int> sendPair_{0}, returnPair_{0};
    std::atomic<int> outputLatency_{0};
    std::atomic<audio::bridge::BridgeSet*> bridges_{nullptr};
};
} // namespace app
