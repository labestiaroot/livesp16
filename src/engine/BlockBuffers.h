// The per-block working set the engine's steps read and write (plan §5.1): fixed size, allocated once with the engine,
// never resized. "active" bits let empty stages cost almost nothing: a track whose bit is clear is skipped by the
// strips and bus sums (its buffer content is then unspecified, never read).
#pragma once

#include "engine/Block.h"
#include "engine/Topology.h"
#include "model/InputCodes.h"

#include <array>
#include <cstdint>

namespace engine
{
// Per-worker L1-resident scratch buffers for Stage A track rendering + send tap accumulation (<= 1 KB).
struct alignas(16) StageAScratch
{
    StereoBlock trackBuf{};
    StereoBlock sendBuf{};
};
static_assert(sizeof(StageAScratch) <= 1024, "StageAScratch must stay within 1 KB L1 footprint");

struct BlockBuffers
{
    std::array<StereoBlock, kTracks> track{}; // step 9: one block per track (post-fader after the mixer)
    std::uint32_t activeTracks = 0;           // bit t = track t produced audio this block
    std::array<StereoBlock, base::kRackBuses> rackBus{};
    std::array<std::uint16_t, base::kScenes> rackStripOut{};
    std::uint16_t rackStripOutRacks = 0;
    std::uint16_t activeScenesMask = 0;
    std::array<std::uint16_t, base::kScenes> activeTracksMask{};
    std::uint16_t activeRacksMask = 0;
    std::array<std::uint8_t, base::kTracks> activeTrackPattern{};
    StereoBlock mainBus{}, sendBus{}, sendBusB{}, aux{}, phonesAux{}, masterAux{}, master{};
    bool sendActive = false, sendBActive = false, auxActive = false, phonesAuxActive = false, masterAuxActive = false;
    // Step 1: this block's engine input channels (model/InputCodes.h order, one block late; null = absent). The input
    // stage (engine/taps/InputStage) replaces a channel the soft limiter shapes with its post-limiter copy.
    std::array<const float*, model::input::kMaxInputs> inputs{};
    // The monitored input (the sampler's SOURCE, LINE IN while it resamples): the input monitor, the input meter and
    // the BPM detection; null = no input. Set by the input stage.
    const float* inputL = nullptr;
    const float* inputR = nullptr;
    // Step 13: the block each logical output port plays this block (port[2p] = L, port[2p + 1] = R of OutPort p);
    // null = silent (the block adapter writes zeros).
    std::array<const float*, 2 * kPorts> port{};
    // Steps 3 and 5: where the pattern is (written by the transport stage and the scene/pattern switcher).
    struct Timing
    {
        std::uint8_t scene = 0, pattern = 0; // current scene / pattern this block
        double patternStartPpq = 0.0;        // PPQ at which the current pattern's step 1 started
        struct Boundary
        {
            bool has = false;       // a queued switch lands inside this block
            std::uint8_t frame = 0; // 0 … kBlockFrames − 1
            double ppq = 0.0;
        } boundary;
        bool preCount = false;     // recording pre-count running (the transport plays no pattern)
        bool sceneChanged = false; // the scene changed at the start or at the boundary of this block
        std::array<std::uint8_t, base::kTracks> activeTrackPattern{};
    } timing;
    // Cold 128 KiB direct-out track storage (zero-alloc RT; BOMB #2): placed last so hot per-block fields stay L1/L2
    // contiguous at the start of BlockBuffers.
    std::array<std::array<StereoBlock, base::kTracks>, base::kScenes> rackTrack{};
};
} // namespace engine
