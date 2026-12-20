// EngineBridge chaos (PR-T3): the SPSC message queue (4096), the MPSC live-note queue (256) and the retire queue
// (1024) under real multi-thread contention. One message-thread producer bursts parameters, controls and raw object
// installs (collecting while it goes), two note producers push live notes concurrently, and an audio thread drains
// through Engine::processBlock(). Every installed object is counted exactly once: live == 0 and created == destroyed
// after the final drain, the grace blocks and the bridge's teardown.
#include "base/Limits.h"
#include "base/Types.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/seq/ChainPlan.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>

namespace
{
std::unique_ptr<engine::Engine> makeEngine()
{
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig{});
    return e;
}

// A real ChainPlan (the engine plays it) with its lifetime accounting on the side. The destroy callback receives the
// ChainPlan subobject; the complete object is a CountingPlan (the downcast is exact).
struct CountingPlan final : engine::seq::ChainPlan
{
    explicit CountingPlan(std::uint64_t idIn) : id(idIn) {}
    std::uint64_t id = 0;
    mutable std::atomic<bool> alive{true};
};

std::atomic<std::uint64_t> gCreated{0};
std::atomic<std::uint64_t> gDestroyed{0};
std::atomic<std::uint64_t> gLive{0};
std::atomic<std::uint64_t> gDoubleDestroy{0};

void destroyCountingPlan(const void* p) noexcept
{
    const auto* plan = static_cast<const engine::seq::ChainPlan*>(p);
    const auto* counted = static_cast<const CountingPlan*>(plan);
    if (! counted->alive.exchange(false, std::memory_order_acq_rel))
    {
        gDoubleDestroy.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    gDestroyed.fetch_add(1, std::memory_order_relaxed);
    gLive.fetch_sub(1, std::memory_order_relaxed);
    delete counted;
}
} // namespace

TEST_CASE("chaos.bridge: SPSC/MPSC/RetireQueue stay exact under multi-thread contention", "[chaos][bridge]")
{
    gCreated.store(0, std::memory_order_relaxed);
    gDestroyed.store(0, std::memory_order_relaxed);
    gLive.store(0, std::memory_order_relaxed);
    gDoubleDestroy.store(0, std::memory_order_relaxed);

    auto eng = makeEngine();
    constexpr std::uint64_t kMsgBurst = 6000; // > kMsgCapacity, so the SPSC queue really fills
    constexpr int kNoteProducers = 2;
    constexpr int kNotesPerProducer = 4000; // > kNoteCapacity, so the MPSC queue really fills

    std::atomic<bool> stopAudio{false};
    std::atomic<bool> producerDone{false};
    std::atomic<bool> drained{false};
    bool didDrain = false;
    bool monotonic = true;

    {
        engine::bridge::EngineBridge bridge(*eng);
        std::thread audio(
            [&eng, &bridge, &stopAudio, &producerDone, &drained]
            {
                int emptyBlocks = 0;
                while (! stopAudio.load(std::memory_order_acquire))
                {
                    eng->processBlock();
                    // Safe here only: the audio thread owns the SPSC consumer side and hasPending_.
                    // Only after the producer finished can an empty queue mean "drained" (it empties mid-burst).
                    if (producerDone.load(std::memory_order_acquire) && bridge.queuedApprox() == 0)
                    {
                        if (++emptyBlocks >= 4)
                            drained.store(true, std::memory_order_release);
                    }
                    else
                    {
                        emptyBlocks = 0;
                    }
                }
            });

        std::array<std::thread, kNoteProducers> noteThreads;
        for (int p = 0; p < kNoteProducers; ++p)
            noteThreads[static_cast<std::size_t>(p)] = std::thread(
                [&bridge, p]
                {
                    for (int i = 0; i < kNotesPerProducer; ++i)
                    {
                        engine::notes::LiveNote n;
                        n.pad = static_cast<std::int8_t>(p);
                        n.track = static_cast<std::uint8_t>((i + p) % engine::kTracks);
                        n.velocity = static_cast<std::uint8_t>(1 + (i % 126));
                        n.key = static_cast<std::uint8_t>(36 + (i % 60));
                        bridge.postNote(n);
                        if ((i & 63) == 0)
                            std::this_thread::yield();
                    }
                });

        std::uint64_t lastApplied = 0, lastCmd = 0, lastInstall = 0, lastNote = 0, lastDropped = 0;
        for (std::uint64_t i = 0; i < kMsgBurst; ++i)
        {
            if ((i % 3) == 0)
            {
                auto* plan = new CountingPlan(i);
                gCreated.fetch_add(1, std::memory_order_relaxed);
                gLive.fetch_add(1, std::memory_order_relaxed);
                bridge.installRaw(engine::bridge::InstallKind::Chain, 0, 0,
                                  static_cast<const engine::seq::ChainPlan*>(plan), &destroyCountingPlan);
            }
            else if ((i % 3) == 1)
            {
                bridge.setParam(params::ParamId::TrackVolume,
                                base::Scope::ofTrack(base::SceneIndex{static_cast<int>(i % base::kScenes)},
                                                     base::TrackIndex{static_cast<int>(i % base::kTracks)}),
                                static_cast<float>(i % 100));
            }
            else
            {
                bridge.control(engine::bridge::ControlId::MetronomeVolume, static_cast<float>(i % 127));
            }
            if ((i % 64) == 0)
                bridge.collect();

            const auto applied = bridge.applied();
            const auto cmd = bridge.cmdDropped();
            const auto install = bridge.installDropped();
            const auto note = bridge.noteDropped();
            const auto dropped = bridge.dropped();
            if (applied < lastApplied || cmd < lastCmd || install < lastInstall || note < lastNote ||
                dropped < lastDropped)
                monotonic = false;
            lastApplied = applied;
            lastCmd = cmd;
            lastInstall = install;
            lastNote = note;
            lastDropped = dropped;
        }

        producerDone.store(true, std::memory_order_release);
        for (auto& t : noteThreads)
            t.join();
        constexpr std::uint64_t kDrainSpinLimit = 4'000'000;
        for (std::uint64_t spin = 0; ! drained.load(std::memory_order_acquire) && spin < kDrainSpinLimit; ++spin)
        {
            bridge.collect(); // the retire queue must keep moving or the message queue stays stalled
            std::this_thread::yield();
        }
        didDrain = drained.load(std::memory_order_acquire);
        stopAudio.store(true, std::memory_order_release);
        audio.join();

        CHECK(didDrain);
        CHECK(monotonic);
        CHECK(bridge.queuedApprox() == 0); // safe: the audio thread is joined

        const auto applied = bridge.applied();
        const auto cmdDropped = bridge.cmdDropped();
        const auto installDropped = bridge.installDropped();
        const auto noteDropped = bridge.noteDropped();
        const auto dropped = bridge.dropped();
        const auto deferred = bridge.deferred();
        constexpr std::uint64_t kMsgAttempts = kMsgBurst;
        constexpr std::uint64_t kNoteAttempts = static_cast<std::uint64_t>(kNoteProducers) * kNotesPerProducer;

        // Every drop is counted once, in its queue and in the total; nothing underflows.
        CHECK(dropped == cmdDropped + installDropped + noteDropped);
        CHECK(cmdDropped <= kMsgAttempts);
        CHECK(installDropped <= kMsgAttempts);
        CHECK(noteDropped <= kNoteAttempts);
        // Each accepted message is applied once; deferred retries are the only extra apply() calls.
        CHECK(applied >= kMsgAttempts - cmdDropped - installDropped);
        CHECK(applied <= kMsgAttempts + deferred);
        CHECK(gCreated.load(std::memory_order_relaxed) > 0);
    } // ~EngineBridge: frees what is held, queued and retired

    CHECK(gCreated.load(std::memory_order_relaxed) == gDestroyed.load(std::memory_order_relaxed));
    CHECK(gLive.load(std::memory_order_relaxed) == 0);
    CHECK(gDoubleDestroy.load(std::memory_order_relaxed) == 0);
}
