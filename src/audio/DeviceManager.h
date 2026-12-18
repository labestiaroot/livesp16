// The secondary devices' life cycle (plan §8.2, §8.5) — message thread (the devmgr thread or the app's tick).
//
//   per device   Absent → Present → Opening → Running → Lost → Retiring → (Absent)
//   reconcile    on every hal::AudioSystem change (changeCount) and every 2 s: list() → present / absent
//   open         a wanted, present device: chooseEndpoint (rate first, one rate per attempt; a rate that failed is
//                skipped on the next attempt; at start-up only after it failed twice in a row, a first failure being
//                often the device not ready yet), open, SecondaryBridge (seeded with the device's stored ppm), routing from the RoutingMatrix, start;
//                then the bridge is published to the master's BridgeSet. Never more than one reconfiguration of the
//                same device per 4 s (the AudioFuse needs that between rate changes).
//   start-up     only for the devices wanted by the first setWanted() (the interface chosen when the app starts),
//                opened within 10 s of the start: at boot the app and a bus-powered interface are both still starting,
//                and an interface opened too early can stream without working.
//     settle     they do not open in the manager's first 3 s;
//     watchdog   a running one is closed and opened again (as a manual INTERNAL → interface switch would) when its
//                thread runs no period for 5 s, or before it ever worked: its capture is still digital zero after 8 s
//                (it streams zeros and plays nothing), or its bridge has not started after 15 s. At most twice; once
//                it has worked (or the user chose another interface, or it was unplugged) it is an ordinary device.
//   A device chosen later, or plugged in later, opens at once and is never reopened by the manager (it may take a
//   few seconds to deliver audio; reopening it then only starts it over).
//   lost         the device's lost() (or the bridge's stopped()): the bridge fades its inputs out on its own; the
//                manager takes it out of the BridgeSet, waits two master periods (the master may still be inside it),
//                then closes the PCM and frees the bridge (Retiring). The device's DRIFT is kept as the seed for a
//                re-plug.
//   unwanted     requestStop(): the bridge fades out (Quiet), then the same retirement.
//   events       Connected / Disconnected / Running / OpenFailed for the GUI's popups (nothing switches without a
//                press: the app decides what to want).
//
// The master side is bridge::BridgeSet: a fixed table of bridge pointers the engine's audio thread walks once per period
// (beginPeriod / collectInputs / endPeriod), lock-free; it counts master periods for the retirement grace.
//
// Open: retirement runs on the manager's thread, not a separate nice-10 retire thread (device->stop() of a lost
// device returns at once; a stuck close would hold the manager); inputs of a second interface have no engine slot.
#pragma once

#include "audio/Endpoint.h"
#include "audio/RoutingMatrix.h"
#include "audio/bridge/BridgeSet.h"
#include "audio/bridge/SecondaryBridge.h"
#include "hal/Audio.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace audio
{
enum class DeviceState : std::uint8_t
{
    Absent,
    Present,  // listed, not (yet) opened
    Opening,  // an attempt is due (hold-off)
    Running,
    Lost,     // gone while running: fading out, waiting for the master to let go
    Retiring, // stop requested (unwanted): fading out
};

struct DeviceEvent
{
    enum class Kind : std::uint8_t
    {
        Connected,
        Disconnected,
        Running,
        OpenFailed,
        Restarting, // the watchdog closes the device to open it again (message: why)
    };
    Kind kind = Kind::Connected;
    std::string device;
    std::string message; // OpenFailed / Restarting: the reason; Running: the format opened
};

struct DeviceStatus
{
    std::string id, name;
    DeviceState state = DeviceState::Absent;
    double rate = 0.0;
    int inputs = 0, outputs = 0;
    bridge::BridgeStats bridge; // LATENCY (out includes the device's queue), DRIFT, DROPS
};

struct MasterInfo
{
    double rate = 44100.0;
    int period = 256;
    dsp::AsrcQuality quality = dsp::AsrcQuality::Standard;
};

class DeviceManager
{
public:
    using Clock = std::function<std::int64_t()>; // monotonic ns (injected for tests)

    DeviceManager(hal::AudioSystem& system, bridge::BridgeSet& master, Clock clock);
    ~DeviceManager();

    void setMaster(const MasterInfo& master) { master_ = master; }
    RoutingMatrix& routing() noexcept { return routing_; }
    // The devices to run as secondaries; `current` is the interface whose capture feeds the engine's USB inputs.
    void setWanted(std::vector<std::string> ids, std::string current);
    void setUsbInputMask(std::uint64_t mask); // the USB inputs the project uses (re-routes running bridges)
    void setPolicy(const EndpointPolicy& policy) { policy_ = policy; }

    // One step: reconcile, open, retire. Call every ~100 ms and whenever system.changeHandle() is readable.
    void poll();

    std::vector<DeviceEvent> takeEvents();
    std::vector<DeviceStatus> status() const;
    double storedPpm(const std::string& id) const;

    static constexpr std::int64_t kHoldOffNs = 4'000'000'000;
    static constexpr std::int64_t kMaxHoldOffNs = 64'000'000'000;
    static constexpr std::int64_t kReconcileNs = 2'000'000'000;
    // Start-up only (see above).
    static constexpr std::int64_t kStartupNs = 3'000'000'000;        // settle: from the manager's start
    static constexpr std::int64_t kStartupWindowNs = 10'000'000'000; // a first open later than this is not start-up
    static constexpr std::int64_t kStallNs = 5'000'000'000;          // watchdog floor: max(5 s, 200 * periodNs)
    static constexpr std::int64_t kMaxStallNs = 60'000'000'000;      // watchdog ceiling for very large periods
    static constexpr std::int64_t kSilentNs = 8'000'000'000;         // watchdog: capture still digital zero
    static constexpr std::int64_t kNoStartNs = 15'000'000'000;       // watchdog: the bridge never started
    static constexpr int kMaxRestarts = 2;

    static constexpr std::int64_t stallTimeoutNs(double rate, int periodFrames) noexcept
    {
        if (rate <= 0.0 || periodFrames <= 0)
            return kStallNs;
        const auto periodNs = static_cast<std::int64_t>(static_cast<double>(periodFrames) * 1e9 / rate + 0.5);
        if (periodNs <= 0)
            return kStallNs;
        if (periodNs >= kMaxStallNs / 200)
            return kMaxStallNs;
        const std::int64_t scaled = periodNs * 200;
        return scaled > kStallNs ? scaled : kStallNs;
    }

    static constexpr std::int64_t holdOffNsFor(int restarts) noexcept
    {
        const int shift = restarts <= 1 ? 0 : (restarts - 1 > 4 ? 4 : restarts - 1);
        const std::int64_t backoff = kHoldOffNs << shift;
        return backoff > kMaxHoldOffNs ? kMaxHoldOffNs : backoff;
    }

private:
    struct Entry
    {
        hal::AudioDeviceInfo info;
        DeviceState state = DeviceState::Absent;
        bool present = false;
        std::int64_t lastAttemptNs = 0;
        bool attempted = false;
        double failedRate = 0.0;     // skipped on the next attempt (failed twice in a row)
        double lastFailedRate = 0.0; // the rate of the last failed attempt
        // start-up watchdog
        bool startup = false; // armed: opened as the start-up interface and not yet worked
        std::int64_t openedNs = 0, progressNs = 0;
        std::uint64_t periodsSeen = 0;
        bool worked = false; // streamed, with signal on its inputs and its bridge running
        int restarts = 0;
        std::unique_ptr<bridge::SecondaryBridge> bridge;
        std::unique_ptr<hal::AudioDevice> device; // declared after bridge so device stops/destroys before its callback
        std::uint64_t detachedAt = 0; // master period when it left the BridgeSet
        bool detached = false;
    };

    void reconcile(std::int64_t now);
    void tryOpen(Entry& e, std::int64_t now);
    void failedAt(Entry& e, double rate);
    void watch(Entry& e, std::int64_t now);
    void beginRetire(Entry& e);
    void finishRetire(Entry& e);
    bool wanted(const std::string& id) const;
    bool startupDevice(const std::string& id) const;
    void leaveStartup(Entry& e, const std::string& id);
    bridge::BridgeRoute routeOf(const Entry& e) const;

    hal::AudioSystem& system_;
    bridge::BridgeSet& master_set_;
    Clock clock_;
    MasterInfo master_ {};
    EndpointPolicy policy_ {};
    RoutingMatrix routing_;
    std::vector<std::string> wanted_;
    std::string current_;
    std::uint64_t usbMask_ = 0;
    std::map<std::string, Entry> devices_;
    std::map<std::string, double> ppm_; // DRIFT of each device as last seen (the seed for a re-plug)
    std::vector<DeviceEvent> events_;
    std::uint64_t lastChange_ = ~std::uint64_t {0};
    std::int64_t lastReconcileNs_ = 0;
    bool reconciled_ = false;
    std::int64_t startNs_ = 0;
    bool wantedSet_ = false;
    std::vector<std::string> startup_; // the devices wanted at start (until they worked, were dropped or unplugged)
};
} // namespace audio
