// MIDI clock out (plan §9.3; ported from v1 PR #13 engine/midi/ClockOut; spec SYN-020/021, NFR-004). Audio thread,
// once per block after the transport (step 8). Sub-sample accurate: a tick is due at every PPQ n/24 of the block's
// [ppqStart, ppqEnd), stamped with the exact (fractional) engine frame of that PPQ — the nearest frame + the rest in
// 1/65536 frame — so the stamps carry no jitter at all; the writer's deadline wait is the only jitter source.
//
//   transport start   Start (FA) when it starts at PPQ 0, else Song Position (F2, when enabled) + Continue (FB), on
//                     the transport's start frame; the message precedes the first tick of that frame
//   transport stop    Stop (FC) at the block start; a restart (stopped and started again between two blocks, MIDI
//                     Start while playing) sends Stop, then the start's message
//   locate (stopped)  Song Position (F2) in sixteenths, when enabled
//   stopped           the clock keeps running at the tempo when `whileStopped` (SYN-021), free-running phase
//
// Half-open block ownership: tick n belongs to the block with ⌈24·p0⌉ ≤ n < ⌈24·p1⌉ (consecutive blocks share their
// boundary bit for bit, engine/transport), so every tick goes out exactly once — none doubled, none lost at a block
// boundary. The unit regenerates the clock when it follows one (hub role, A p.71): the transport's PPQ is the source.
#pragma once

#include "engine/BlockContext.h"
#include "engine/midi_rt/OutScheduler.h"

#include <cstdint>

namespace engine::midi_rt
{
struct ClockOutEdges
{
    bool located = false;   // the position jumped while stopped
    int startFrame = 0;     // the start edge's frame (ctx.startedThisBlock)
    double startPpq = 0.0;  // the position there
    bool restarted = false; // stopped and started again inside one block
};

struct ClockOutSettings
{
    bool clock = false, startStop = false, songPosition = false; // A.1 MIDI OUT enables
    bool whileStopped = false;                                   // SYN-021 (ours: off by default)
};

class ClockOut
{
public:
    void prepare(double sampleRate) noexcept
    {
        sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
        freePhase_ = 0.0;
        ticks_ = 0;
    }
    // `ports` = output ports to send to (bit p); `blockStart` = the block's engine frame; `ppqPerFrame` = the
    // transport's effective rate; `spp16` = the song position (sixteenths) for SPP out (where the transport starts on
    // a start edge, else the block start).
    void process(const BlockContext& ctx, const ClockOutSettings& s, std::uint32_t ports, std::int64_t blockStart,
                 double ppqPerFrame, const ClockOutEdges& edges, std::int64_t spp16, OutScheduler& out) noexcept;
    std::uint64_t ticksSent() const noexcept { return ticks_; }

private:
    void sendAll(std::uint32_t ports, std::uint8_t b0, std::uint8_t b1, std::uint8_t b2, int size, std::int64_t t,
                 OutScheduler& out, std::int16_t frac = 0) noexcept
    {
        for (std::uint32_t m = ports, p = 0; m != 0; ++p, m >>= 1)
            if (m & 1u)
                out.message(static_cast<int>(p), b0, b1, b2, size, t, frac);
    }
    void tick(std::uint32_t ports, std::int64_t blockStart, double f, OutScheduler& out) noexcept;
    double sampleRate_ = base::kEngineRate;
    double freePhase_ = 0.0; // ticks, while stopped (SYN-021)
    std::uint64_t ticks_ = 0;
};
} // namespace engine::midi_rt
