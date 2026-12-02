// What every engine step knows about the block it renders (plan §5.2 step 3): the transport's PPQ span, the
// effective tempo and the play edges, and the transport commands the bridge drain hands to the transport.
#pragma once

#include "engine/Block.h"

#include <cstdint>

namespace engine
{
// A transport command (applied by the bridge drain at the next block start; engine/transport/Transport.h lists the
// meanings). value: Play = pre-count bars (0–2), Stop = 0 pause / 1 stop / 2 hard stop, SetTempo = BPM,
// Locate = PPQ.
struct TransportCmd
{
    enum Kind : std::uint8_t
    {
        Play,
        Stop,
        Pause,
        HardStop,
        Continue,
        SetTempo,
        Locate
    } kind;
    double value;
};

struct BlockContext
{
    double sampleRate = base::kEngineRate;
    int frames = kBlockFrames;               // always kBlockFrames
    double ppqStart = 0.0, ppqEnd = 0.0;     // [p0, p1) of this block; equal while stopped or paused
    double bpm = 120.0;                      // the effective tempo (nudge and sync applied)
    bool playing = false, startedThisBlock = false, stoppedThisBlock = false;
    bool hardStopThisBlock = false;          // the second STOP (Transport::hardStopThisBlock: tails are cut)
    std::uint64_t blockIndex = 0;            // blocks rendered before this one
};
} // namespace engine
