// The System area's views and commands (app/views/Areas.h): UTILITY and its pages, TOUCH STRIP SETTING; CONTROLLERS
// in app/views/system/Controllers.cpp.
//
//   views     "utility"             version, disk space, the master device, AUDIO INTERFACE's options and the chosen
//                                   interface's rows (app/ExtAudioHost), the MIDI ports (app/MidiHost), the library
//                                   locations (the data root, the removable volumes, the preference library.locations)
//             "audio.inputs"        what THRU SOURCE can take: the master's LINE IN channels, the chosen USB
//                                   interface's name, state and inputs (app/ExtAudioHost; null without it)
//             "utility.touchStrip"  the project's USER sets, SELECT PARAMETER's targets (the strip targets of the
//                                   catalogue), the place the popups are about
//   commands  audio.selectInterface, library.selectLocation / removeLocation, midi.resetChannels,
//             ribbon.selectPlace / assignItem / deleteItem / pitchRange
//
// The values of the pages are the settings layer's (app/SettingsValues, domain/SystemSettings), not served here.
#include "app/EngineHost.h"
#include "app/ExtAudioHost.h"
#include "app/MidiHost.h"
#include "app/PluginHost.h"
#include "app/SettingsValues.h"
#include "app/StripLive.h"
#include "app/TouchCalibrate.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "app/views/system/SystemViews.h"
#include "base/Limits.h"
#include "base/Log.h"
#include "base/os/Time.h"
#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"
#include "engine/fx/FxSlotState.h"
#include "gui/core/UiState.h"
#include "gui/popups/InputSourcesView.h"
#include "gui/screens/touchcal/TouchCalibrationView.h"
#include "gui/screens/touchstrip/TouchStripView.h"
#include "gui/screens/utility/UtilityView.h"
#include "hal/Platform.h"
#include "model/Project.h"
#include "params/Params.h"
#include "plugin/clap/RemoteControls.h"
#include "viewmodel/FeedsView.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

#ifndef APP_VERSION
#define APP_VERSION "?" // set by src/app/CMakeLists.txt from the project's version
#endif

namespace app
{
namespace
{
namespace utility = gui::screens::utility;
namespace touchstrip = gui::screens::touchstrip;
namespace calibration = gui::screens::touchcal;

constexpr std::string_view kLocationsPref = "library.locations";
constexpr std::int64_t kRefreshNs = 250'000'000, kDiskNs = 5'000'000'000, kVolumesNs = 2'000'000'000,
                       kInfoRefreshNs = 1'000'000'000;
constexpr int kMaxRibbonMidiCc = 119;

void readLinuxRamBytes(std::uint64_t& freeOut, std::uint64_t& totalOut) noexcept
{
    freeOut = 0;
    totalOut = 0;
#if defined(__linux__) // lint-ok: read /proc/meminfo on Linux only
    std::FILE* fp = std::fopen("/proc/meminfo", "r");
    if (fp == nullptr)
        return;
    std::uint64_t totalKb = 0;
    std::uint64_t availKb = 0;
    std::uint64_t freeKb = 0;
    bool hasAvail = false;
    char line[128]{};
    while (std::fgets(line, static_cast<int>(sizeof line), fp) != nullptr)
    {
        unsigned long long kb = 0;
        if (std::sscanf(line, "MemTotal: %llu kB", &kb) == 1)
            totalKb = static_cast<std::uint64_t>(kb);
        else if (std::sscanf(line, "MemAvailable: %llu kB", &kb) == 1)
        {
            availKb = static_cast<std::uint64_t>(kb);
            hasAvail = true;
        }
        else if (std::sscanf(line, "MemFree: %llu kB", &kb) == 1)
            freeKb = static_cast<std::uint64_t>(kb);
    }
    std::fclose(fp);
    totalOut = totalKb * 1024ull;
    freeOut = (hasAvail ? availKb : freeKb) * 1024ull;
#endif
}
constexpr int kRelevantFxSlots = engine::fxbank::kInsertUnits + engine::fxbank::kRackUnits +
                                 engine::fxbank::kSendBuses * engine::fxbank::kSendUnits + engine::fxbank::kMasterUnits;

std::uint8_t clapFlags(const plugin::clap::ParamInfo& p) noexcept
{
    std::uint8_t f = 0;
    if ((p.flags & CLAP_PARAM_IS_MODULATABLE) != 0)
        f |= 1u;
    if (p.stepped())
        f |= 2u;
    return f;
}

std::array<int, kRelevantFxSlots> relevantFxSlots(int scene, int track) noexcept
{
    std::array<int, kRelevantFxSlots> slots{};
    std::size_t idx = 0;
    for (int u = 0; u < engine::fxbank::kInsertUnits; ++u)
        slots[idx++] = engine::fxbank::insertSlot(track, u);
    for (int u = 0; u < engine::fxbank::kRackUnits; ++u)
        slots[idx++] = engine::fxbank::rackSlot(scene, u);
    for (int b = 0; b < engine::fxbank::kSendBuses; ++b)
        for (int u = 0; u < engine::fxbank::kSendUnits; ++u)
            slots[idx++] = engine::fxbank::sendBusSlot(b, u);
    for (int u = 0; u < engine::fxbank::kMasterUnits; ++u)
        slots[idx++] = engine::fxbank::masterSlot(u);
    return slots;
}

std::string fxSlotTag(int slot)
{
    if (slot < engine::fxbank::kRackSlotBase)
        return "FX" + std::to_string((slot % engine::fxbank::kInsertUnits) + 1);
    if (slot < engine::fxbank::kSendASlotBase)
        return "RACK " + std::to_string(((slot - engine::fxbank::kRackSlotBase) % engine::fxbank::kRackUnits) + 1);
    if (slot < engine::fxbank::kSendBSlotBase)
        return "SEND A " + std::to_string((slot - engine::fxbank::kSendASlotBase) + 1);
    if (slot < engine::fxbank::kMasterSlotBase)
        return "SEND B " + std::to_string((slot - engine::fxbank::kSendBSlotBase) + 1);
    return "MASTER " + std::to_string((slot - engine::fxbank::kMasterSlotBase) + 1);
}

std::uint8_t paramLayerOf(params::ParamScope scope) noexcept
{
    switch (scope)
    {
    case params::ParamScope::Scene:
        return 1; // Rack
    case params::ParamScope::Project:
        return 2; // Send
    case params::ParamScope::Track:
        break;
    }
    return 0; // Track
}

std::uint8_t fxSlotLayer(int slot) noexcept
{
    if (slot < engine::fxbank::kRackSlotBase)
        return 0; // Track
    if (slot < engine::fxbank::kSendASlotBase)
        return 1; // Rack
    return 2;     // Send A/B & Master
}

std::string rateText(double rate)
{
    char t[32];
    const bool whole = std::fmod(rate, 1000.0) == 0.0; // 48 kHz, not 48.0 kHz
    std::snprintf(t, sizeof t, whole ? "%.0f kHz" : "%.1f kHz", rate / 1000.0);
    return t;
}

std::string stateText(const audio::DeviceStatus& st)
{
    char t[96];
    switch (st.state)
    {
    case audio::DeviceState::Absent:
        return "NOT CONNECTED";
    case audio::DeviceState::Present:
    case audio::DeviceState::Opening:
        return "CONNECTING\xE2\x80\xA6";
    case audio::DeviceState::Running:
        std::snprintf(t, sizeof t, "RUNNING  %s \xC2\xB7 in %d / out %d", rateText(st.rate).c_str(), st.inputs,
                      st.outputs);
        return t;
    case audio::DeviceState::Lost:
        return "DISCONNECTED";
    case audio::DeviceState::Retiring:
        return "STOPPING";
    }
    return {};
}

class SystemArea
{
public:
    explicit SystemArea(AppContext& c) : ctx_(c)
    {
        for (const auto& p : params::catalogue())
            if (p.has(params::kStripTarget))
                targets_.push_back({p.key, p.label, p.group, paramLayerOf(p.scope)});
        // Grouped by module in the catalogue's order of the groups.
        std::vector<std::string_view> order;
        for (const auto& t : targets_)
            if (std::find(order.begin(), order.end(), t.group) == order.end())
                order.push_back(t.group);
        std::stable_sort(targets_.begin(), targets_.end(),
                         [&](const auto& a, const auto& b) {
                             return std::find(order.begin(), order.end(), a.group) <
                                    std::find(order.begin(), order.end(), b.group);
                         });
        rebuildExtraTargetsIfNeeded(currentScene(), currentTrack());
    }

    const utility::UtilityView* utilityView()
    {
        const auto now = base::os::monotonicNs();
        if (now - utilityAt_ < kRefreshNs && utilityAt_ != 0)
            return &utility_;
        utilityAt_ = now;
        auto& v = utility_;
        v.version = APP_VERSION;
        fillAudio(v);
        v.midiPorts = ctx_.midi != nullptr ? ctx_.midi->portNames() : std::vector<std::string>{};
        v.controllers = controllerCount(ctx_);
        v.keyboard = ctx_.platform == nullptr || ctx_.platform->caps().keyboard;
        v.backlight = ctx_.platform != nullptr && ctx_.platform->caps().backlight;
        v.standby = ctx_.platform != nullptr && ctx_.platform->caps().standby;
        v.touchCalibration = ctx_.platform != nullptr && ctx_.platform->caps().touchCalibration;
        v.bootmenu = static_cast<bool>(ctx_.exitToBootmenu);
        v.massStorage = ctx_.platform != nullptr && ctx_.platform->caps().massStorage;
        fillLibrary(v, now);
        v.selectedLocation = selectedLocation_;
        if (! v.addLocation && ctx_.settings != nullptr)
            v.addLocation = [this](std::string_view folder) { addLocation(folder); };
        return &v;
    }

    const viewmodel::SystemInfoTelemetry* systemInfoView()
    {
        systemInfo_.maxVoices = static_cast<std::uint16_t>(base::kGlobalVoices);
        systemInfo_.maxChains = static_cast<std::uint16_t>(base::kMaxActiveTrackChains);
        if (ctx_.engine != nullptr)
        {
            const auto f = ctx_.engine->feed();
            systemInfo_.activeVoices = f.activeVoices;
            systemInfo_.activeChains = f.activeChains;
            systemInfo_.dspLoadPct = std::isfinite(f.dspLoad) ? std::max(0.0f, f.dspLoad * 100.0f) : 0.0f;
        }
        else
        {
            systemInfo_.activeVoices = 0;
            systemInfo_.activeChains = 0;
            systemInfo_.dspLoadPct = 0.0f;
        }
        const auto now = base::os::monotonicNs();
        if (now - infoAt_ >= kInfoRefreshNs)
        {
            infoAt_ = now;
            const auto root = ctx_.platform != nullptr ? ctx_.platform->storage().paths().data : std::string{};
            if (! root.empty())
            {
                std::error_code ec;
                const auto sp = std::filesystem::space(root, ec);
                if (! ec)
                {
                    systemInfo_.internalFreeBytes = static_cast<std::uint64_t>(sp.available);
                    systemInfo_.internalTotalBytes = static_cast<std::uint64_t>(sp.capacity);
                }
                else
                {
                    systemInfo_.internalFreeBytes = 0;
                    systemInfo_.internalTotalBytes = 0;
                }
            }
            else
            {
                systemInfo_.internalFreeBytes = 0;
                systemInfo_.internalTotalBytes = 0;
            }
            if (ctx_.platform != nullptr && now - volumesAt_ >= kVolumesNs)
            {
                volumesAt_ = now;
                volumes_ = ctx_.platform->storage().volumes();
            }
            systemInfo_.usbMounted = false;
            systemInfo_.usbFreeBytes = 0;
            systemInfo_.usbTotalBytes = 0;
            for (const auto& vol : volumes_)
            {
                if (vol.removable && ! vol.mountPoint.empty())
                {
                    std::error_code ec;
                    const auto sp = std::filesystem::space(vol.mountPoint, ec);
                    if (! ec)
                    {
                        systemInfo_.usbMounted = true;
                        systemInfo_.usbFreeBytes = static_cast<std::uint64_t>(sp.available);
                        systemInfo_.usbTotalBytes = static_cast<std::uint64_t>(sp.capacity);
                    }
                    break;
                }
            }
            readLinuxRamBytes(systemInfo_.ramFreeBytes, systemInfo_.ramTotalBytes);
        }
        return &systemInfo_;
    }

    const gui::popups::InputSourcesView* inputsView()
    {
        auto* ext = ctx_.extAudio;
        if (ext == nullptr)
            return nullptr;
        const auto now = base::os::monotonicNs();
        if (now - inputsAt_ < kRefreshNs && inputsAt_ != 0)
            return &inputs_;
        inputsAt_ = now;
        using State = gui::popups::InputSourcesView::State;
        auto& v = inputs_;
        const int lineInputs = std::clamp(ext->master().format.inputChannels, 0, 2);
        const std::string chosen = ext->chosenName();
        State state = chosen.empty() ? State::None : State::NotConnected;
        int usbInputs = 0;
        if (const auto st = chosen.empty() ? std::nullopt : ext->status())
            switch (st->state)
            {
            case audio::DeviceState::Running:
                state = State::Running;
                usbInputs = st->inputs;
                break;
            case audio::DeviceState::Present:
            case audio::DeviceState::Opening:
                state = State::Connecting;
                break;
            default:
                break;
            }
        if (v.lineInputs != lineInputs || v.interfaceName != chosen || v.state != state || v.usbInputs != usbInputs)
        {
            v.lineInputs = lineInputs;
            v.interfaceName = chosen;
            v.state = state;
            v.usbInputs = usbInputs;
            ++v.revision;
        }
        return &v;
    }

    const touchstrip::TouchStripView* stripView()
    {
        const int scene = currentScene();
        const int track = currentTrack();
        rebuildExtraTargetsIfNeeded(scene, track);

        auto& v = strip_;
        for (int s = 0; s < model::kRibbonUserSets; ++s)
            for (int k = 0; k < model::kRibbonItems; ++k)
            {
                auto& place = v.user[static_cast<std::size_t>(s)][static_cast<std::size_t>(k)];
                place = {};
                if (ctx_.bus == nullptr)
                    continue;
                const auto& item =
                    ctx_.bus->project().ribbon.user[static_cast<std::size_t>(s)][static_cast<std::size_t>(k)];
                place.target = item.target;
                place.kind = item.kind;
                place.ccNo = item.ccNo;
                place.channel = item.channel;
                place.flags = item.flags;
                place.scope = item.scope;
                place.clapId = item.clapId;
                place.stepped = (item.flags & 2u) != 0;

                if (item.target.empty())
                    continue;
                if (item.kind == 0)
                {
                    if (const auto* p = params::find(item.target))
                        place.path = std::string(p->group) + " \xE2\x80\xBA " + std::string(p->label);
                }
                else if (item.kind == 1)
                {
                    std::string paramName;
                    if (ctx_.plugins != nullptr && ctx_.plugins->tracks().live(scene, track))
                    {
                        if (const auto* node = ctx_.plugins->tracks().node(scene, track))
                        {
                            if (const auto* p = node->instance().param(item.clapId))
                            {
                                paramName = p->name;
                                place.minValue = p->minValue;
                                place.maxValue = p->maxValue;
                                place.stepped = p->stepped();
                            }
                        }
                    }
                    if (paramName.empty())
                        paramName = "#" + std::to_string(item.clapId);
                    place.path = "PLUGIN \xE2\x80\xBA " + paramName;
                }
                else if (item.kind == 2)
                {
                    std::string paramName;
                    if (ctx_.plugins != nullptr && item.scope < engine::fxbank::kFxSlots &&
                        ctx_.plugins->fx().live(scene, item.scope))
                    {
                        if (const auto* node = ctx_.plugins->fx().node(scene, item.scope))
                        {
                            if (const auto* p = node->instance().param(item.clapId))
                            {
                                paramName = p->name;
                                place.minValue = p->minValue;
                                place.maxValue = p->maxValue;
                                place.stepped = p->stepped();
                            }
                        }
                    }
                    if (paramName.empty())
                        paramName = "#" + std::to_string(item.clapId);
                    place.path = "FX \xE2\x80\xBA " + paramName;
                }
                else if (item.kind == 3)
                {
                    place.path = "MIDI \xE2\x80\xBA CC " + std::to_string(item.ccNo);
                    place.minValue = 0.0;
                    place.maxValue = 127.0;
                    place.stepped = true;
                }
            }
        v.targets = targets_;
        v.extraTargets = extraTargets_;
        v.selectedSet = set_;
        v.selectedPlace = place_;
        v.contact = ctx_.strip != nullptr && ctx_.strip->contact;
        v.position = ctx_.strip != nullptr ? ctx_.strip->position : 0;
        return &v;
    }

    bool command(const gui::UiCommand& c)
    {
        namespace sys = domain::system;
        if (c.id == "audio.selectInterface")
            return ctx_.extAudio != nullptr && ctx_.extAudio->select(c.a) && refresh();
        if (c.id == "library.selectLocation")
        {
            selectedLocation_ = c.a;
            return refresh();
        }
        if (c.id == "library.removeLocation")
            return removeLocation(c.a) && refresh();
        if (c.id == "midi.resetChannels")
            return c.b != 0 ? sys::resetMidiChannels(*ctx_.bus, c.a != 0, c.c)
                            : sys::resetMidiChannels(*ctx_.bus, c.a != 0);
        if (c.id == "ribbon.selectPlace")
        {
            set_ = std::clamp(c.a, 0, model::kRibbonUserSets - 1);
            place_ = std::clamp(c.b, 0, model::kRibbonItems - 1);
            return true;
        }
        if (c.id == "ribbon.assignItem")
            return ctx_.bus != nullptr && c.c >= 0 && c.c < static_cast<int>(targets_.size()) &&
                   sys::assignRibbonItem(*ctx_.bus, c.a, c.b, std::string(targets_[static_cast<std::size_t>(c.c)].key));
        if (c.id == "ribbon.assignExtra")
        {
            if (ctx_.bus == nullptr || c.c < 0 || c.c >= static_cast<int>(extraTargetMeta_.size()))
                return false;
            const auto& meta = extraTargetMeta_[static_cast<std::size_t>(c.c)];
            if (c.a >= 0 && c.a < model::kRibbonUserSets && c.b >= 0 &&
                c.b < sys::ribbonItems(ctx_.bus->project(), c.a))
            {
                const auto& cur =
                    ctx_.bus->project().ribbon.user[static_cast<std::size_t>(c.a)][static_cast<std::size_t>(c.b)];
                if (cur.kind == meta.kind && cur.target == meta.key && cur.clapId == meta.clapId &&
                    cur.scope == meta.scope && cur.ccNo == meta.ccNo && cur.channel == meta.channel &&
                    cur.flags == meta.flags)
                    return false;
            }
            model::RibbonItem spec;
            spec.target = meta.key;
            spec.kind = meta.kind;
            spec.clapId = meta.clapId;
            spec.scope = meta.scope;
            spec.ccNo = meta.ccNo;
            spec.channel = meta.channel;
            spec.flags = meta.flags;
            return sys::assignRibbonItem(*ctx_.bus, c.a, c.b, spec);
        }
        if (c.id == "ribbon.deleteItem")
            return sys::deleteRibbonItem(*ctx_.bus, c.a, c.b);
        if (c.id == "ribbon.pitchRange")
            return sys::setPitchRange(*ctx_.bus, c.a, c.b);
        if (c.id == "touch.calibrationPoint")
        {
            if (c.a < 0 || c.a >= static_cast<int>(touched_.size()))
                return false;
            touched_[static_cast<std::size_t>(c.a)] = {static_cast<float>(c.b), static_cast<float>(c.c)};
            return true;
        }
        if (c.id == "touch.calibrate")
            return calibrate();
        if (c.id == "system.exitBootmenu")
        {
            if (! ctx_.exitToBootmenu)
                return false;
            ctx_.exitToBootmenu();
            return true;
        }
        return false;
    }

private:
    // TOUCH PANEL CALIBRATION: the correction of the three points, on top of the calibration in use.
    bool calibrate()
    {
        auto* touch = ctx_.platform != nullptr ? ctx_.platform->touch() : nullptr;
        const auto current = touch != nullptr ? touch->calibration() : std::nullopt;
        if (! current)
            return false;
        std::array<touchcal::Point, 3> targets{};
        for (std::size_t i = 0; i < targets.size(); ++i)
            targets[i] = {static_cast<float>(calibration::kTargets[i].x),
                          static_cast<float>(calibration::kTargets[i].y)};
        const auto next = touchcal::recalibrate(*current, touched_, targets);
        if (! next)
        {
            APP_LOG_INFO("touch", "calibration refused: the touches are too far from the crosses");
            return false;
        }
        touch->setCalibration(*next);
        APP_LOG_INFO("touch", "calibration: x = %.4f·x + %.4f·y + %.2f, y = %.4f·x + %.4f·y + %.2f",
                     static_cast<double>(next->a), static_cast<double>(next->b), static_cast<double>(next->c),
                     static_cast<double>(next->d), static_cast<double>(next->e), static_cast<double>(next->f));
        return true;
    }

    bool refresh()
    {
        utilityAt_ = 0; // the next view is filled again
        return true;
    }

    void fillAudio(utility::UtilityView& v)
    {
        v.audioDevice.clear();
        v.audioFormat.clear();
        v.inputs.clear();
        v.filter.clear();
        v.interfaces.clear();
        v.interfaceKey.clear();
        v.interfaceState.clear();
        v.interfaceLatency.clear();
        v.interfaceDrift.clear();
        v.interfaceDrops.clear();
        v.interfaceRouting.clear();
        auto* ext = ctx_.extAudio;
        if (ext == nullptr)
            return;
        const auto& m = ext->master();
        v.audioDevice = m.name.empty() ? m.id : m.name + " (" + m.id + ")";
        char t[64];
        std::snprintf(t, sizeof t, "%s \xC2\xB7 %d frames", rateText(m.format.rate).c_str(), m.format.periodFrames);
        v.audioFormat = t;
        const int in = m.format.inputChannels;
        v.inputs = in <= 0 ? "NONE"
                           : (in == 1 ? "LINE IN 1"
                                      : "LINE IN 1\xE2\x80\x93"
                                        "2");
        v.filter = m.analogLoop ? "ANALOG (filter loop)" : "DIGITAL MODEL";
        for (const auto& c : ext->choices())
            v.interfaces.push_back({c.label, c.key, {}, c.connected});
        v.interfaceKey = ext->chosen();
        if (v.interfaceKey.empty())
            return;
        const auto st = ext->status();
        if (! st)
        {
            v.interfaceState = "NOT CONNECTED";
            return;
        }
        v.interfaceState = stateText(*st);
        if (st->state != audio::DeviceState::Running)
            return;
        const auto& b = st->bridge;
        std::snprintf(t, sizeof t, "in %.1f ms \xC2\xB7 out %.1f ms", b.inputLatencyMs, b.outputLatencyMs);
        v.interfaceLatency = t;
        std::snprintf(t, sizeof t, "%+.1f ppm%s", b.ppm, b.pinned ? " (PINNED)" : (b.locked ? "" : " (locking)"));
        v.interfaceDrift = t;
        std::snprintf(t, sizeof t, "%llu", static_cast<unsigned long long>(b.drops + b.playDrops));
        v.interfaceDrops = t;
        v.interfaceRouting = ext->routingText();
    }

    void fillLibrary(utility::UtilityView& v, std::int64_t now)
    {
        namespace fs = std::filesystem;
        const auto root = ctx_.platform != nullptr ? ctx_.platform->storage().paths().data : std::string{};
        if (! root.empty() && now - diskAt_ >= kDiskNs)
        {
            diskAt_ = now;
            std::error_code ec;
            const auto space = fs::space(root, ec);
            v.diskBytes = ec ? -1.0 : static_cast<double>(space.available);
        }
        if (ctx_.platform != nullptr && now - volumesAt_ >= kVolumesNs)
        {
            volumesAt_ = now;
            volumes_ = ctx_.platform->storage().volumes();
        }
        v.libraryLocations.clear();
        if (! root.empty())
            v.libraryLocations.push_back({"LIBRARY ROOT", root, false});
        for (const auto& vol : volumes_)
            if (vol.removable && ! vol.mountPoint.empty())
                v.libraryLocations.push_back({vol.label, vol.mountPoint, false});
        v.savedLocations = ctx_.settings != nullptr ? ctx_.settings->list(kLocationsPref) : std::vector<std::string>{};
        for (const auto& path : v.savedLocations)
        {
            std::error_code ec;
            if (fs::is_directory(path, ec)) // a folder not there now is listed by the page itself (removable)
                v.libraryLocations.push_back({{}, path, true});
        }
    }

    void addLocation(std::string_view folder)
    {
        std::string path(folder);
        while (path.size() > 1 && path.back() == '/')
            path.pop_back();
        auto list = ctx_.settings->list(kLocationsPref);
        if (path.empty() || std::find(list.begin(), list.end(), path) != list.end())
            return;
        list.push_back(path);
        ctx_.settings->setList(kLocationsPref, list);
        refresh();
    }

    bool removeLocation(int index)
    {
        if (ctx_.settings == nullptr)
            return false;
        auto list = ctx_.settings->list(kLocationsPref);
        if (index < 0 || index >= static_cast<int>(list.size()))
            return false;
        list.erase(list.begin() + index);
        ctx_.settings->setList(kLocationsPref, list);
        selectedLocation_ = -1;
        return true;
    }

    struct TargetMeta
    {
        std::string key;
        std::string label;
        std::string group;
        std::uint8_t kind = 0; // 0 = Catalogue, 1 = ClapTrack, 2 = ClapFx, 3 = MidiCc
        std::uint32_t clapId = 0;
        std::uint16_t scope = 0;
        std::uint8_t ccNo = 0;
        std::uint8_t channel = 0;
        std::uint8_t flags = 0;
        std::uint8_t layer = 0;
    };

    struct TargetFingerprint
    {
        int scene = -1;
        int track = -1;
        const void* trackNode = nullptr;
        std::uint32_t trackRestarts = 0;
        std::size_t trackParamCount = 0;
        std::array<const void*, kRelevantFxSlots> fxNodes{};
        std::array<std::uint32_t, kRelevantFxSlots> fxRestarts{};
        std::array<std::size_t, kRelevantFxSlots> fxParamCounts{};
        friend bool operator==(const TargetFingerprint&, const TargetFingerprint&) = default;
    };

    int currentScene() const noexcept
    {
        if (const auto* st = ctx_.state())
            return st->activeScene();
        return ctx_.bus != nullptr ? (ctx_.bus->project().settings.currentScene & (base::kScenes - 1)) : 0;
    }

    int currentTrack() const noexcept
    {
        if (const auto* st = ctx_.state())
            return (st->selectedTrack - 1) & (base::kTracks - 1);
        return 0;
    }

    void rebuildExtraTargetsIfNeeded(int scene, int track)
    {
        const auto slots = relevantFxSlots(scene, track);
        TargetFingerprint fp;
        fp.scene = scene;
        fp.track = track;
        if (ctx_.plugins != nullptr)
        {
            if (ctx_.plugins->tracks().live(scene, track))
            {
                if (const auto* node = ctx_.plugins->tracks().node(scene, track))
                {
                    fp.trackNode = node;
                    fp.trackRestarts = node->instance().restarts();
                    fp.trackParamCount = node->instance().params().size();
                }
            }
            for (std::size_t i = 0; i < slots.size(); ++i)
            {
                const int slot = slots[i];
                if (ctx_.plugins->fx().live(scene, slot))
                {
                    if (const auto* node = ctx_.plugins->fx().node(scene, slot))
                    {
                        fp.fxNodes[i] = node;
                        fp.fxRestarts[i] = node->instance().restarts();
                        fp.fxParamCounts[i] = node->instance().params().size();
                    }
                }
            }
        }
        if (hasExtraTargets_ && fp == extraTargetsFp_)
            return;
        extraTargetsFp_ = fp;
        hasExtraTargets_ = true;

        extraTargetMeta_.clear();

        if (ctx_.plugins != nullptr)
        {
            if (ctx_.plugins->tracks().live(scene, track))
            {
                if (const auto* node = ctx_.plugins->tracks().node(scene, track))
                {
                    for (const auto& p : node->instance().params())
                    {
                        if (p.readOnly() || p.hidden())
                            continue;
                        TargetMeta m;
                        m.key = "clap.track." + std::to_string(p.id);
                        m.label = p.name.empty() ? ("#" + std::to_string(p.id)) : p.name;
                        m.group = "PLUGIN";
                        m.kind = 1;
                        m.clapId = p.id;
                        m.flags = clapFlags(p);
                        m.layer = 0;
                        extraTargetMeta_.push_back(std::move(m));
                    }
                }
            }
            for (const int slot : slots)
            {
                if (! ctx_.plugins->fx().live(scene, slot))
                    continue;
                const auto* node = ctx_.plugins->fx().node(scene, slot);
                if (node == nullptr)
                    continue;
                const std::string tag = fxSlotTag(slot);
                for (const auto& p : node->instance().params())
                {
                    if (p.readOnly() || p.hidden())
                        continue;
                    TargetMeta m;
                    m.key = "clap.fx." + std::to_string(slot) + "." + std::to_string(p.id);
                    m.label = tag + ": " + (p.name.empty() ? ("#" + std::to_string(p.id)) : p.name);
                    m.group = "FX";
                    m.kind = 2;
                    m.clapId = p.id;
                    m.scope = static_cast<std::uint16_t>(slot);
                    m.flags = clapFlags(p);
                    m.layer = fxSlotLayer(slot);
                    extraTargetMeta_.push_back(std::move(m));
                }
            }
        }

        for (int cc = 0; cc <= kMaxRibbonMidiCc; ++cc)
        {
            TargetMeta m;
            m.key = "midi.cc." + std::to_string(cc);
            m.label = "CC " + std::to_string(cc);
            m.group = "MIDI";
            m.kind = 3;
            m.ccNo = static_cast<std::uint8_t>(cc);
            m.channel = 0;
            m.flags = 2u;
            m.layer = 0;
            extraTargetMeta_.push_back(std::move(m));
        }

        extraTargets_.clear();
        extraTargets_.reserve(extraTargetMeta_.size());
        for (const auto& m : extraTargetMeta_)
            extraTargets_.push_back({m.key, m.label, m.group, m.layer});
    }

    AppContext& ctx_;
    utility::UtilityView utility_;
    viewmodel::SystemInfoTelemetry systemInfo_{};
    std::int64_t infoAt_ = -kInfoRefreshNs - 1;
    gui::popups::InputSourcesView inputs_;
    std::int64_t inputsAt_ = 0;
    std::int64_t utilityAt_ = 0, diskAt_ = -kDiskNs - 1, volumesAt_ = -kVolumesNs - 1;
    std::vector<hal::Volume> volumes_;
    int selectedLocation_ = -1;
    touchstrip::TouchStripView strip_;
    std::vector<touchstrip::TouchStripView::Target> targets_;
    std::vector<TargetMeta> extraTargetMeta_;
    std::vector<touchstrip::TouchStripView::Target> extraTargets_;
    TargetFingerprint extraTargetsFp_;
    bool hasExtraTargets_ = false;
    int set_ = 0, place_ = 0;
    std::array<touchcal::Point, 3> touched_{}; // TOUCH PANEL CALIBRATION's touch.calibrationPoint
};
} // namespace

void registerSystemArea(UiRouter& router, AppContext& context)
{
    auto area = std::make_shared<SystemArea>(context);
    router.addView(params::RouteId::Utility, [area] { return static_cast<const void*>(area->utilityView()); });
    router.addView(viewmodel::kSystemInfoView, [area] { return static_cast<const void*>(area->systemInfoView()); });
    router.addView(params::RouteId::UtilityTouchStrip, [area] { return static_cast<const void*>(area->stripView()); });
    router.addView(params::RouteId::AudioInputs, [area] { return static_cast<const void*>(area->inputsView()); });
    const auto cmd = [area](const gui::UiCommand& c) { return area->command(c); };
    for (const char* id : {"audio.selectInterface", "library.selectLocation", "library.removeLocation",
                           "midi.resetChannels", "system.exitBootmenu", "touch.calibrationPoint", "touch.calibrate"})
        router.addCommand(id, cmd);
    router.addCommand("ribbon.", cmd);
    registerControllerPages(router, context);
}
} // namespace app
