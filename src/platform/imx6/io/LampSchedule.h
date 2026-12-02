// When the panel link sends its TX lamp frame (ported from v1 PanelLamps' LampBus, without the mutex and without the
// local lamp echo: in v2 the surface's lamp rules always drive the lamps).
//
//   publish()       UI thread (Panel::commitLamps): the newest lamp frame, through a triple buffer
//   setHardMute()   any thread: every frame sent from now on carries HardMute (TX 0x66 bit 0), sent at once
//   enterStandby()  any thread: from now on one dark frame with HardMute and the standby flag (TX 0x67 bit 0) is sent
//                   on the same schedule and publish() is ignored; the power MCU then cuts the power. It is resent on
//                   the heartbeat until then, never only once: the driver drops a frame queued just before its timer
//                   stops (hardware notes, "Trap C")
//   take()          the sender (the panel reader thread): the frame due now, if any — on change at most every
//                   kMinGapNs (≤ 100 frames/s), else the 4 Hz heartbeat (kHeartbeatNs) — and when to ask again
#pragma once

#include "base/rt/TripleBuffer.h"
#include "platform/imx6/io/PanelCodec.h"

#include <atomic>
#include <cstdint>

namespace platform::imx6::io
{
class LampSchedule
{
public:
    static constexpr std::int64_t kHeartbeatNs = 250'000'000;
    static constexpr std::int64_t kMinGapNs = 10'000'000;

    LampSchedule();
    void publish(const TxFrame& frame) noexcept;            // one writer thread (UI)
    void setHardMute(bool on) noexcept;                     // any thread
    void enterStandby() noexcept;                           // any thread
    bool standby() const noexcept { return standby_.load(std::memory_order_acquire); }
    bool hardMuted() const noexcept { return hardMute_.load(std::memory_order_acquire); }
    // Sender thread only. True when an initial frame, pending change, fresh publish or flag update awaits take().
    bool hasPending() const noexcept;
    // Sender thread only. `waitNs` = how long until take() should be asked again.
    bool take(std::int64_t nowNs, TxFrame& out, std::int64_t& waitNs) noexcept;

private:
    base::rt::TripleBuffer<TxFrame> frames_;
    std::atomic<bool> hardMute_ {false}, standby_ {false};
    std::atomic<std::uint32_t> flags_ {0}; // bumped by setHardMute / enterStandby so the sender sends at once
    // sender state
    TxFrame current_;
    std::uint32_t flagsSeen_ = 0;
    bool changed_ = true;
    std::int64_t lastSentNs_ = 0;
    bool sentOnce_ = false;
};
} // namespace platform::imx6::io
