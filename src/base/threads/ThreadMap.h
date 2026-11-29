// Which scheduling every role gets: priority class, priority and cores. The platform provides its default
// (SystemTuning::threadMap); the `thread_map` setting can override entries in the syntax
//
//   <role>:<cores>[@<n>],…    cores = "*" (every core), core numbers joined by "+" ("0+3"), or "-" (inherit);
//                             n = FIFO priority 1…98 for a real-time role, nice −20…19 for the others.
//   example: "audio:1@80,worker:0+2@10"
//
// fitToLimit() squeezes the real-time priorities into what the system grants (rtkit typically allows ≤ 20) while
// keeping their order, so "clock > audio > dsp > midi_in > …" holds on every platform.
#pragma once

#include "base/threads/Role.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace base::threads
{
struct RoleSpec
{
    bool realtime = false; // FIFO at `priority`, else normal at nice `priority`
    int priority = 0;
    std::uint64_t cores = 0; // bit n = core n; 0 = inherit
    std::size_t stackBytes = 256 * 1024;
};

class ThreadMap
{
public:
    // Every role normal, nice 0, inherited cores.
    ThreadMap() = default;

    RoleSpec& operator[] (Role r) noexcept { return specs_[static_cast<std::size_t>(r)]; }
    const RoleSpec& operator[] (Role r) const noexcept { return specs_[static_cast<std::size_t>(r)]; }

    // Applies the entries of `text` over this map. False when an entry does not parse; the entries that do are
    // applied and `note` names the others.
    bool apply(std::string_view text, std::string& note);
    std::string describe() const;

    // Leaves the priorities alone when the highest fits under `limit`; otherwise maps them into 1…limit keeping their
    // strict order where the range allows (limit ≥ number of distinct priorities); roles beyond the range share the
    // lowest value. limit ≤ 0 makes every role normal.
    void fitToLimit(int limit);

    // Drops all core pinning (desktop default).
    void clearCores();

private:
    std::array<RoleSpec, kRoleCount> specs_ {};
};

// The core map of plan §7.1 for the SP-16 (i.MX6Q, 4 cores).
ThreadMap unitThreadMap();
// The same roles and priority order without pinning (Linux desktop, headless).
ThreadMap desktopThreadMap();
} // namespace base::threads
