// The engine's message-thread API (plan §4.4, §5.1 step 1, §7.2): typed messages, live notes and object swaps into
// the engine; retired objects back out to be freed off the audio thread.
//
//   message thread (one producer)  post(EngineMsg) · setParam · transport · install(kind, scene, index, unique_ptr)
//                                  · installSample(scene, track, buffer) · collect()
//   any thread                     postNote(LiveNote)       (pads, MIDI readers: the MPSC trigger queue)
//   audio thread                   drain(engine)            (step 1, through the engine's drain hook)
//
// Order: messages are applied in post order. A message the engine cannot take this block (the retire queue is full,
// the router's live share is full) stays first in line for the next block, so later messages never overtake it.
// Per block at most kMaxPerBlock messages are applied (the rest wait: a project open of 16 scene images and 256
// patterns spreads over a few blocks instead of one long block).
//
// Ownership: an installed object belongs to the engine until it is replaced; the replaced one goes to the retire
// queue with its destroy function and is freed by collect() ≥ 2 blocks after the swap. Samples are refcounted: the
// poster retains the buffer, the engine adopts that reference and releases the one it replaces (the pool frees at
// refs 0). The destructor (engine stopped) frees everything still held, queued or retired.
#pragma once

#include "base/rt/MpscQueue.h"
#include "base/rt/RetireQueue.h"
#include "base/rt/SpscQueue.h"
#include "engine/bridge/EngineMsg.h"
#include "engine/fx/FxSlotState.h"
#include "engine/mix/Mixer.h"
#include "engine/notes/NoteRouter.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string_view>

namespace dsp
{
struct SampleBuffer;
}

namespace engine
{
class Engine;
struct PatternFxMapFeed;
} // namespace engine

namespace engine::bridge
{
class EngineBridge
{
public:
    static constexpr std::size_t kMsgCapacity = 4096;
    static constexpr std::size_t kNoteCapacity = 256;
    static constexpr std::size_t kRetireCapacity = 1024;
    static constexpr int kMaxPerBlock = 512;

    // Message thread, engine not running: wires the engine's drain hook to this bridge.
    explicit EngineBridge(Engine& engine) noexcept;
    ~EngineBridge(); // engine stopped: frees what is held, queued and retired; unhooks the drain
    EngineBridge(const EngineBridge&) = delete;
    EngineBridge& operator=(const EngineBridge&) = delete;

    // ---- message thread (single producer) ----
    bool post(const EngineMsg& m) noexcept;
    bool setParam(params::ParamId id, base::Scope scope, float value) noexcept
    {
        return post(ParamMsg{id, scope, value});
    }
    bool transport(TransportCmd::Kind k, double value = 0.0) noexcept { return post(TransportCmd{k, value}); }
    bool control(ControlId id, float value, bool flag = false, int a = 0, int b = 0) noexcept
    {
        return post(ControlMsg{id, static_cast<std::uint8_t>(a), static_cast<std::uint8_t>(b), flag, value});
    }
    bool requestPatternForScope(model::PatternScope scope, int scene, int track, int pattern) noexcept;
    bool cancelPatternForScope(model::PatternScope scope, int scene, int track) noexcept;
    bool setRackBus(int scene, int rack, const mix::RackBusParams& params) noexcept;
    bool setTrackRackBus(int scene, int track, int rackBus) noexcept;
    bool setFxSidechain(int scene, int slot, model::SidechainSource source) noexcept;
    void setArmedMutes(std::uint16_t rackMask, const std::array<std::uint16_t, base::kRacks>& trackMask) noexcept;
    void setFocusedTrack(int track) noexcept;
    // Hands `object` to the engine (scene / index as InstallKind says). False = the queue is full (the object is
    // freed here: it never reached the audio thread).
    template <class T> bool install(InstallKind kind, int scene, int index, std::unique_ptr<T> object) noexcept
    {
        auto destroy = [](const void* p) noexcept
        {
            delete static_cast<const T*>(p); // rt-ok: message thread (collect)
        };
        return installRaw(kind, scene, index, object.release(), destroy);
    }
    // Refcounted objects (a CaptureHub: destroy = its release).
    bool installRaw(InstallKind kind, int scene, int index, const void* object,
                    void (*destroy)(const void*) noexcept) noexcept;
    // A sample for (scene, track): retained here, adopted by the engine (null = clear the slot).
    bool installSample(int scene, int track, const dsp::SampleBuffer* buffer) noexcept;
    // The BROWSE preview (LIB-011): plays `buffer` once from its start (retained here; null = fade out and stop).
    bool installPreview(const dsp::SampleBuffer* buffer) noexcept;
    // Frees what the engine retired ≥ 2 blocks ago (and services the FX instances, D7). Returns the number freed.
    std::size_t collect();
    // Message thread: selects the StretcherBank backend ("wsola", "pvoc", "none") via lock-free ObjectSwap (zero RT
    // alloc).
    bool selectStretchBackend(std::string_view backend);
    // D7: an instance of `type` for FX `slot` unless the slot holds one or one is on its way. False = not sent.
    bool prefetchFx(int slot, int type);
    bool prefetchFxForRack(int rack, int slot, int type);
    bool prefetchFxPhysical(int physSlot, int type);
    // D7: prefetchFx for every slot of a scene's FX (before its install or a switch to it). Returns the number sent.
    int prefetchFxScene(const fxbank::FxSlotState& scene);
    // D7: posts the instances the slots wait for across all 462 physical slots. Returns the number posted.
    int serviceFx();

    // ---- any thread ----
    bool postNote(const notes::LiveNote& n) noexcept;

    // ---- audio thread (step 1) ----
    void drain(Engine& engine) noexcept;

    // ---- stats (any thread, relaxed) ----
    std::uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); } // total full drops
    std::uint64_t cmdDropped() const noexcept { return cmdDropped_.load(std::memory_order_relaxed); } // post() full
    std::uint64_t installDropped() const noexcept
    {
        return installDropped_.load(std::memory_order_relaxed);
    } // install full
    std::uint64_t noteDropped() const noexcept
    {
        return noteDropped_.load(std::memory_order_relaxed);
    } // postNote() full
    std::uint64_t applied() const noexcept { return applied_.load(std::memory_order_relaxed); }   // messages
    std::uint64_t deferred() const noexcept { return deferred_.load(std::memory_order_relaxed); } // kept for later
    std::uint64_t ignored() const noexcept { return ignored_.load(std::memory_order_relaxed); }   // no engine effect
    std::size_t queuedApprox() const noexcept { return msgs_.sizeApprox() + (hasPending_ ? 1u : 0u); }
    std::uint64_t engineBlock() const noexcept { return block_.load(std::memory_order_acquire); }
    std::uint64_t switchSeq() const noexcept { return switchSeq_.load(std::memory_order_acquire); }
    PatternFxMapFeed patternFxMapFeed() const noexcept;
    int activePatternFor(int scene, int track) const noexcept;
    int queuedPatternFor(int scene, int track) const noexcept;
    int physicalFxSlot(int scene, int logicalSlot) const noexcept;

private:
    struct Held
    {
        const void* object = nullptr;
        void (*destroy)(const void*) noexcept = nullptr;
    };

    // Audio thread: true = handled (or dropped as invalid); false = retry next block.
    void drainReleasedFx(Engine& e) noexcept;
    bool apply(Engine& e, const EngineMsg& m) noexcept;
    bool applyInstall(Engine& e, const InstallMsg& m) noexcept;
    void applyControl(Engine& e, const ControlMsg& m) noexcept;
    void applySwitch(Engine& e, const SwitchMsg& m) noexcept;
    void applyRack(Engine& e, const RackMsg& m) noexcept;
    void applyFx(Engine& e, const FxMsg& m) noexcept;
    bool swapHeld(Held& slot, const InstallMsg& m) noexcept; // retires the old object; false = retire queue full
    static void freeMsg(const EngineMsg& m) noexcept;        // an install that never reached the engine

    struct SeqMsg
    {
        EngineMsg msg{};
        std::uint64_t seq = 0;
    };
    struct SeqNote
    {
        notes::LiveNote note{};
        std::uint64_t seq = 0;
    };

    Engine& engine_;
    base::rt::SpscQueue<SeqMsg, kMsgCapacity> msgs_;
    base::rt::MpscQueue<SeqNote, kNoteCapacity> notes_;
    base::rt::RetireQueue<kRetireCapacity> retired_;
    std::atomic<std::uint64_t> postSeq_{0};

    // Audio-thread side.
    SeqMsg pending_{};
    bool hasPending_ = false;
    SeqNote pendingNote_{};
    bool hasPendingNote_ = false;
    std::array<std::array<Held, base::kPatterns>, base::kScenes> patterns_{};
    std::array<std::array<Held, base::kPatterns>, base::kScenes> motion_{};
    std::array<std::array<Held, base::kTracks>, base::kScenes> slices_{};
    std::array<std::array<Held, base::kTracks>, base::kScenes> instruments_{};
    std::array<std::array<Held, fxbank::kFxSlots>, base::kScenes> fxPlugins_{};
    Held hub_{}, chain_{}, arrangement_{};

    // Message-thread side (D7): the last instance posted per slot, so a waiting slot is not sent one every collect().
    struct FxSent
    {
        int type = -1;
        std::uint64_t block = 0;
        std::uint64_t seq = 0;
    };
    static constexpr std::uint64_t kFxResendBlocks = 2048; // ≈ 3 s: a lost instance (queue full) is sent again
    std::array<FxSent, fxbank::kSparseFxSlots> fxSent_{};
    std::array<std::uint64_t, fxbank::kSparseFxSlots> fxSentCount_{};
    std::array<std::atomic<std::uint64_t>, fxbank::kSparseFxSlots> fxHandled_{};
    std::array<std::int8_t, base::kRacks * fxbank::kInsertSlots> unallocTrackSent_{};
    bool sendFxPhysical(int physSlot, int type);
    void refreshFxSent(int physSlot, std::uint64_t presentMask, int missing) noexcept;

    // Lock-free seqlock staging for MuteLatchMsg (keeps sizeof(EngineMsg) <= 32, wait-free on audio thread,
    // 100% atomic / TSan-clean).
    std::atomic<std::uint64_t> armedMutesSeq_{0};
    std::atomic<std::uint16_t> armedRackMask_{0};
    std::array<std::atomic<std::uint16_t>, base::kRacks> armedTrackMask_{};
    std::uint64_t drainedArmedMutesSeq_ = 0;

    std::atomic<std::uint64_t> block_{0}, switchSeq_{0};
    std::atomic<std::uint64_t> dropped_{0}, cmdDropped_{0}, installDropped_{0}, noteDropped_{0};
    std::atomic<std::uint64_t> applied_{0}, deferred_{0}, ignored_{0};
};
} // namespace engine::bridge
