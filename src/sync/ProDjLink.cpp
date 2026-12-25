#include "sync/ProDjLink.h"

#include "base/os/Poller.h"
#include "base/os/Time.h"
#include "base/threads/Spawn.h"

#include <cstring>

namespace pdjl
{
namespace
{
// Players that support beat sync with other devices (to confirm against A p.72 and hardware, §17).
constexpr std::string_view kCompatible[] = {"CDJ-3000",    "CDJ-2000NXS2", "CDJ-2000NXS", "CDJ-TOUR1", "XDJ-1000MK2",
                                            "XDJ-1000",    "XDJ-700",      "XDJ-XZ",      "XDJ-RX3",   "CDJ-3000X"};

std::string_view nameOf(const std::array<char, 21>& n) noexcept { return {n.data(), ::strnlen(n.data(), n.size())}; }
} // namespace

std::span<const std::string_view> ProDjLinkFollower::defaultCompatible() noexcept { return kCompatible; }

bool ProDjLinkFollower::compatible(std::string_view name) const noexcept
{
    for (const auto& m : compatible_)
        if (m == name)
            return true;
    return false;
}

Device* ProDjLinkFollower::find(int number) noexcept
{
    for (int i = 0; i < count_; ++i)
        if (devices_[static_cast<std::size_t>(i)].number == number)
            return &devices_[static_cast<std::size_t>(i)];
    return nullptr;
}

Device* ProDjLinkFollower::upsert(const Packet& p, std::int64_t at) noexcept
{
    if (p.device <= 0)
        return nullptr;
    Device* d = find(p.device);
    if (d == nullptr)
    {
        if (count_ == kMaxDevices)
        {
            ++ignoredDevices_; // observable: a 9th+ device was seen but the table is full (kMaxDevices == 8)
            return nullptr;
        }
        d = &devices_[static_cast<std::size_t>(count_++)];
        *d = Device {};
        d->number = p.device;
    }
    d->seenNs = at;
    if (p.name[0] != 0)
        d->name = p.name;
    switch (p.kind)
    {
        case PacketKind::CdjStatus:
            d->player = true;
            d->flags = p.flags;
            d->bpm = p.effectiveBpm();
            break;
        case PacketKind::MixerStatus:
            d->flags = p.flags;
            d->bpm = p.effectiveBpm();
            break;
        case PacketKind::Beat: d->bpm = p.effectiveBpm(); break;
        default: break;
    }
    return d;
}

bool ProDjLinkFollower::autoAvailable() const noexcept
{
    if (allowAllPlayers_ || compatible_.empty())
        return true;
    for (int i = 0; i < count_; ++i)
    {
        const Device& d = devices_[static_cast<std::size_t>(i)];
        if (d.player && ! compatible(nameOf(d.name)))
            return false;
    }
    return true;
}

int ProDjLinkFollower::choose() const noexcept
{
    if (choice_ != MasterChoice::Auto)
    {
        const int n = static_cast<int>(choice_); // Player1 = 1 …
        for (int i = 0; i < count_; ++i)
            if (devices_[static_cast<std::size_t>(i)].number == n)
                return n;
        return 0;
    }
    if (! autoAvailable())
        return 0;
    for (int i = 0; i < count_; ++i)
        if ((devices_[static_cast<std::size_t>(i)].flags & flags::kMaster) != 0)
            return devices_[static_cast<std::size_t>(i)].number;
    return 0;
}

bool ProDjLinkFollower::invalidate() noexcept
{
    if (! grid_.valid)
        return false;
    grid_.valid = false;
    return true;
}

bool ProDjLinkFollower::onPacket(const Packet& p, std::int64_t at) noexcept
{
    if (p.kind == PacketKind::None)
        return false;
    upsert(p, at);
    bool changed = false;
    const int m = choose();
    if (m != master_)
    {
        master_ = m;
        changed = invalidate(); // a new master: its own beat places the grid afresh
    }
    if (master_ == 0 || p.device != master_)
        return changed;
    if (p.kind == PacketKind::KeepAlive)
        return changed; // A keep-alive carries no tempo.
    masterSeenNs_ = at;
    const double bpm = p.effectiveBpm();
    if (! (bpm > 0.0))
        return invalidate() || changed; // no track loaded
    // The latency-compensated beat time: calibrated against the audio (beat) period, never negative and never after
    // arrival (at < latency is a bogus arrival).
    const auto beatNs = [&]() noexcept
    {
        const std::int64_t periodNs = static_cast<std::int64_t>(60'000'000'000.0 / bpm);
        const std::int64_t lat = latencyNs_ > periodNs ? periodNs : latencyNs_;
        return at > lat ? at - lat : std::int64_t {0};
    };
    if (p.kind == PacketKind::Beat)
    {
        grid_.valid = true;
        grid_.beatNs = beatNs();
        grid_.beatInBar = p.beatInBar > 0 ? p.beatInBar : 1;
        grid_.bpm = bpm;
        grid_.mode = mode_;
        return true;
    }
    if (p.kind == PacketKind::CdjStatus || p.kind == PacketKind::MixerStatus)
    {
        // Between beats: the tempo (a pitch move); BPM SYNC needs no beat at all.
        if (! grid_.valid && mode_ == engine::midi_rt::BeatGrid::Bpm)
        {
            grid_ = engine::midi_rt::BeatGrid {true, beatNs(), 1, bpm, mode_}; // the same latency compensation
            return true;
        }
        if (grid_.valid && (grid_.bpm != bpm || grid_.mode != mode_))
        {
            grid_.bpm = bpm;
            grid_.mode = mode_;
            return true;
        }
    }
    return changed;
}

bool ProDjLinkFollower::tick(std::int64_t now) noexcept
{
    for (int i = 0; i < count_;)
    {
        if (now - devices_[static_cast<std::size_t>(i)].seenNs > kForgetNs)
            devices_[static_cast<std::size_t>(i)] = devices_[static_cast<std::size_t>(--count_)];
        else
            ++i;
    }
    bool changed = false;
    const int m = choose();
    if (m != master_)
    {
        master_ = m;
        changed = invalidate();
    }
    if (master_ != 0 && now - masterSeenNs_ > kLossNs)
        changed = invalidate() || changed; // SYN-013: the engine keeps the last tempo
    if (grid_.valid && grid_.mode != mode_)
    {
        grid_.mode = mode_;
        changed = true;
    }
    return changed;
}

// ------------------------------------------------------------------------------------------------------- listener

ProDjLinkListener::ProDjLinkListener(engine::midi_rt::MidiHub& hub, const base::threads::ThreadMap& map) noexcept
    : hub_(hub), map_(map)
{
}

ProDjLinkListener::~ProDjLinkListener() { stop(); }

base::Result<void> ProDjLinkListener::start(base::os::Ipv4 address, ListenerPorts ports)
{
    stop();
    const auto resetSockets = [&]() noexcept
    {
        for (auto& sock : sockets_)
            sock = base::os::UdpSocket {};
        bound_.fill(0);
    };
    const std::array<std::uint16_t, 3> want {ports.announce, ports.beat, ports.status};
    for (std::size_t i = 0; i < want.size(); ++i)
    {
        auto s = base::os::UdpSocket::bind(address, want[i]);
        if (! s.ok())
        {
            resetSockets();
            return base::Result<void>::failure("PRO DJ LINK: cannot listen on UDP " + std::to_string(want[i]),
                                               s.error().detail);
        }
        sockets_[i] = std::move(s.value());
        bound_[i] = sockets_[i].localPort();
    }
    stopping_.store(false);
    auto t = base::threads::spawn(map_, base::threads::Role::Pdjl, [this] { loop(sockets_); }, "pdjl");
    if (! t.ok())
    {
        resetSockets();
        return base::Result<void>::failure("PRO DJ LINK: cannot start its thread", t.error().detail);
    }
    thread_ = std::move(t.value());
    return {};
}

void ProDjLinkListener::stop() noexcept
{
    if (! thread_.joinable())
        return;
    stopping_.store(true, std::memory_order_release);
    stop_.signal();
    thread_.join();
    thread_ = base::os::Thread {};
    for (auto& s : sockets_)
        s = base::os::UdpSocket {};
    bound_.fill(0);
    followed_.store(0);
    hub_.publishGrid({}); // nothing followed any more
}

void ProDjLinkListener::loop(std::array<base::os::UdpSocket, 3>& sockets) noexcept
{
    constexpr std::array<std::uint16_t, 3> kRoles {kPortAnnounce, kPortBeat, kPortStatus};
    base::os::Poller poller;
    poller.add(stop_.nativeHandle(), base::os::kReadable, 3);
    for (std::size_t i = 0; i < sockets.size(); ++i)
        poller.add(sockets[i].nativeHandle(), base::os::kReadable, i);
    ProDjLinkFollower f;
    std::array<base::os::PollReady, 4> ready {};
    std::array<std::byte, 1500> buffer {};
    const auto apply = [&]
    {
        f.setMaster(static_cast<MasterChoice>(master_.load(std::memory_order_relaxed)));
        f.setMode(static_cast<engine::midi_rt::BeatGrid::Mode>(mode_.load(std::memory_order_relaxed)));
        f.setLatencyNs(latency_.load(std::memory_order_relaxed));
        f.setAllowAllPlayers(allowAllPlayers_.load(std::memory_order_relaxed));
    };
    const auto publish = [&]
    {
        hub_.publishGrid(f.grid());
        followed_.store(f.master(), std::memory_order_relaxed);
        ignoredDevices_.store(f.ignoredDevices(), std::memory_order_relaxed);
    };
    while (! stopping_.load(std::memory_order_acquire))
    {
        const int n = poller.wait(ready, 250'000'000);
        apply();
        bool changed = false;
        for (int i = 0; i < n; ++i)
        {
            const auto tag = ready[static_cast<std::size_t>(i)].tag;
            if (tag >= sockets.size())
                continue;
            base::os::Datagram info;
            int drained = 0;
            while (drained < kMaxPacketsPerWake && sockets[tag].receive(buffer, info))
            {
                ++drained;
                const std::int64_t at = base::os::monotonicNs();
                packets_.fetch_add(1, std::memory_order_relaxed);
                const Packet p = parse({buffer.data(), info.size}, kRoles[tag]);
                changed = f.onPacket(p, at) || changed;
            }
            if (drained >= kMaxPacketsPerWake)
            {
                // Cap hit: leave remaining datagrams queued so tick()/publish()/shutdown stay responsive
                // under a UDP storm (ERR-05: passive receive-only; no TX/backpressure possible).
                burstTruncations_.fetch_add(1, std::memory_order_relaxed);
            }
        }
        changed = f.tick(base::os::monotonicNs()) || changed;
        if (changed)
            publish();
        else
        {
            followed_.store(f.master(), std::memory_order_relaxed);
            ignoredDevices_.store(f.ignoredDevices(), std::memory_order_relaxed);
        }
    }
}
} // namespace pdjl
