// The DIN bandwidth scheduler of one output port (plan §9.2): 31,250 baud = 3,125 bytes/s, 320 µs per byte. A
// message of n bytes is written n × 320 µs before its deadline (pre-roll), so its last byte — the moment a receiver
// acts on it — lands on the deadline when the line is idle; the budget tracks when the line is busy until, so the
// writer knows how late a message will be and how much it has queued in the driver. Ports without a byte rate
// (USB, the sequencer: bytesPerSecond 0) have no pre-roll and no backlog.
#pragma once

#include <cstdint>

namespace midi
{
class DinBudget
{
public:
    static constexpr int kDinBytesPerSecond = 3125;

    explicit DinBudget(int bytesPerSecond = 0) noexcept { setRate(bytesPerSecond); }
    void setRate(int bytesPerSecond) noexcept
    {
        byteNs_ = bytesPerSecond > 0 ? 1'000'000'000LL / bytesPerSecond : 0;
        busyUntil_ = 0;
    }
    bool limited() const noexcept { return byteNs_ > 0; }
    std::int64_t byteNs() const noexcept { return byteNs_; }
    std::int64_t prerollNs(int bytes) const noexcept { return byteNs_ * bytes; }
    // When to hand a message of `bytes` with `deadlineNs` to the driver.
    std::int64_t writeAt(std::int64_t deadlineNs, int bytes) const noexcept { return deadlineNs - prerollNs(bytes); }
    // The time its last byte leaves the line if it is written at `nowNs`.
    std::int64_t doneAt(std::int64_t nowNs, int bytes) const noexcept
    {
        return (busyUntil_ > nowNs ? busyUntil_ : nowNs) + prerollNs(bytes);
    }
    void wrote(std::int64_t nowNs, int bytes) noexcept
    {
        if (byteNs_ > 0)
            busyUntil_ = doneAt(nowNs, bytes);
    }
    std::int64_t backlogNs(std::int64_t nowNs) const noexcept { return busyUntil_ > nowNs ? busyUntil_ - nowNs : 0; }

private:
    std::int64_t byteNs_ = 0;
    std::int64_t busyUntil_ = 0;
};
} // namespace midi
