// The pads' fast path to the engine (plan §7.3, §13; v1 UI-118): the panel's reader thread hands each pad hit and
// release straight to the engine's MPSC note queue, so sound never waits for the UI loop (one engine block instead of
// up to a UI frame). The velocity goes through the PAD CURVE here (the settings arrive atomically from the message
// thread); the engine's NoteRouter routes the pad by the pad state the surface posts (mode, selected track, SHIFT).
// While the fast path is on, domain::Performer posts no pad notes of its own (setDirectPads), and the surface makes
// the engine's pads silent where a pad must not sound (PATTERN + pad, a screen that takes the pads).
//
// padHit / padRelease: [reader thread, real-time safe]; setFeel: [message].
#pragma once

#include "domain/VelocityCurve.h"
#include "hal/Input.h"

#include <atomic>
#include <cstdint>

namespace engine::bridge
{
class EngineBridge;
}

namespace domain
{
class PadTriggers final : public hal::TriggerSink
{
public:
    explicit PadTriggers(engine::bridge::EngineBridge& bridge) noexcept : bridge_(bridge) {}

    void setFeel(const PadFeel& feel) noexcept;
    PadFeel feel() const noexcept;

    void padHit(base::PadIndex pad, int velocity, std::int64_t timeNs) noexcept override;
    void padRelease(base::PadIndex pad, std::int64_t timeNs) noexcept override;

    std::uint64_t hits() const noexcept { return hits_.load(std::memory_order_relaxed); }
    std::uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }

private:
    engine::bridge::EngineBridge& bridge_;
    std::atomic<std::uint32_t> feel_ {static_cast<std::uint32_t>(VelocityCurve::Linear) | 100u << 8 | 1u << 16};
    std::atomic<std::uint64_t> hits_ {0}, dropped_ {0};
};
} // namespace domain
