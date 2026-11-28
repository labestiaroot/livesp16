#include "services/net/ProDjLinkService.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace services::net
{
namespace
{
constexpr std::array<std::uint8_t, 10> kProDjMagic{'Q', 's', 'p', 't', '1', 'W', 'm', 'J', 'O', 'L'};
constexpr std::array<std::uint8_t, 8> kAbletonLinkMagic{'_', 'a', 's', 'd', 'p', '_', 'v', '1'};
constexpr const char* kAbletonLinkMulticast = "224.76.78.75"; // IPv4-only Link multicast group

double monotonicMs() noexcept
{
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

std::uint16_t readBe16(const std::uint8_t* p) noexcept
{
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::uint32_t readBe32(const std::uint8_t* p) noexcept
{
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

double readBe64Double(const std::uint8_t* p) noexcept
{
    const std::uint64_t bits = (static_cast<std::uint64_t>(readBe32(p)) << 32) | readBe32(p + 4);
    double out = 0.0;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

std::string sanitizeName(const char* raw, std::size_t maxLen)
{
    std::string s;
    for (std::size_t i = 0; i < maxLen && raw[i] != '\0'; ++i)
    {
        const unsigned char ch = static_cast<unsigned char>(raw[i]);
        if (ch >= 0x20 && ch <= 0x7E)
            s.push_back(static_cast<char>(ch));
    }
    return s;
}

int openUdpIpv4Socket(std::uint16_t port, bool joinAbletonMulticast, std::string& error) noexcept
{
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0); // strictly IPv4 AF_INET
    if (fd < 0)
    {
        error = "socket(" + std::to_string(port) + "): " + std::strerror(errno);
        return -1;
    }
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0)
        (void)::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);

    const int one = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    (void)::setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    const int rcvBuf = ProDjLinkService::kSocketRcvBufBytes;
    (void)::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvBuf, sizeof(rcvBuf));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0)
    {
        error = "bind(" + std::to_string(port) + "): " + std::strerror(errno);
        ::close(fd);
        return -1;
    }

    if (joinAbletonMulticast)
    {
        ip_mreq mreq{};
        if (::inet_pton(AF_INET, kAbletonLinkMulticast, &mreq.imr_multiaddr) == 1)
        {
            mreq.imr_interface.s_addr = htonl(INADDR_ANY);
            (void)::setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));
        }
    }
    return fd;
}

void pinNonRtCore0() noexcept
{
#ifdef __linux__
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(0, &set);
    (void)::pthread_setaffinity_np(::pthread_self(), sizeof(set), &set);
    (void)::pthread_setname_np(::pthread_self(), "prodj-link");
    // Ensure SCHED_OTHER (never SCHED_FIFO) with gentle nice -5 for non-RT network sync.
    sched_param sp{};
    sp.sched_priority = 0;
    (void)::pthread_setschedparam(::pthread_self(), SCHED_OTHER, &sp);
    (void)::setpriority(PRIO_PROCESS, 0, -5);
#endif
}
} // namespace

ProDjLinkService::ProDjLinkService(ProDjLinkConfig config)
    : config_(std::move(config)), allowedPeers_(config_.allowedPeersIpv4)
{
    if (allowedPeers_.size() > kMaxPeers)
        allowedPeers_.resize(kMaxPeers);
}

ProDjLinkService::~ProDjLinkService()
{
    stop();
}

bool ProDjLinkService::isValidBpm(double bpm) noexcept
{
    return std::isfinite(bpm) && bpm >= kMinBpm && bpm <= kMaxBpm;
}

std::string ProDjLinkService::formatIpv4(std::uint32_t ipv4HostOrder)
{
    char buf[INET_ADDRSTRLEN]{};
    in_addr addr{};
    addr.s_addr = htonl(ipv4HostOrder);
    if (::inet_ntop(AF_INET, &addr, buf, sizeof(buf)) == nullptr)
        return "0.0.0.0";
    return buf;
}

bool ProDjLinkService::openSockets(std::string& info)
{
    constexpr std::array<std::uint16_t, 3> kPorts{kPortKeepalive, kPortBeat, kPortStatus};
    for (std::size_t i = 0; i < kPorts.size(); ++i)
    {
        sockets_[i] = openUdpIpv4Socket(kPorts[i], false, info);
        if (sockets_[i] < 0)
        {
            closeSockets();
            return false;
        }
    }
    if (config_.enableAbletonLink)
    {
        std::string linkErr;
        sockets_[3] = openUdpIpv4Socket(kPortAbletonLink, true, linkErr);
    }
    info = "prodj-link IPv4 UDP 50000-50002" + std::string(sockets_[3] >= 0 ? " + Link 20808" : "") + " on " +
           config_.interfaceName + (config_.stageLock ? " (STAGE_LOCK)" : "");
    return true;
}

void ProDjLinkService::closeSockets() noexcept
{
    for (int& fd : sockets_)
    {
        if (fd >= 0)
        {
            ::close(fd);
            fd = -1;
        }
    }
}

bool ProDjLinkService::start(std::string& info)
{
    stop();
    refreshInterfaceState();
    if (! openSockets(info))
        return false;
    quit_.store(false, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    thread_ = std::thread([this] { run(); });
    return true;
}

void ProDjLinkService::stop()
{
    quit_.store(true, std::memory_order_release);
    if (thread_.joinable())
        thread_.join();
    closeSockets();
    running_.store(false, std::memory_order_release);
}

void ProDjLinkService::setSyncGuard(bool enabled) noexcept
{
    std::lock_guard<std::mutex> lock(mutex_);
    config_.syncGuard = enabled;
}

void ProDjLinkService::resetSyncBaseline() noexcept
{
    std::lock_guard<std::mutex> lock(mutex_);
    lockedBpm_ = 0.0;
}

void ProDjLinkService::setAllowedPeers(std::vector<std::uint32_t> ipv4HostOrder)
{
    if (ipv4HostOrder.size() > kMaxPeers)
        ipv4HostOrder.resize(kMaxPeers);
    std::lock_guard<std::mutex> lock(mutex_);
    allowedPeers_ = std::move(ipv4HostOrder);
}

ProDjLinkStatus ProDjLinkService::status() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    ProDjLinkStatus s;
    s.running = running_.load(std::memory_order_relaxed);
    s.ethUp = ethUp_;
    s.autoIp = autoIp_;
    s.stageLock = config_.stageLock;
    s.syncGuard = config_.syncGuard;
    s.abletonLinkActive = sockets_[3] >= 0 || config_.enableAbletonLink;
    s.localIpv4 = localIpv4_;
    s.masterPeerId = masterPeerId_;
    s.masterBpm = lockedBpm_;
    s.beatInBar = beatInBar_;
    s.beatCount = beatCount_;
    s.rxPackets = rxPackets_;
    s.droppedPackets = droppedPackets_;
    s.malformedPackets = malformedPackets_;
    s.syncGuardRejects = syncGuardRejects_;
    s.peerCount = peerCount_;
    s.peers = peers_;
    return s;
}

std::optional<double> ProDjLinkService::takeTempoUpdate() noexcept
{
    if (! tempoPending_.exchange(false, std::memory_order_acquire))
        return std::nullopt;
    return pendingTempo_.load(std::memory_order_relaxed);
}

bool ProDjLinkService::pollTransport(engine::EngineBridge& bridge) noexcept
{
    if (! syncEnabled_.load(std::memory_order_relaxed))
        return false;
    const auto bpm = takeTempoUpdate();
    if (! bpm || ! isValidBpm(*bpm))
        return false;
    return bridge.post(engine::TransportCmd{engine::TransportCmd::SetTempo, *bpm});
}

void ProDjLinkService::refreshInterfaceState() noexcept
{
    bool up = false;
    {
        std::ifstream oper("/sys/class/net/" + config_.interfaceName + "/operstate");
        std::string state;
        if (std::getline(oper, state))
            up = state == "up";
    }
    std::uint32_t foundIp = 0;
    ifaddrs* list = nullptr;
    if (::getifaddrs(&list) == 0 && list != nullptr)
    {
        for (const ifaddrs* cur = list; cur != nullptr; cur = cur->ifa_next)
        {
            if (cur->ifa_addr == nullptr || cur->ifa_addr->sa_family != AF_INET)
                continue;
            if (cur->ifa_name != nullptr && config_.interfaceName == cur->ifa_name)
            {
                const auto* sin = reinterpret_cast<const sockaddr_in*>(cur->ifa_addr);
                foundIp = ntohl(sin->sin_addr.s_addr);
                break;
            }
        }
        ::freeifaddrs(list);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    ethUp_ = up || foundIp != 0;
    localIpv4_ = foundIp;
    autoIp_ = foundIp != 0 && isAutoIp(foundIp);
}

bool ProDjLinkService::rateLimitAllow(double nowMs) noexcept
{
    if (windowStartMs_ < 0.0 || nowMs < windowStartMs_ || nowMs - windowStartMs_ >= kRateWindowMs)
    {
        windowStartMs_ = nowMs;
        windowPackets_ = 0;
    }
    if (windowPackets_ >= kMaxPacketsPer5Ms)
    {
        ++droppedPackets_;
        return false;
    }
    ++windowPackets_;
    return true;
}

bool ProDjLinkService::peerAllowed(std::uint32_t srcIpv4HostOrder) const noexcept
{
    if (allowedPeers_.empty())
        return true;
    return std::find(allowedPeers_.begin(), allowedPeers_.end(), srcIpv4HostOrder) != allowedPeers_.end();
}

void ProDjLinkService::prunePeers(double nowMs) noexcept
{
    std::size_t write = 0;
    for (std::size_t i = 0; i < peerCount_; ++i)
    {
        if (nowMs - peers_[i].lastSeenMs <= kPeerTimeoutMs)
            peers_[write++] = peers_[i];
    }
    for (std::size_t i = write; i < kMaxPeers; ++i)
        peers_[i] = PeerInfo{};
    peerCount_ = write;
}

bool ProDjLinkService::updatePeerBpm(std::uint32_t srcIpv4, std::uint8_t deviceId, const char* name,
                                     std::size_t nameLen, bool isMaster, bool abletonLink, bool hasBpm, double bpm,
                                     std::uint8_t beatInBar, bool isBeatPacket, double nowMs) noexcept
{
    // Validate payload semantics BEFORE mutating peer table or master ownership.
    if (hasBpm)
    {
        if (! isValidBpm(bpm))
        {
            ++malformedPackets_;
            return false;
        }
        if (config_.syncGuard && lockedBpm_ > 0.0)
        {
            const double deltaRatio = std::fabs(bpm - lockedBpm_) / lockedBpm_;
            if (deltaRatio > kSyncGuardRatio)
            {
                ++syncGuardRejects_;
                return false;
            }
        }
    }
    if (isBeatPacket && (beatInBar < 1 || beatInBar > 4))
    {
        ++malformedPackets_;
        return false;
    }

    prunePeers(nowMs);
    PeerInfo* slot = nullptr;
    for (std::size_t i = 0; i < peerCount_; ++i)
    {
        if (peers_[i].ipv4 == srcIpv4 || (deviceId != 0 && peers_[i].deviceId == deviceId))
        {
            slot = &peers_[i];
            break;
        }
    }
    if (slot == nullptr)
    {
        if (peerCount_ >= kMaxPeers)
        {
            ++droppedPackets_;
            return false;
        }
        slot = &peers_[peerCount_++];
        slot->ipv4 = srcIpv4;
        slot->deviceId = deviceId;
    }
    slot->lastSeenMs = nowMs;
    slot->abletonLink = abletonLink;
    if (name != nullptr && nameLen > 0)
        slot->name = sanitizeName(name, nameLen);
    if (isMaster)
    {
        for (std::size_t i = 0; i < peerCount_; ++i)
            peers_[i].isMaster = (&peers_[i] == slot);
        masterPeerId_ = deviceId;
    }

    if (hasBpm)
    {
        slot->bpm = bpm;
        if (isMaster || masterPeerId_ == 0 || masterPeerId_ == deviceId)
        {
            lockedBpm_ = bpm;
            pendingTempo_.store(bpm, std::memory_order_relaxed);
            tempoPending_.store(true, std::memory_order_release);
        }
    }
    if (isBeatPacket)
    {
        slot->beatInBar = beatInBar;
        beatInBar_ = beatInBar;
        ++beatCount_;
    }
    return true;
}

bool ProDjLinkService::processDatagram(std::uint16_t port, std::uint32_t srcIpv4HostOrder, const std::uint8_t* data,
                                       std::size_t len, double nowMs)
{
    std::lock_guard<std::mutex> lock(mutex_);
    ++rxPackets_;
    if (! std::isfinite(nowMs))
    {
        ++malformedPackets_;
        return false;
    }
    if (! rateLimitAllow(nowMs))
        return false;
    if (data == nullptr || len == 0 || len > kMaxDatagramBytes || srcIpv4HostOrder == 0)
    {
        ++malformedPackets_;
        return false;
    }
    if (! peerAllowed(srcIpv4HostOrder))
    {
        ++droppedPackets_;
        return false;
    }

    // Optional IPv4-only Ableton Link datagram (port 20808, "_asdp_v1" header + IEEE754 BE tempo at offset 16).
    if (port == kPortAbletonLink)
    {
        if (! config_.enableAbletonLink || len < 24 ||
            std::memcmp(data, kAbletonLinkMagic.data(), kAbletonLinkMagic.size()) != 0)
        {
            ++malformedPackets_;
            return false;
        }
        const double bpm = readBe64Double(data + 16);
        std::uint8_t beat = 1;
        if (len > 24)
        {
            beat = data[24];
            if (beat < 1 || beat > 4)
            {
                ++malformedPackets_;
                return false;
            }
        }
        return updatePeerBpm(srcIpv4HostOrder, static_cast<std::uint8_t>(srcIpv4HostOrder & 0xFFu), "AbletonLink", 11,
                             true, true, true, bpm, beat, true, nowMs);
    }

    // Standard Pro DJ Link header: 10-byte magic "Qspt1WmJOL" + packet type byte at index 10.
    if (len < 12 || std::memcmp(data, kProDjMagic.data(), kProDjMagic.size()) != 0)
    {
        ++malformedPackets_;
        return false;
    }

    const std::uint8_t type = data[10];
    if (port == kPortKeepalive && type == 0x06)
    {
        if (len < 54)
        {
            ++malformedPackets_;
            return false;
        }
        const std::uint8_t devId = data[0x24];
        return updatePeerBpm(srcIpv4HostOrder, devId, reinterpret_cast<const char*>(data + 0x0c), 20, false, false,
                             false, 0.0, 0, false, nowMs);
    }

    if (port == kPortBeat && type == 0x28)
    {
        if (len < 96)
        {
            ++malformedPackets_;
            return false;
        }
        const std::uint8_t devId = data[0x21];
        const std::uint32_t pitchRaw = readBe32(data + 0x54);
        const std::uint16_t trackBpm100 = readBe16(data + 0x5a);
        const std::uint8_t beat = data[0x5c];
        if (pitchRaw == 0 || pitchRaw > 0x400000u || trackBpm100 == 0 || trackBpm100 == 0xFFFFu || beat < 1 || beat > 4)
        {
            ++malformedPackets_;
            return false;
        }
        const double bpm = (static_cast<double>(trackBpm100) / 100.0) * (static_cast<double>(pitchRaw) / 1048576.0);
        return updatePeerBpm(srcIpv4HostOrder, devId, reinterpret_cast<const char*>(data + 0x0b), 20, false, false,
                             true, bpm, beat, true, nowMs);
    }

    if (port == kPortStatus && type == 0x0a)
    {
        if (len < 168)
        {
            ++malformedPackets_;
            return false;
        }
        const std::uint8_t devId = data[0x21];
        const std::uint8_t flags = data[0x89];
        const bool isMaster = (flags & 0x20u) != 0;
        const std::uint32_t pitchRaw = readBe32(data + 0x8c);
        const std::uint16_t trackBpm100 = readBe16(data + 0x92);
        const std::uint8_t beat = data[0xa6];
        if (pitchRaw == 0 || pitchRaw > 0x400000u || trackBpm100 == 0 || trackBpm100 == 0xFFFFu || beat > 4)
        {
            ++malformedPackets_;
            return false;
        }
        const double bpm = (static_cast<double>(trackBpm100) / 100.0) * (static_cast<double>(pitchRaw) / 1048576.0);
        return updatePeerBpm(srcIpv4HostOrder, devId, reinterpret_cast<const char*>(data + 0x0b), 20, isMaster, false,
                             true, bpm, beat, false, nowMs);
    }

    ++malformedPackets_;
    return false;
}

void ProDjLinkService::run()
{
    pinNonRtCore0();
    constexpr std::array<std::uint16_t, 4> kPorts{kPortKeepalive, kPortBeat, kPortStatus, kPortAbletonLink};
    std::array<std::uint8_t, kMaxDatagramBytes> buf{};
    double lastNetRefreshMs = monotonicMs();

    while (! quit_.load(std::memory_order_acquire))
    {
        pollfd pfds[4]{};
        nfds_t nfds = 0;
        std::array<std::uint16_t, 4> pfdPorts{};
        for (std::size_t i = 0; i < sockets_.size(); ++i)
        {
            if (sockets_[i] >= 0)
            {
                pfds[nfds] = {sockets_[i], POLLIN, 0};
                pfdPorts[nfds] = kPorts[i];
                ++nfds;
            }
        }
        if (nfds == 0)
            break;

        const int ready = ::poll(pfds, nfds, 50);
        const double now = monotonicMs();
        if (now - lastNetRefreshMs >= 2000.0)
        {
            refreshInterfaceState();
            lastNetRefreshMs = now;
        }
        if (ready <= 0)
            continue;

        for (nfds_t i = 0; i < nfds; ++i)
        {
            if ((pfds[i].revents & POLLIN) == 0)
                continue;
            // Bounded drain per poll pass so floods cannot starve the loop.
            for (int burst = 0; burst < kMaxPacketsPer5Ms; ++burst)
            {
                sockaddr_in src{};
                socklen_t srcLen = sizeof(src);
                const ssize_t n =
                    ::recvfrom(pfds[i].fd, buf.data(), buf.size(), 0, reinterpret_cast<sockaddr*>(&src), &srcLen);
                if (n < 0)
                {
                    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
                        break;
                    break;
                }
                if (src.sin_family != AF_INET)
                    continue;
                (void)processDatagram(pfdPorts[i], ntohl(src.sin_addr.s_addr), buf.data(), static_cast<std::size_t>(n),
                                      monotonicMs());
            }
        }
    }
}
} // namespace services::net
