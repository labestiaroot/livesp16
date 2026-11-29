#include "app/ExtAudioHost.h"

#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "base/Log.h"
#include "base/os/Time.h"
#include "edit/CommandBus.h"
#include "engine/Topology.h"
#include "hal/Audio.h"
#include "model/InputCodes.h"
#include "model/Project.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace app
{
namespace
{
constexpr std::string_view kInterfacePref = "audio.interface";
constexpr std::string_view kInterfaceNamePref = "audio.interfaceName"; // shown while it is not connected

bool offerable(const hal::AudioDeviceInfo& d, const std::string& masterId)
{
    if (d.id == masterId)
        return false;
    switch (d.kind)
    {
    case hal::AudioDeviceKind::Usb:
    case hal::AudioDeviceKind::System:
    case hal::AudioDeviceKind::Virtual: return d.present;
    case hal::AudioDeviceKind::Internal:
    case hal::AudioDeviceKind::File: return false;
    }
    return false;
}
} // namespace

ExtAudioHost::ExtAudioHost(hal::AudioSystem& system, EngineHost& engine, SettingsValues& settings,
                           const edit::CommandBus* bus, audio::MasterInfo master, std::string masterId,
                           audio::DeviceManager::Clock clock)
    : system_(system), engine_(engine), settings_(settings), bus_(bus), masterId_(std::move(masterId))
{
    if (! clock)
        clock = [] { return base::os::monotonicNs(); };
    manager_ = std::make_unique<audio::DeviceManager>(system_, set_, std::move(clock));
    manager_->setMaster(master);
    engine_.setBridges(&set_);
    // The app always starts on INTERNAL: an interface opened at boot often came up silent (and PLAY did not start).
    // The user chooses it again in UTILITY › AUDIO DEVICE › AUDIO INTERFACE once the app runs.
    if (const auto saved = chosen(); ! saved.empty())
    {
        APP_LOG_INFO("audio", "interface: starting on INTERNAL (was %s; choose it again in AUDIO INTERFACE)",
                     saved.c_str());
        settings_.setText(kInterfacePref, {});
    }
}

ExtAudioHost::~ExtAudioHost()
{
    engine_.setBridges(nullptr); // the master device is stopped by now (Bootstrap), so nobody is inside the set
    manager_.reset();
}

std::string ExtAudioHost::chosen() const
{
    return settings_.text(kInterfacePref);
}

std::string ExtAudioHost::chosenName() const
{
    const auto key = chosen();
    if (key.empty())
        return {};
    for (const auto& d : listed_)
        if (d.id == key)
            return d.name.empty() ? d.id : d.name;
    auto name = settings_.text(kInterfaceNamePref);
    return name.empty() ? key : name;
}

std::vector<ExtAudioHost::Choice> ExtAudioHost::choices()
{
    std::vector<Choice> out;
    const auto saved = chosen();
    bool savedListed = saved.empty();
    for (const auto& d : listed_)
    {
        if (! offerable(d, masterId_))
            continue;
        out.push_back({d.name.empty() ? d.id : d.name, d.id, true});
        savedListed = savedListed || d.id == saved;
    }
    if (! savedListed)
    {
        // Its name as it was when chosen, else the key.
        auto name = settings_.text(kInterfaceNamePref);
        out.push_back({(name.empty() ? saved : name) + " (NOT CONNECTED)", saved, false});
    }
    return out;
}

bool ExtAudioHost::select(int option)
{
    if (option == 0)
    {
        settings_.setText(kInterfacePref, {});
        return true;
    }
    const auto c = choices();
    if (option < 0 || option > static_cast<int>(c.size()))
        return false;
    const auto& choice = c[static_cast<std::size_t>(option - 1)];
    if (choice.connected)
        settings_.setText(kInterfaceNamePref, choice.label);
    settings_.setText(kInterfacePref, choice.key);
    return true;
}

std::optional<audio::DeviceStatus> ExtAudioHost::status() const
{
    const auto key = chosen();
    if (key.empty())
        return std::nullopt;
    for (auto& st : manager_->status())
        if (st.id == key)
            return st;
    return std::nullopt;
}

std::string ExtAudioHost::routingText() const
{
    const auto st = status();
    if (! st || st->state != audio::DeviceState::Running)
        return {};
    static constexpr std::string_view kPortNames[] = {"MAIN", "OUT 3-4", "OUT 5-6", "OUT 7-8", "PHONES", "FILTER"};
    static_assert(std::size(kPortNames) == engine::kPorts);
    std::string out;
    const auto add = [&](std::string part) { out += (out.empty() ? "" : " \xC2\xB7 ") + part; };
    for (int p = 0; p < engine::kPorts; ++p)
        for (const auto& d : manager_->routing().outputsOf(st->id, static_cast<engine::OutPort>(p), st->outputs))
            add(std::string(kPortNames[p]) + " " + std::to_string(d.chL) +
                (d.chR > 0 ? "/" + std::to_string(d.chR) : std::string {}));
    // The USB inputs the project uses, as ranges ("IN 1-2, 5").
    std::string in;
    for (int u = 0; u < audio::kEngineUsbInputs; ++u)
    {
        if ((usbMask_ >> u & 1u) == 0 || (u > 0 && (usbMask_ >> (u - 1) & 1u) != 0))
            continue;
        int last = u;
        while (last + 1 < audio::kEngineUsbInputs && (usbMask_ >> (last + 1) & 1u) != 0)
            ++last;
        in += (in.empty() ? "IN " : ", ") + std::to_string(u + 1) + (last > u ? "-" + std::to_string(last + 1) : "");
    }
    if (! in.empty())
        add(in);
    return out.empty() ? std::string("NONE") : out;
}

std::uint64_t ExtAudioHost::usbInputsOf(int inputCode) noexcept
{
    std::uint64_t mask = 0;
    const auto c = model::input::decode(inputCode);
    for (int u = c.usb ? c.usbFirst : 1; c.usb && u <= c.usbLast; ++u)
        mask |= std::uint64_t {1} << (u - 1);
    return mask;
}

std::uint64_t ExtAudioHost::usbInputsOf(const model::Project& p) noexcept
{
    std::uint64_t mask = 0;
    for (const auto& scene : p.scenes)
        for (const auto& t : scene.tracks)
            if (t.type == model::TrackType::Thru)
                mask |= usbInputsOf(t.inputSource);
    return mask;
}

void ExtAudioHost::frame(double nowMs)
{
    const auto change = system_.changeCount();
    if (change != lastChange_ || nowMs - listedMs_ >= audio::DeviceManager::kReconcileNs / 1e6)
    {
        listed_ = system_.list();
        listedMs_ = nowMs;
    }
    if (const auto key = chosen(); key != wanted_)
    {
        wanted_ = key;
        manager_->setWanted(key.empty() ? std::vector<std::string> {} : std::vector<std::string> {key}, key);
        APP_LOG_INFO("audio", "interface: %s", key.empty() ? "INTERNAL" : key.c_str());
    }
    // The THRU tracks', the sampler's SOURCE (extra_) and AUDIO IN SOURCE (the input tap: AUDIO INPUT BPM, AUDIO IN).
    const auto tapSource = static_cast<int>(std::lround(settings_.get("sync.audioSource", 0)));
    usbMask_ = (bus_ != nullptr ? usbInputsOf(bus_->project()) : 0) | extra_ | usbInputsOf(tapSource);
    manager_->setUsbInputMask(usbMask_);
    if (change == lastChange_ && nowMs - lastPollMs_ < kPollMs)
        return;
    lastChange_ = change;
    lastPollMs_ = nowMs;
    manager_->poll();
    for (const auto& e : manager_->takeEvents())
    {
        std::string text;
        switch (e.kind)
        {
        case audio::DeviceEvent::Kind::Connected: text = "Connected: " + e.device; break;
        case audio::DeviceEvent::Kind::Disconnected: text = "Disconnected: " + e.device; break;
        case audio::DeviceEvent::Kind::Running: text = "Running: " + e.device; break;
        case audio::DeviceEvent::Kind::OpenFailed: text = "Could not open " + e.device + ": " + e.message; break;
        case audio::DeviceEvent::Kind::Restarting: text = "Reopening " + e.device + ": " + e.message; break;
        }
        if (e.kind == audio::DeviceEvent::Kind::Running && ! e.message.empty())
            APP_LOG_INFO("audio", "%s (%s)", text.c_str(), e.message.c_str());
        else
            APP_LOG_INFO("audio", "%s", text.c_str());
        // Only the chosen interface concerns the user (the others are merely listed); a reopen ends in Running.
        if (notice_ && e.device == wanted_ && e.kind != audio::DeviceEvent::Kind::Restarting)
            notice_(text);
    }
}
} // namespace app
