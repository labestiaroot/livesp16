#include "audio/DeviceManager.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <thread>

namespace audio
{
DeviceManager::DeviceManager(hal::AudioSystem& system, bridge::BridgeSet& master, Clock clock)
    : system_(system), master_set_(master), clock_(std::move(clock))
{
    startNs_ = clock_();
}

DeviceManager::~DeviceManager()
{
    bool hadBridge = false;
    std::uint64_t maxDetachedAt = 0;
    for (auto& [id, e] : devices_)
    {
        if (e.bridge != nullptr)
        {
            hadBridge = true;
            master_set_.detach(e.bridge.get());
            if (e.detached)
                maxDetachedAt = std::max(maxDetachedAt, e.detachedAt);
        }
    }
    if (hadBridge)
        maxDetachedAt = std::max(maxDetachedAt, master_set_.masterPeriods());

    for (auto& [id, e] : devices_)
    {
        if (e.device != nullptr)
        {
            e.device->stop();
            e.device.reset();
        }
    }

    if (hadBridge)
    {
        const std::uint64_t target = maxDetachedAt + 2;
        if (master_set_.masterPeriods() < target && master_set_.isMasterActive())
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
            int spins = 0;
            while (master_set_.masterPeriods() < target)
            {
                if (! master_set_.isMasterActive() && master_set_.masterPeriods() > maxDetachedAt)
                    break;
                if (std::chrono::steady_clock::now() >= deadline)
                    break;
                if (++spins < 64)
                    std::this_thread::yield();
                else
                    std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
        }
    }

    const std::uint64_t finalPeriods = master_set_.masterPeriods();
    for (auto& [id, e] : devices_)
    {
        if (e.bridge != nullptr)
        {
            e.bridge->collectRetired(finalPeriods);
            e.bridge.reset();
        }
    }
}

void DeviceManager::setWanted(std::vector<std::string> ids, std::string current)
{
    // The first call names the start-up devices; any other choice afterwards is the user's: no start-up handling.
    if (! wantedSet_)
        startup_ = ids;
    else if (ids != wanted_)
    {
        startup_.clear();
        for (auto& [id, e] : devices_)
            e.startup = false;
    }
    wantedSet_ = true;
    wanted_ = std::move(ids);
    const bool currentChanged = current != current_;
    current_ = std::move(current);
    if (currentChanged)
        for (auto& [id, e] : devices_)
            if (e.bridge != nullptr && e.state == DeviceState::Running)
                e.bridge->setRoute(routeOf(e));
}

void DeviceManager::setUsbInputMask(std::uint64_t mask)
{
    if (mask == usbMask_)
        return;
    usbMask_ = mask;
    for (auto& [id, e] : devices_)
        if (e.bridge != nullptr && e.state == DeviceState::Running)
            e.bridge->setRoute(routeOf(e));
}

bool DeviceManager::wanted(const std::string& id) const
{
    return std::find(wanted_.begin(), wanted_.end(), id) != wanted_.end();
}

bool DeviceManager::startupDevice(const std::string& id) const
{
    return std::find(startup_.begin(), startup_.end(), id) != startup_.end();
}

void DeviceManager::leaveStartup(Entry& e, const std::string& id)
{
    e.startup = false;
    std::erase(startup_, id);
}

bridge::BridgeRoute DeviceManager::routeOf(const Entry& e) const
{
    const auto& f = e.device->format();
    return routing_.routeFor(e.info.id, e.info.id == current_, usbMask_, f.inputChannels, f.outputChannels);
}

void DeviceManager::reconcile(std::int64_t now)
{
    lastReconcileNs_ = now;
    reconciled_ = true;
    auto listed = system_.list();
    for (auto& [id, e] : devices_)
        e.present = false;
    for (auto& info : listed)
    {
        if (info.kind != hal::AudioDeviceKind::Usb || ! info.present)
            continue;
        auto& e = devices_[info.id];
        const bool was = e.state != DeviceState::Absent;
        e.info = std::move(info);
        e.present = true;
        if (! was)
        {
            e.state = DeviceState::Present;
            e.failedRate = e.lastFailedRate = 0.0;
            e.restarts = 0;
            events_.push_back({DeviceEvent::Kind::Connected, e.info.id, {}});
        }
    }
    for (auto& [id, e] : devices_)
        if (! e.present && (e.state == DeviceState::Present || e.state == DeviceState::Opening))
        {
            leaveStartup(e, id); // plugged in again later: an ordinary device
            e.state = DeviceState::Absent;
            events_.push_back({DeviceEvent::Kind::Disconnected, id, {}});
        }
}

void DeviceManager::tryOpen(Entry& e, std::int64_t now)
{
    if (e.attempted && now - e.lastAttemptNs < holdOffNsFor(e.restarts))
        return; // exponential hold-off (4 s base, doubled per restart, capped at kMaxHoldOffNs)
    e.state = DeviceState::Opening;
    e.attempted = true;
    e.lastAttemptNs = now;
    EndpointPolicy p = policy_;
    p.excludeRate = e.failedRate;
    auto endpoint = chooseEndpoint(e.info, p);
    if (! endpoint && e.failedRate > 0.0) // every other rate is gone too: try the failed one again
        endpoint = chooseEndpoint(e.info, policy_);
    if (! endpoint)
    {
        events_.push_back({DeviceEvent::Kind::OpenFailed, e.info.id, "The device offers no usable sample rate"});
        e.state = DeviceState::Present;
        return;
    }
    auto opened = system_.open(endpoint->request);
    if (! opened)
    {
        failedAt(e, endpoint->request.rate);
        events_.push_back({DeviceEvent::Kind::OpenFailed, e.info.id,
                           opened.error().message + " (" + opened.error().detail + ")"});
        e.state = DeviceState::Present;
        return;
    }
    e.device = std::move(opened.value());
    const auto& f = e.device->format();
    bridge::BridgeConfig cfg;
    cfg.masterRate = master_.rate;
    cfg.masterPeriod = master_.period;
    cfg.deviceRate = f.rate;
    cfg.devicePeriod = f.periodFrames;
    cfg.deviceInputs = f.inputChannels;
    cfg.deviceOutputs = f.outputChannels;
    cfg.quality = master_.quality;
    if (const auto s = ppm_.find(e.info.id); s != ppm_.end())
    {
        cfg.seeded = true;
        cfg.seedPpm = s->second;
    }
    e.bridge = std::make_unique<bridge::SecondaryBridge>();
    e.bridge->prepare(cfg);
    e.bridge->setRoute(routeOf(e));
    if (auto started = e.device->start(*e.bridge); ! started)
    {
        failedAt(e, endpoint->request.rate);
        events_.push_back({DeviceEvent::Kind::OpenFailed, e.info.id, started.error().message});
        e.device.reset();
        e.bridge.reset();
        e.state = DeviceState::Present;
        return;
    }
    if (! master_set_.attach(e.bridge.get()))
    {
        e.device->stop();
        e.device.reset();
        e.bridge.reset();
        events_.push_back({DeviceEvent::Kind::OpenFailed, e.info.id, "Too many audio interfaces"});
        e.state = DeviceState::Present;
        return;
    }
    e.failedRate = e.lastFailedRate = 0.0;
    e.detached = false;
    e.state = DeviceState::Running;
    e.openedNs = e.progressNs = now;
    e.periodsSeen = 0;
    e.worked = false;
    if (! e.startup) // a reopen keeps it armed
        e.startup = startupDevice(e.info.id) && now - startNs_ <= kStartupWindowNs;
    char text[96];
    std::snprintf(text, sizeof text, "%.0f Hz, %d x %d frames, in %d, out %d", f.rate, f.periodFrames, f.periods,
                  f.inputChannels, f.outputChannels);
    events_.push_back({DeviceEvent::Kind::Running, e.info.id, text});
}

void DeviceManager::failedAt(Entry& e, double rate)
{
    // The rate is skipped next time. At start-up only after twice in a row: once, the device may not have been ready.
    e.failedRate = ! startupDevice(e.info.id) || rate == e.lastFailedRate ? rate : 0.0;
    e.lastFailedRate = rate;
}

void DeviceManager::watch(Entry& e, std::int64_t now)
{
    const auto st = e.bridge->stats();
    if (st.devicePeriods != e.periodsSeen)
    {
        e.periodsSeen = st.devicePeriods;
        e.progressNs = now;
    }
    const auto& fmt = e.device->format();
    const bool capture = fmt.inputChannels > 0;
    if (! e.worked && e.periodsSeen > 0 && (! capture || (st.heardSignal && st.state == bridge::BridgeState::Running)))
        e.worked = true;
    if (! e.startup)
        return;
    if (e.worked || e.restarts >= kMaxRestarts)
    {
        leaveStartup(e, e.info.id); // from now on an ordinary device
        return;
    }
    const std::int64_t stallNs = stallTimeoutNs(fmt.rate, fmt.periodFrames);
    const char* why = nullptr;
    if (now - e.progressNs > stallNs)
        why = "the device does not stream";
    else if (capture && ! st.heardSignal && now - e.openedNs > kSilentNs)
        why = "its inputs deliver nothing";
    else if (now - e.openedNs > kNoStartNs)
        why = "it did not start";
    if (why == nullptr)
        return;
    ++e.restarts;
    events_.push_back({DeviceEvent::Kind::Restarting, e.info.id, why});
    e.bridge->requestStop();
    e.state = DeviceState::Retiring;
}

void DeviceManager::beginRetire(Entry& e)
{
    if (e.bridge == nullptr || e.detached)
        return;
    if (e.worked) // the seed of a re-plug: only from a bridge that ran
        ppm_[e.info.id] = e.bridge->stats().ppm;
    master_set_.detach(e.bridge.get());
    e.detached = true;
    e.detachedAt = master_set_.masterPeriods();
}

void DeviceManager::finishRetire(Entry& e)
{
    if (e.device != nullptr)
        e.device->stop(); // a lost device's thread has already left; otherwise this joins it
    e.device.reset();
    e.bridge.reset();
    e.detached = false;
    e.state = e.present ? DeviceState::Present : DeviceState::Absent;
}

void DeviceManager::poll()
{
    const std::int64_t now = clock_();
    const auto change = system_.changeCount();
    if (! reconciled_ || change != lastChange_ || now - lastReconcileNs_ >= kReconcileNs)
    {
        lastChange_ = change;
        reconcile(now);
    }
    for (auto& [id, e] : devices_)
    {
        switch (e.state)
        {
            case DeviceState::Absent: break;
            case DeviceState::Present:
            case DeviceState::Opening:
                // Start-up settle: the interface chosen at start not while the app (and a bus-powered interface)
                // still starts; any other at once.
                if (e.present && wanted(id) && (! startupDevice(id) || now - startNs_ >= kStartupNs))
                    tryOpen(e, now);
                break;
            case DeviceState::Running:
                if (e.device->lost() || e.bridge->lost() || ! e.present)
                {
                    leaveStartup(e, id);
                    e.bridge->markLost();
                    e.state = DeviceState::Lost;
                    e.lastAttemptNs = now; // a re-plug waits out the hold-off too
                    events_.push_back({DeviceEvent::Kind::Disconnected, id, {}});
                }
                else if (! wanted(id))
                {
                    e.bridge->requestStop();
                    e.state = DeviceState::Retiring;
                }
                else
                    watch(e, now);
                break;
            case DeviceState::Lost:
            case DeviceState::Retiring:
            {
                // Out of the master's set once faded (Lost: inputs absent; stop: Quiet), then two periods of grace.
                if (! e.detached && e.bridge->stats().faded)
                    beginRetire(e);
                if (e.detached && master_set_.masterPeriods() >= e.detachedAt + 2)
                    finishRetire(e);
                break;
            }
        }
    }
    // W3: drain every managed bridge's retired routes (ObjectSwap<BridgeRoute> retire ring) on this message
    // thread, so routing snapshots swapped out by the master are freed after the grace period and the ring never
    // fills (a full ring would block route updates and leak every retired snapshot until teardown).
    const std::uint64_t masterPeriods = master_set_.masterPeriods();
    for (auto& [id, e] : devices_)
        if (e.bridge != nullptr)
            e.bridge->collectRetired(masterPeriods);
}

std::vector<DeviceEvent> DeviceManager::takeEvents()
{
    std::vector<DeviceEvent> out;
    out.swap(events_);
    return out;
}

std::vector<DeviceStatus> DeviceManager::status() const
{
    std::vector<DeviceStatus> out;
    for (const auto& [id, e] : devices_)
    {
        if (e.state == DeviceState::Absent)
            continue;
        DeviceStatus s;
        s.id = id;
        s.name = e.info.name;
        s.state = e.state;
        if (e.device != nullptr)
        {
            const auto& f = e.device->format();
            s.rate = f.rate;
            s.inputs = f.inputChannels;
            s.outputs = f.outputChannels;
        }
        if (e.bridge != nullptr)
        {
            s.bridge = e.bridge->stats();
            if (e.device != nullptr && s.rate > 0.0) // LATENCY out adds the device's own queue
            {
                const auto& f = e.device->format();
                s.bridge.outputLatencyMs += 1000.0 * f.periodFrames * f.periods / s.rate;
            }
        }
        out.push_back(std::move(s));
    }
    return out;
}

double DeviceManager::storedPpm(const std::string& id) const
{
    const auto s = ppm_.find(id);
    return s != ppm_.end() ? s->second : 0.0;
}
} // namespace audio
