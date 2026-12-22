#include "gui/screens/utility/SettingsBody.h"
#include "gui/screens/utility/SettingsList.h"

#include "base/Limits.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace gui::screens::utility
{
namespace
{
SettingsRow valueRow(std::string label, std::string_view binds, ParamSource& values)
{
    SettingsRow r;
    r.kind = SettingsRow::Kind::Value;
    r.label = std::move(label);
    r.bind = resolve(binds, values);
    return r;
}

SettingsRow header(std::string label)
{
    SettingsRow r;
    r.kind = SettingsRow::Kind::Header;
    r.label = std::move(label);
    return r;
}

// midi.syncSource: 0 INTERNAL, 1 MIDI CLOCK, 2 PRO DJ LINK, 3 AUDIO IN (−1: no such setting).
int syncSourceValue(ParamSource& values)
{
    const auto key = params::toString(params::SettingId::MidiSyncSource);
    if (values.spec(key) == nullptr)
        return -1;
    return static_cast<int>(std::lround(values.get(key, 0)));
}

void addSections(std::span<const SectionSpec> sections, std::vector<SettingsRow>& out, ParamSource& values,
                 const UtilityView* view, bool devMode)
{
    for (const auto& s : sections)
    {
        if (s.devOnly && ! devMode)
            continue;
        std::vector<SettingsRow> rows;
        for (const auto& spec : s.rows)
        {
            if (spec.devOnly && ! devMode)
                continue;
            if (spec.info == "needs:keyboard" && view != nullptr && ! view->keyboard)
                continue; // KEYBOARD MAP on a platform without a keyboard (the hardware)
            if (spec.info == "needs:backlight" && (view == nullptr || ! view->backlight))
                continue; // LCD BRIGHTNESS: only where the platform drives the backlight (the unit)
            if (spec.info == "needs:screen" && (view == nullptr || ! (view->backlight || view->standby)))
                continue; // SCREEN SAVER: the unit's (a desktop has its own)
            if (spec.info == "needs:standby" && (view == nullptr || ! view->standby))
                continue; // AUTO STANDBY: only where the platform has a standby (the unit)
            if (spec.info == "needs:touchCalibration" && (view == nullptr || ! view->touchCalibration))
                continue; // TOUCH PANEL CALIBRATION: the unit's touch panel (a desktop pointer needs none)
            if (spec.info == "needs:bootmenu" && (view == nullptr || ! view->bootmenu))
                continue; // EXIT TO BOOTMENU: only when launched from the bootmenu
            if (spec.info == "needs:massStorage" && (view == nullptr || ! view->massStorage))
                continue; // USB MASS STORAGE MODE: only on platforms that support it
            if (spec.info == "needs:analogLoop" && (view == nullptr || view->filter != "ANALOG (filter loop)"))
                continue; // ANALOG INPUT LIMITER: only on hardware with the analog filter loop board
            if (startsWith(spec.info, "audio.usb.") && (view == nullptr || view->interfaceState.empty()))
                continue; // the interface rows: only while an interface is chosen
            if (spec.info == "needs:sync.pdjl" && syncSourceValue(values) != 2)
                continue;
            if (spec.info == "needs:sync.audio" && syncSourceValue(values) != 3)
                continue;
            SettingsRow r;
            r.label = std::string(spec.label);
            r.disabled = spec.disabled;
            r.devStage = spec.devStage;
            switch (spec.kind)
            {
            case RowSpec::Kind::Value:
                r.kind = SettingsRow::Kind::Value;
                r.bind = resolve(spec.binds, values);
                if (spec.info == "needs:sync.link")
                    r.needs = "sync.link";
                else if (spec.info == "needs:midi.port")
                    r.needs = "midi.port";
                break;
            case RowSpec::Kind::Action:
                r.kind = SettingsRow::Kind::Action;
                if (startsWith(spec.opens, "action:"))
                    r.action = std::string(spec.opens.substr(7));
                else
                    r.opens = std::string(spec.opens);
                if (! startsWith(spec.info, "needs:")) // a condition, not a value to show
                    r.info = std::string(spec.info);
                break;
            case RowSpec::Kind::Info:
                r.kind = SettingsRow::Kind::Info;
                r.info = std::string(spec.info);
                break;
            }
            rows.push_back(std::move(r));
        }
        if (rows.empty())
            continue;
        if (! s.title.empty())
            out.push_back(header(std::string(s.title)));
        for (auto& r : rows)
            out.push_back(std::move(r));
    }
}
} // namespace

Binding resolve(std::string_view binds, ParamSource& values)
{
    Binding b;
    if (binds.empty())
        return b;
    if (binds == "settings.midiOutModeDin" || binds == "settings.midiOutModeUsb")
    {
        const bool usb = binds == "settings.midiOutModeUsb";
        b.settingId = params::SettingId::MidiPortMode;
        b.key = std::string(params::toString(params::SettingId::MidiPortMode));
        b.spec = values.spec(b.key);
        if (b.spec == nullptr)
            return b;
        b.store = Binding::Store::Choice;
        b.scope = static_cast<std::uint16_t>(usb ? kUsbPort : 0); // DIN = port 1, USB = port 2
        b.choices = usb ? std::span<const ValueChoice>(kUsbOutModes) : std::span<const ValueChoice>(kDinOutModes);
        return b;
    }
    if (binds == "settings.patternQuantize")
    {
        b.key = "project.patternQuantize";
        b.spec = values.spec(b.key);
        if (b.spec != nullptr)
        {
            b.store = Binding::Store::Choice;
            b.choices = kPatternQuantize;
        }
        return b;
    }
    if (binds == "settings.audioInterface")
    {
        b.store = Binding::Store::Interface;
        return b;
    }
    if (binds == "settings.syncSource")
    {
        b.settingId = params::SettingId::MidiSyncSource;
        b.key = std::string(params::toString(params::SettingId::MidiSyncSource));
        b.spec = values.spec(b.key);
        if (b.spec != nullptr && values.spec(params::toString(params::SettingId::MidiSyncPort)) != nullptr)
            b.store = Binding::Store::Sync;
        return b;
    }
    if (binds == "settings.pitchRange")
    {
        b.key = "ribbon.pitchTop";
        b.spec = values.spec(b.key);
        if (b.spec != nullptr && values.spec("ribbon.pitchBottom") != nullptr)
            b.store = Binding::Store::Pitch;
        return b;
    }
    std::string_view base = binds;
    if (const auto hash = binds.find('#'); hash != std::string_view::npos)
    {
        b.scope = static_cast<std::uint16_t>(std::atoi(std::string(binds.substr(hash + 1)).c_str()));
        base = binds.substr(0, hash);
    }
    b.settingId = params::settingIdFromString(base);
    b.key = std::string(base);
    b.spec = values.spec(base);
    if (b.spec != nullptr)
        b.store = Binding::Store::Param;
    return b; // None: shown disabled
}

// The rows of a page (a category or a sub-page), headers included.
std::vector<SettingsRow> buildRows(std::string_view page, ParamSource& values, const UtilityView* view, bool devMode,
                                   int midiMapRack)
{
    std::vector<SettingsRow> out;
    if (page == "utility.channelMapIn" || page == "utility.channelMapOut")
    {
        const bool in = page == "utility.channelMapIn";
        const std::string_view modeKey = in ? "midi.in.mapMode" : "midi.out.mapMode";
        out.push_back(valueRow("MAPPING MODE", modeKey, values));
        const bool byRack = values.spec(modeKey) != nullptr && values.get(modeKey, 0) >= 0.5f;
        const int rackIdx = std::clamp(midiMapRack, 0, base::kRacks - 1);
        if (byRack)
        {
            const std::string_view rkKey = in ? "midi.in.rackChannel" : "midi.out.rackChannel";
            for (int rIdx = 0; rIdx < base::kRacks; ++rIdx)
            {
                char lbl[24];
                std::snprintf(lbl, sizeof lbl, "RACK %02d", rIdx + 1);
                auto r = valueRow(lbl, rkKey, values);
                r.bind.scope = static_cast<std::uint16_t>(rIdx);
                r.track = rIdx + 1;
                out.push_back(std::move(r));
            }
            SettingsRow reset;
            reset.kind = SettingsRow::Kind::Action;
            reset.label = "RESET";
            reset.action = in ? "midi.resetScopedIn" : "midi.resetScopedOut";
            reset.info = "=RACKS";
            out.push_back(std::move(reset));
        }
        else
        {
            SettingsRow rackSel;
            rackSel.kind = SettingsRow::Kind::Value;
            rackSel.label = "RACK SELECTOR";
            rackSel.bind.store = Binding::Store::MidiRack;
            out.push_back(std::move(rackSel));

            const std::string_view trKey = in ? "midi.in.rackTrackChannel" : "midi.out.rackTrackChannel";
            for (int t = 0; t < base::kTracks; ++t)
            {
                char lbl[24];
                std::snprintf(lbl, sizeof lbl, "TRACK %02d", t + 1);
                auto r = valueRow(lbl, trKey, values);
                r.bind.scope = static_cast<std::uint16_t>(rackIdx * base::kTracks + t);
                r.track = t + 1;
                out.push_back(std::move(r));
            }
            char infoBuf[24];
            std::snprintf(infoBuf, sizeof infoBuf, "=R%02d", rackIdx + 1);
            SettingsRow reset;
            reset.kind = SettingsRow::Kind::Action;
            reset.label = "RESET";
            reset.action = in ? "midi.resetScopedIn" : "midi.resetScopedOut";
            reset.info = infoBuf;
            out.push_back(std::move(reset));
        }
        return out;
    }
    if (page == "utility.midiPorts")
    {
        addSections(midiPortsSections(), out, values, view, devMode);
        const auto ports =
            view != nullptr ? std::span<const std::string>(view->midiPorts) : std::span<const std::string>();
        if (ports.empty())
        {
            SettingsRow r;
            r.kind = SettingsRow::Kind::Info;
            r.label = "NO MIDI PORT";
            r.info = "=connect a MIDI device";
            out.push_back(header("PORTS"));
            out.push_back(std::move(r));
        }
        for (std::size_t p = 0; p < ports.size() && p < static_cast<std::size_t>(kMaxPorts); ++p)
        {
            const auto n = std::to_string(p);
            out.push_back(header(ports[p].empty() ? "PORT " + std::to_string(p + 1) : ports[p]));
            out.push_back(valueRow("IN", "midi.portIn#" + n, values));
            // DIN and USB: MACHINE SETTING's MIDI OUT MODE rows (the manual's values); further ports: every mode.
            out.push_back(valueRow("OUT MODE",
                                   p == 0   ? std::string("settings.midiOutModeDin")
                                   : p == 1 ? std::string("settings.midiOutModeUsb")
                                            : "midi.portMode#" + n,
                                   values));
            out.push_back(valueRow("CLOCK OFFSET", "midi.portOffset#" + n, values));
        }
        return out;
    }
    if (page == "utility.library")
    {
        int n = 0;
        if (view != nullptr)
            for (const auto& l : view->libraryLocations)
            {
                SettingsRow r;
                r.label = n == 0 ? std::string("LIBRARY ROOT")
                                 : (l.label.empty() ? "LOCATION " + std::to_string(n) : l.label);
                r.info = "=" + l.path;
                if (l.removable)
                {
                    r.kind = SettingsRow::Kind::Action;
                    r.action = "library.remove:" + l.path;
                }
                else
                    r.kind = SettingsRow::Kind::Info;
                out.push_back(std::move(r));
                ++n;
            }
        if (n == 0)
        {
            SettingsRow r;
            r.kind = SettingsRow::Kind::Info;
            r.label = "LIBRARY ROOT";
            r.info = "=" + std::string(kDash);
            out.push_back(std::move(r));
        }
        // Extra locations of the preference list that the view did not list (not mounted now).
        if (view != nullptr)
            for (const auto& path : view->savedLocations)
                if (std::none_of(view->libraryLocations.begin(), view->libraryLocations.end(),
                                 [&](const LibraryLocation& l) { return l.path == path; }))
                {
                    SettingsRow r;
                    r.kind = SettingsRow::Kind::Action;
                    r.label = "LOCATION " + std::to_string(n++);
                    r.info = "=" + path;
                    r.action = "library.remove:" + path;
                    out.push_back(std::move(r));
                }
        SettingsRow add;
        add.kind = SettingsRow::Kind::Action;
        add.label = "ADD LOCATION\xE2\x80\xA6";
        add.action = "library.add";
        out.push_back(std::move(add));
        return out;
    }
    if (page == "utility.audioDevice")
        addSections(audioDeviceSections(), out, values, view, devMode);
    else if (page == "utility.outputMap")
        addSections(outputMapSections(), out, values, view, devMode);
    else
        addSections(categorySections(page), out, values, view, devMode);
    return out;
}

std::string_view pageNote(std::string_view page)
{
    if (page == "utility.channelMapIn")
        return "receive ch";
    if (page == "utility.channelMapOut")
        return "send ch";
    if (page == "utility.outputMap")
        return "interface channel pairs";
    return {};
}

std::vector<std::string> rowLabels(std::string_view page, ParamSource& values, const UtilityView* view)
{
    const auto devKey = params::toString(params::SettingId::SystemDeveloperMode);
    const bool devMode = values.spec(devKey) != nullptr && values.get(devKey, 0) >= 0.5f;
    std::vector<std::string> out;
    for (const auto& r : buildRows(page, values, view, devMode))
        if (r.kind != SettingsRow::Kind::Header)
            out.push_back(r.label);
    return out;
}
} // namespace gui::screens::utility
