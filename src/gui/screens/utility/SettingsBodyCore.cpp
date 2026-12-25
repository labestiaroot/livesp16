#include "gui/screens/Screens.h"
#include "gui/screens/utility/SettingsBody.h"
#include "gui/screens/utility/SettingsList.h"

#include "base/Limits.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>

namespace gui::screens
{
namespace utility
{
// ---- the remembered focus (UI-009, UID-879), per host and page ------------------------------------------------------
// session memory lives in UiSessionMemory (per UiState).

SettingsBody::SettingsBody(const ScreenSpec& screen, const BodyArgs& a, bool drawSidebar)
    : host_(a.host), page_(screen.id), title_(screen.title), drawSidebar_(drawSidebar)
{
    if (host_ == nullptr)
        return;
    devMode_ = effectiveDevMode();
    if (isChannelMapPage())
        midiMapRack_ = std::clamp(host_->state().activeScene(), 0, base::kRacks - 1);
    rebuildRows();
    makeSyncOptions();
    focus_ = next(-1, 1);
    const auto& remembered = host_->state().sessionMemory.settingsBody;
    if (auto it = remembered.find({host_, page_}); it != remembered.end() && focusable(it->second))
        focus_ = it->second; // BACK from a sub-page lands on the row that opened it (UID-879)
    if (focus_ < 0)
        focus_ = 0;
    scroll();
}

SettingsBody::~SettingsBody()
{
    if (host_ != nullptr)
        host_->state().sessionMemory.settingsBody[{host_, page_}] = focus_;
}

// LeaveGuard: BACK while editing cancels the edit and stays (v1's EditCapture took BACK); HOME / another screen
// cancels it and leaves.
bool SettingsBody::mayLeave(std::string_view target)
{
    if (! editing_)
        return true;
    editCancel();
    return ! target.empty();
}

void SettingsBody::write(const SettingsRow& row, float v)
{
    const auto& b = row.bind;
    switch (b.store)
    {
    case Binding::Store::None:
        return;
    case Binding::Store::Interface: // the app switches the device (an option not connected falls back to INTERNAL)
        host_->command(
            {"audio.selectInterface", std::clamp(static_cast<int>(std::lround(v)), 0, interfaceCount() - 1)});
        rebuildRows(); // the interface's rows follow the choice (after this row)
        return;
    case Binding::Store::Pitch:
    {
        const int last = static_cast<int>(std::size(kPitchOptions)) - 1;
        const int o = std::clamp(static_cast<int>(std::lround(v)), 0, last);
        const float cents = static_cast<float>(kPitchOptions[o] * 100);
        values().set("ribbon.pitchTop", 0, cents);
        values().set("ribbon.pitchBottom", 0, -cents);
        return;
    }
    case Binding::Store::MidiRack:
        midiMapRack_ = std::clamp(static_cast<int>(std::lround(v)), 0, base::kRacks - 1);
        rebuildRows();
        return;
    case Binding::Store::Param:
    {
        const bool rebuildMapMode = (b.key == "midi.in.mapMode" || b.key == "midi.out.mapMode");
        const auto settingId = b.settingId;
        values().set(b.key, b.scope, b.spec->clamp(v));
        bool rebuilt = false;
        if (settingId)
        {
            switch (*settingId)
            {
            case params::SettingId::UiTheme:
                host_->state().dark = true; // PR-D2 D-19: TORAIZ PRO STUDIO dark-only canonical theme
                break;
            case params::SettingId::PlaybackSequenceFollow:
                host_->state().sequenceFollow = v >= 0.5f;
                break;
            case params::SettingId::WaveformStyle:
                host_->state().waveformStyle = v >= 0.5f ? 1 : 0;
                break;
            case params::SettingId::ScrollNames:
                host_->state().scrollNames = v >= 0.5f;
                break;
            case params::SettingId::SystemDeveloperMode:
                host_->state().developerMode = v >= 0.5f;
                devMode_ = host_->state().developerMode;
                rebuildRows();
                rebuilt = true;
                break;
            case params::SettingId::MidiInClock:
            case params::SettingId::MidiInStartStop:
            case params::SettingId::MidiInNoteCc:
            case params::SettingId::MidiInSongPosition:
            case params::SettingId::MidiOutClock:
            case params::SettingId::MidiOutStartStop:
            case params::SettingId::MidiOutNoteCc:
            case params::SettingId::MidiOutSongPosition:
            case params::SettingId::MidiInChannel:
            case params::SettingId::MidiOutChannel:
            case params::SettingId::MidiSyncSource:
            case params::SettingId::MidiSyncPort:
            case params::SettingId::MidiClockLoss:
            case params::SettingId::MidiClockWhileStopped:
            case params::SettingId::MidiOutLatency:
            case params::SettingId::MidiPortIn:
            case params::SettingId::MidiPortMode:
            case params::SettingId::MidiCcResend:
            case params::SettingId::MidiPortOffset:
            case params::SettingId::SettingsLinkStartStop:
            case params::SettingId::PdjlMaster:
            case params::SettingId::PdjlSyncMode:
            case params::SettingId::PdjlAllowAllPlayers:
            case params::SettingId::PdjlLatency:
            case params::SettingId::SyncAudioOffset:
            case params::SettingId::SyncAudioSource:
            case params::SettingId::PadsVelocity:
            case params::SettingId::PadsVelocityCurve:
            case params::SettingId::PadsThreshold:
            case params::SettingId::PadsSensitivity:
            case params::SettingId::PadsModeSelectResponse:
            case params::SettingId::TransportMetronomeMonitor:
            case params::SettingId::TransportMetronomeVolume:
            case params::SettingId::TransportPreCount:
            case params::SettingId::TransportNudgeAmount:
            case params::SettingId::LampsBrightness:
            case params::SettingId::LampsMutedBrightness:
            case params::SettingId::SystemLcdBrightness:
            case params::SettingId::SystemScreenSaver:
            case params::SettingId::SystemAutoStandby:
            case params::SettingId::SceneBpmPolicy:
            case params::SettingId::ProjectResume:
            case params::SettingId::SettingsAutosave:
            case params::SettingId::UiScale:
            case params::SettingId::UiEnvAutoZoom:
            case params::SettingId::UiShowDsp:
            case params::SettingId::TouchPickupMode:
            case params::SettingId::SceneSwitchMode:
            case params::SettingId::ArrangementLoop:
            case params::SettingId::RibbonApplyTo:
            case params::SettingId::RibbonRepeatZones:
            case params::SettingId::RibbonRepeatPriority:
            case params::SettingId::FxRestartLfoOnPlay:
            case params::SettingId::ExtEnabled:
            case params::SettingId::AudioHybrid:
            case params::SettingId::AudioBufferSize:
            case params::SettingId::AudioParityMode:
            case params::SettingId::AudioMasterLimiter:
            case params::SettingId::AudioOutputTrim:
            case params::SettingId::AudioHwLimiter:
            case params::SettingId::LiveInputLatency:
            case params::SettingId::SamplingPreRoll:
            case params::SettingId::AudioStretchBackend:
            case params::SettingId::AudioOutMain:
            case params::SettingId::AudioOutAssign34:
            case params::SettingId::AudioOutAssign56:
            case params::SettingId::AudioOutAssign78:
            case params::SettingId::AudioOutPhones:
            case params::SettingId::AudioOutAfsSend:
            case params::SettingId::AudioInAfsReturn:
            case params::SettingId::RibbonUserBottom:
            case params::SettingId::RibbonUserTop:
            case params::SettingId::BrowseSort:
            case params::SettingId::BrowsePreview:
            case params::SettingId::BrowsePreviewVolume:
            case params::SettingId::BrowsePreviewMonitor:
            case params::SettingId::BrowseLoadTo:
            case params::SettingId::Count_:
                break;
            }
        }
        if (rebuildMapMode && ! rebuilt)
            rebuildRows();
        return;
    }
    case Binding::Store::Choice:
    {
        const auto o = static_cast<std::size_t>(
            std::clamp(static_cast<int>(std::lround(v)), 0, static_cast<int>(b.choices.size()) - 1));
        values().set(b.key, b.scope, static_cast<float>(b.choices[o].value));
        return;
    }
    case Binding::Store::Sync:
    {
        const int option = static_cast<int>(std::lround(v));
        const int port = option > 0 && option < static_cast<int>(syncPorts_.size())
                             ? syncPorts_[static_cast<std::size_t>(option)]
                             : 0;
        const float was = values().get(b.key, 0);
        const float source = port == kSyncAudioIn ? 3.0f : port == kSyncProDjLink ? 2.0f : port > 0 ? 1.0f : 0.0f;
        values().set(b.key, 0, source);
        if (port > 0)
            values().set("midi.syncPort", 0, static_cast<float>(port));
        if ((was > 1.5f || source > 1.5f) && std::lround(was) != std::lround(source))
            rebuildRows(); // PRO DJ LINK's / AUDIO IN's rows follow (after this row)
        return;
    }
    }
}

// Shown only while turning, written on commit (project values: one undo step; AUDIO INTERFACE: one switch).
bool SettingsBody::commitOnly(const SettingsRow& row) noexcept
{
    return row.bind.store == Binding::Store::Interface || row.bind.store == Binding::Store::Pitch ||
           projectStored(row.bind.settingId, row.bind.key);
}

bool SettingsBody::effectiveDevMode() const
{
    if (host_ == nullptr)
        return false;
    if (host_->state().developerMode)
        return true;
    const auto key = params::toString(params::SettingId::SystemDeveloperMode);
    return values().spec(key) != nullptr && values().get(key, 0) >= 0.5f;
}

bool SettingsBody::isChannelMapPage() const noexcept
{
    return page_ == "utility.channelMapIn" || page_ == "utility.channelMapOut";
}

int SettingsBody::currentMidiMapMode() const noexcept
{
    if (host_ == nullptr || ! isChannelMapPage())
        return -1;
    const std::string_view key = page_ == "utility.channelMapIn" ? "midi.in.mapMode" : "midi.out.mapMode";
    if (values().spec(key) == nullptr)
        return 0;
    return values().get(key, 0) >= 0.5f ? 1 : 0;
}

void SettingsBody::triggerScopedMidiReset()
{
    if (host_ == nullptr || ! isChannelMapPage())
        return;
    const bool isOut = page_ == "utility.channelMapOut";
    const bool byRack = currentMidiMapMode() == 1;
    const int rackArg = byRack ? -1 : std::clamp(midiMapRack_, 0, base::kRacks - 1);
    host_->command({"midi.resetChannels", isOut ? 1 : 0, 1, rackArg});
    char msg[48];
    if (byRack)
        std::snprintf(msg, sizeof msg, "MIDI %s RACKS RESET", isOut ? "OUT" : "IN");
    else
        std::snprintf(msg, sizeof msg, "MIDI %s R%02d TRACKS RESET", isOut ? "OUT" : "IN", rackArg + 1);
    host_->showToast(msg);
}

void SettingsBody::rebuildRows()
{
    rows_ = buildRows(page_, host_->values(), view(), devMode_, midiMapRack_);
    drawnMidiMapMode_ = currentMidiMapMode();
    numberRows();
    settings_ = 0;
    if (isCategory(page_))
        for (const auto& r : rows_)
            settings_ += r.kind == SettingsRow::Kind::Header ? 0 : 1;
    if (focus_ < 0 || focus_ >= static_cast<int>(rows_.size()) || ! focusable(focus_))
        focus_ = std::max(0, next(-1, 1));
    scroll();
}

void SettingsBody::refreshForDevMode()
{
    devMode_ = effectiveDevMode();
    rebuildRows();
}

namespace
{
std::unique_ptr<Widget> makeSettingsList(const ScreenSpec& s, const BodyArgs& a)
{
    return std::make_unique<SettingsBody>(s, a, true);
}

constexpr ScreenSpec page(std::string_view id, std::string_view title, std::string_view tab,
                          std::string_view parent = "utility")
{
    return ScreenSpec{.id = id,
                      .title = title,
                      .parent = parent,
                      .body = BodyTemplate::Full,
                      .contextBar = ContextBarKind::Menu,
                      .rail = {},
                      .bodyComponent = "SettingsList",
                      .strip = {tab, {}},
                      .modal = true};
}
} // namespace

std::unique_ptr<Widget> makeSettingsPane(const ScreenSpec& s, const BodyArgs& a, bool drawSidebar)
{
    return std::make_unique<SettingsBody>(s, a, drawSidebar);
}

void forgetUtilityFocus() noexcept
{
    // Nothing process-wide to forget: the remembered focus lives in the session's UiSessionMemory.
    forgetHubFocus();
}
} // namespace utility

void registerUtility(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("SettingsList", &utility::makeSettingsList);
    bodies.add("SettingsHub", &utility::makeSettingsHub);
    screens.add(ScreenSpec{.id = "utility",
                           .title = "UTILITY",
                           .parent = "home",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::Menu,
                           .rail = {},
                           .bodyComponent = "SettingsHub",
                           .strip = {"UTILITY", {}},
                           .modal = true});
    for (const auto& c : utility::kCategories)
        screens.add(utility::page(c.id, c.title, c.title));
    screens.add(utility::page("utility.channelMapIn", "CHANNEL MAPPING (MIDI IN)", "CHANNEL MAPPING", "utility.midi"));
    screens.add(
        utility::page("utility.channelMapOut", "CHANNEL MAPPING (MIDI OUT)", "CHANNEL MAPPING", "utility.midi"));
    screens.add(utility::page("utility.midiPorts", "MIDI PORTS", "MIDI PORTS", "utility.midi"));
    screens.add(utility::page("utility.library", "LIBRARY LOCATIONS", "LIBRARY LOCATIONS", "utility.system"));
}
} // namespace gui::screens
