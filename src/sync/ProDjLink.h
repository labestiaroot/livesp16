// PRO DJ LINK sync (plan §9.3; A p.71–73): the players and the mixer on the network, the followed master, and the
// beat grid the engine's MIDI stage follows through the same transport correction as a MIDI clock.
//
//   ProDjLinkFollower   pure logic (tests feed it packets): the device table (keep-alive, status, beat), the master
//                       — MASTER PLAYER 1–4, or AUTO = the device that flags itself tempo master, available only
//                       while every player seen is on the compatibility list (A p.72) — and the grid: each beat
//                       packet of the master is a beat at its arrival time (− the configured network latency), BPM =
//                       the track's BPM × pitch, beat in bar from the packet; its status packets update the tempo
//                       between beats. A master silent for kLossNs (or gone, or replaced) invalidates the grid: the
//                       engine keeps the last tempo (SYN-013).
//   ProDjLinkListener   the pdjl thread (Role::Pdjl): UDP 50000–50002 through base::os::UdpSocket, a Poller, the
//                       follower, MidiHub::publishGrid on every change. Passive: it sends nothing (the unit as a
//                       PRO DJ LINK device — keep-alives, its own beat — is not implemented, §17).
//
// Thread safety:
//   - ProDjLinkFollower: NOT thread-safe; mutated exclusively by the pdjl listener thread (or single-threaded tests).
//   - ProDjLinkListener: start() and stop() are message-thread only; boundPorts() is immutable while running().
//     Configuration setters (setMaster/setMode/setLatencyNs/setAllowAllPlayers) and telemetry getters
//     (followedMaster/packets/allowAllPlayers) use relaxed atomics and are safe to call concurrently from the message
//     thread while the pdjl thread runs.
#pragma once

#include "base/Result.h"
#include "base/os/Event.h"
#include "base/os/Socket.h"
#include "base/os/Thread.h"
#include "base/threads/ThreadMap.h"
#include "engine/midi_rt/MidiWire.h"
#include "sync/PdjlPackets.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <span>
#include <string_view>

namespace pdjl
{
enum class MasterChoice : std::uint8_t { Auto, Player1, Player2, Player3, Player4 }; // A p.72

struct Device
{
    int number = 0;
    std::array<char, 21> name {};
    std::int64_t seenNs = 0;
    std::uint8_t flags = 0;
    double bpm = 0.0;
    bool player = false; // a CDJ / XDJ (status kind CDJ), not the mixer
};

class ProDjLinkFollower
{
public:
    static constexpr int kMaxDevices = 8;
    static constexpr std::int64_t kLossNs = 2'000'000'000;   // the master's silence that ends the grid
    static constexpr std::int64_t kForgetNs = 10'000'000'000; // a device not heard for this long leaves the table
    // Network latency compensation is bounded: a bogus / stale setting can neither push a beat into the future nor
    // underflow the monotonic timestamp to a negative one.
    static constexpr std::int64_t kMaxLatencyNs = 1'000'000'000;

    // The models AUTO works with (A p.72: "every player on the network must support it"). To be confirmed against
    // the manual's list and real hardware (§17); a name not on the list makes AUTO unavailable.
    static std::span<const std::string_view> defaultCompatible() noexcept;

    void setMaster(MasterChoice c) noexcept { choice_ = c; }
    void setMode(engine::midi_rt::BeatGrid::Mode m) noexcept { mode_ = m; }
    void setLatencyNs(std::int64_t ns) noexcept
    {
        latencyNs_ = ns < 0 ? 0 : (ns > kMaxLatencyNs ? kMaxLatencyNs : ns);
    }
    void setCompatible(std::span<const std::string_view> models) noexcept { compatible_ = models; }
    void setAllowAllPlayers(bool on) noexcept { allowAllPlayers_ = on; }
    bool allowAllPlayers() const noexcept { return allowAllPlayers_; }

    // A packet received at `arrivalNs`; true when the grid changed (publish it).
    bool onPacket(const Packet& p, std::int64_t arrivalNs) noexcept;
    // Time passing without packets (loss, forgetting); true when the grid changed.
    bool tick(std::int64_t nowNs) noexcept;

    const engine::midi_rt::BeatGrid& grid() const noexcept { return grid_; }
    int master() const noexcept { return master_; } // the followed device number, 0 = none
    bool autoAvailable() const noexcept;
    std::span<const Device> devices() const noexcept { return {devices_.data(), static_cast<std::size_t>(count_)}; }
    std::uint64_t ignoredDevices() const noexcept { return ignoredDevices_; }

private:
    Device* find(int number) noexcept;
    Device* upsert(const Packet& p, std::int64_t at) noexcept;
    int choose() const noexcept;
    bool compatible(std::string_view name) const noexcept;
    bool invalidate() noexcept;

    MasterChoice choice_ = MasterChoice::Auto;
    engine::midi_rt::BeatGrid::Mode mode_ = engine::midi_rt::BeatGrid::Bar;
    std::int64_t latencyNs_ = 0;
    std::span<const std::string_view> compatible_ = defaultCompatible();
    bool allowAllPlayers_ = false;
    std::array<Device, kMaxDevices> devices_ {};
    int count_ = 0;
    std::uint64_t ignoredDevices_ = 0;
    int master_ = 0;
    std::int64_t masterSeenNs_ = 0;
    engine::midi_rt::BeatGrid grid_ {};
};

struct ListenerPorts
{
    std::uint16_t announce = kPortAnnounce, beat = kPortBeat, status = kPortStatus; // 0 = any free port (tests)
};

class ProDjLinkListener
{
public:
    static constexpr int kMaxPacketsPerWake = 64; // bound drain per socket to keep tick()/publish()/shutdown responsive

    ProDjLinkListener(engine::midi_rt::MidiHub& hub, const base::threads::ThreadMap& map) noexcept;
    ~ProDjLinkListener(); // stops
    ProDjLinkListener(const ProDjLinkListener&) = delete;
    ProDjLinkListener& operator= (const ProDjLinkListener&) = delete;

    // Binds the three ports on `address` (any = every interface; MACHINE SETTING chooses one) and starts the thread.
    base::Result<void> start(base::os::Ipv4 address = base::os::Ipv4::any(), ListenerPorts ports = {});
    void stop() noexcept;
    bool running() const noexcept { return thread_.joinable(); }
    std::array<std::uint16_t, 3> boundPorts() const noexcept { return bound_; } // announce, beat, status

    // Settings (message thread; applied by the thread at its next packet).
    void setMaster(MasterChoice c) noexcept { master_.store(static_cast<std::uint8_t>(c), std::memory_order_relaxed); }
    void setMode(engine::midi_rt::BeatGrid::Mode m) noexcept
    {
        mode_.store(static_cast<std::uint8_t>(m), std::memory_order_relaxed);
    }
    void setLatencyNs(std::int64_t ns) noexcept { latency_.store(ns, std::memory_order_relaxed); }
    void setAllowAllPlayers(bool on) noexcept { allowAllPlayers_.store(on, std::memory_order_relaxed); }
    bool allowAllPlayers() const noexcept { return allowAllPlayers_.load(std::memory_order_relaxed); }

    int followedMaster() const noexcept { return followed_.load(std::memory_order_relaxed); } // 0 = none
    std::uint64_t packets() const noexcept { return packets_.load(std::memory_order_relaxed); }
    std::uint64_t ignoredDevices() const noexcept { return ignoredDevices_.load(std::memory_order_relaxed); }
    std::uint64_t burstTruncations() const noexcept { return burstTruncations_.load(std::memory_order_relaxed); }

private:
    void loop(std::array<base::os::UdpSocket, 3>& sockets) noexcept;

    engine::midi_rt::MidiHub& hub_;
    const base::threads::ThreadMap& map_;
    base::os::Thread thread_;
    base::os::Event stop_;
    std::atomic<bool> stopping_ {false};
    std::array<base::os::UdpSocket, 3> sockets_ {};
    std::array<std::uint16_t, 3> bound_ {};
    std::atomic<std::uint8_t> master_ {0}, mode_ {static_cast<std::uint8_t>(engine::midi_rt::BeatGrid::Bar)};
    std::atomic<std::int64_t> latency_ {0};
    std::atomic<bool> allowAllPlayers_ {false};
    std::atomic<int> followed_ {0};
    std::atomic<std::uint64_t> packets_ {0};
    std::atomic<std::uint64_t> ignoredDevices_ {0};
    std::atomic<std::uint64_t> burstTruncations_ {0};
};
} // namespace pdjl
