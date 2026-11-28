// Non-RT Pro DJ Link & optional Ableton Link IPv4 sync service (NET-01, Core 0 SCHED_OTHER).
// Strictly IPv4 (AF_INET only; stock Linux 3.0.101 sets # CONFIG_IPV6 is not set), targeting eth0
// (IC2602 LAN8720A-CP 100Base-TX RMII + AutoIP 169.254.x.x). Enforces SO_RCVBUF = 65536, O_NONBLOCK,
// <= 200 pkt / 5 ms anti-flood rate limiting, BPM [40..220], SYNC_GUARD +/-15%, <= 4 peers, and STAGE_LOCK.
#pragma once

#include "engine/EngineApi.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace services::net
{
struct ProDjLinkConfig
{
    std::string interfaceName = "eth0";
    bool enableAbletonLink = false;                // optional IPv4-only Ableton Link bridge (224.76.78.75:20808)
    bool syncGuard = true;                         // reject instantaneous BPM jumps > +/-15%
    bool stageLock = true;                         // 0 listening TCP/admin ports in live stage mode
    std::vector<std::uint32_t> allowedPeersIpv4{}; // host-order IPv4 whitelist (empty = accept up to 4 peers)
};

struct PeerInfo
{
    std::uint32_t ipv4 = 0; // host byte order
    std::uint8_t deviceId = 0;
    bool isMaster = false;
    bool abletonLink = false;
    double bpm = 0.0;
    std::uint8_t beatInBar = 0;
    double lastSeenMs = 0.0;
    std::string name{};
};

struct ProDjLinkStatus
{
    bool running = false;
    bool ethUp = false;
    bool autoIp = false;
    bool stageLock = true;
    bool syncGuard = true;
    bool abletonLinkActive = false;
    std::uint32_t localIpv4 = 0; // host byte order
    std::uint8_t masterPeerId = 0;
    double masterBpm = 0.0;
    std::uint8_t beatInBar = 0;
    std::uint64_t beatCount = 0;
    std::uint64_t rxPackets = 0;
    std::uint64_t droppedPackets = 0;
    std::uint64_t malformedPackets = 0;
    std::uint64_t syncGuardRejects = 0;
    std::size_t peerCount = 0;
    std::array<PeerInfo, 4> peers{};
};

class ProDjLinkService
{
public:
    static constexpr std::uint16_t kPortKeepalive = 50000;
    static constexpr std::uint16_t kPortBeat = 50001;
    static constexpr std::uint16_t kPortStatus = 50002;
    static constexpr std::uint16_t kPortAbletonLink = 20808;
    static constexpr int kSocketRcvBufBytes = 65536;
    static constexpr int kMaxPacketsPer5Ms = 200;
    static constexpr double kRateWindowMs = 5.0;
    static constexpr double kMinBpm = 40.0;
    static constexpr double kMaxBpm = 220.0;
    static constexpr double kSyncGuardRatio = 0.15;
    static constexpr std::size_t kMaxPeers = 4;
    static constexpr double kPeerTimeoutMs = 5000.0;
    static constexpr std::size_t kMaxDatagramBytes = 1500;

    explicit ProDjLinkService(ProDjLinkConfig config = {});
    ~ProDjLinkService();

    ProDjLinkService(const ProDjLinkService&) = delete;
    ProDjLinkService& operator=(const ProDjLinkService&) = delete;

    bool start(std::string& info);
    void stop();

    void setSyncEnabled(bool enabled) noexcept { syncEnabled_.store(enabled, std::memory_order_relaxed); }
    bool syncEnabled() const noexcept { return syncEnabled_.load(std::memory_order_relaxed); }
    void setSyncGuard(bool enabled) noexcept;
    void resetSyncBaseline() noexcept;
    void setAllowedPeers(std::vector<std::uint32_t> ipv4HostOrder);

    ProDjLinkStatus status() const;
    std::optional<double> takeTempoUpdate() noexcept;
    bool pollTransport(engine::EngineBridge& bridge) noexcept;

    // Pure-C++ datagram validator/processor (non-blocking, zero dynamic allocation on packet rejection).
    bool processDatagram(std::uint16_t port, std::uint32_t srcIpv4HostOrder, const std::uint8_t* data, std::size_t len,
                         double nowMs);

    static bool isAutoIp(std::uint32_t ipv4HostOrder) noexcept
    {
        return (ipv4HostOrder & 0xFFFF0000u) == 0xA9FE0000u; // 169.254.0.0/16
    }
    static bool isValidBpm(double bpm) noexcept;
    static std::string formatIpv4(std::uint32_t ipv4HostOrder);

private:
    bool openSockets(std::string& info);
    void closeSockets() noexcept;
    void run();
    void refreshInterfaceState() noexcept;
    bool rateLimitAllow(double nowMs) noexcept;
    bool peerAllowed(std::uint32_t srcIpv4HostOrder) const noexcept;
    void prunePeers(double nowMs) noexcept;
    bool updatePeerBpm(std::uint32_t srcIpv4, std::uint8_t deviceId, const char* name, std::size_t nameLen,
                       bool isMaster, bool abletonLink, bool hasBpm, double bpm, std::uint8_t beatInBar,
                       bool isBeatPacket, double nowMs) noexcept;

    ProDjLinkConfig config_;
    std::array<int, 4> sockets_{-1, -1, -1, -1}; // 50000, 50001, 50002, optional 20808
    std::thread thread_;
    std::atomic<bool> quit_{false}, running_{false}, syncEnabled_{false};
    std::atomic<bool> tempoPending_{false};
    std::atomic<double> pendingTempo_{0.0};

    mutable std::mutex mutex_;
    std::vector<std::uint32_t> allowedPeers_;
    std::array<PeerInfo, kMaxPeers> peers_{};
    std::size_t peerCount_ = 0;
    double windowStartMs_ = -1.0;
    int windowPackets_ = 0;
    double lockedBpm_ = 0.0;
    std::uint8_t masterPeerId_ = 0;
    std::uint8_t beatInBar_ = 0;
    std::uint64_t beatCount_ = 0;
    std::uint64_t rxPackets_ = 0;
    std::uint64_t droppedPackets_ = 0;
    std::uint64_t malformedPackets_ = 0;
    std::uint64_t syncGuardRejects_ = 0;
    bool ethUp_ = false;
    bool autoIp_ = false;
    std::uint32_t localIpv4_ = 0;
};
} // namespace services::net
