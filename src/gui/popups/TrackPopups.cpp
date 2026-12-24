// Track popups (v1 ui/screens/trackmenu/TrackMenuScreen.cpp "TRACK TYPE", ui/screens/miditrack/MidiTrackScreen.cpp and
// As1Popups.cpp): the TRACK TYPE ListPopup the context bar's type button opens (UI-225); the MIDI track's SELECT CH
// list and its BANK SELECT / PROG CHANGE SettingPopups; the AS-1 track's BANK SELECT (U1–U5, F1–F5) and PROG CHANGE
// (P01–P99) lists (the manual's 7.1 "Preset switch", A p.40-41). Bank and program are per scene and track (sent on the
// scene switch, MID-050).
//
// v2 differs from v1 on purpose: BANK MSB / LSB / PROG are 0–127 with default 0 and always sent (plan Appendix A.4, as
// the firmware); v1 had −1 = OFF shown "---". The MIDI rows therefore list "000" … "127" and an AS-1 track starts on
// U1 / P01.
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/popups/MidiChannelsView.h"
#include "gui/popups/PluginSelectView.h"
#include "gui/popups/Popups.h"
#include "gui/popups/ScanList.h"
#include "gui/screens/TrackInfo.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/SettingPopup.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

namespace gui::popups
{
namespace
{
using screens::setTrackParam;
using screens::trackParam;

// TRACK TYPE items in the mockup's order, valued by the catalogue's track.type (SAMPLE 0, THRU 1, MIDI 2, AS-1 3,
// PLUGIN 4); the AS-1 item is named as in the manual ("Turn the rotary selector to select [TORAIZ AS-1]", p.40), PLUGIN
// (a CLAP instrument, freesp16 PR #16) last: choosing it switches the type only, SELECT PLUGIN picks the plug-in.
void trackTypes(std::string_view, std::vector<ListItem>& out)
{
    out.push_back({"SAMPLE", {}, {}, 0});
    out.push_back({"THRU", {}, {}, 1});
    out.push_back({"MIDI", {}, {}, 2});
    out.push_back({"TORAIZ AS-1", {}, {}, 3});
    out.push_back({"PLUGIN", {}, {}, 4});
}
constexpr ListSpec kTrackTypeList{
    .id = "track.type", .title = "TRACK TYPE", .source = &trackTypes, .binds = "track.type"};

// ---- the AS-1 preset names (plan Appendix A.4: BANK U1–U5, F1–F5 → CC32 LSB 0–9 with MSB 0; PROG P01–P99 → 0–98)
constexpr int kAs1Banks = 10, kAs1BankMsb = 0, kAs1Programs = 99;
constexpr std::string_view kAs1BankNames[kAs1Banks] = {"U1", "U2", "U3", "U4", "U5", "F1", "F2", "F3", "F4", "F5"};
constexpr int as1BankOf(int msb, int lsb) noexcept
{
    return msb == kAs1BankMsb && lsb >= 0 && lsb < kAs1Banks ? lsb : -1;
}
constexpr int as1ProgramShown(int program) noexcept
{
    return program >= 0 && program < kAs1Programs ? program + 1 : -1;
}

std::string_view as1ProgramText(int shown) noexcept
{
    static const auto table = [] // rt-ok: message thread, built once
    {
        std::array<std::array<char, 4>, kAs1Programs + 1> t{};
        std::snprintf(t[0].data(), 4, "---");
        for (int p = 1; p <= kAs1Programs; ++p)
            std::snprintf(t[static_cast<std::size_t>(p)].data(), 4, "P%02d", p);
        return t;
    }();
    return table[static_cast<std::size_t>(shown >= 1 && shown <= kAs1Programs ? shown : 0)].data();
}

int stored(ScreenHost& h, std::string_view key)
{
    return static_cast<int>(std::lround(trackParam(h, key, h.state().selectedTrack, 0)));
}
void store(ScreenHost& h, std::string_view key, int v)
{
    setTrackParam(h, key, h.state().selectedTrack, static_cast<float>(v));
}

// "BANK SELECT · RACK 01" … per rack (static storage: the popup's title is a view).
std::string_view sceneTitle(bool bank, int scene0)
{
    static const auto titles = [] // rt-ok: message thread, built once
    {
        std::array<std::array<std::string, base::kScenes>, 2> t;
        for (int s = 0; s < base::kScenes; ++s)
        {
            char b[48];
            std::snprintf(b, sizeof b, "BANK SELECT \xC2\xB7 RACK %02d", s + 1);
            t[0][static_cast<std::size_t>(s)] = b;
            std::snprintf(b, sizeof b, "PROG CHANGE \xC2\xB7 RACK %02d", s + 1);
            t[1][static_cast<std::size_t>(s)] = b;
        }
        return t;
    }();
    return titles[bank ? 0 : 1][static_cast<std::size_t>(scene0 & (base::kScenes - 1))];
}

std::unique_ptr<PopupWidget> makeAs1Bank(const PopupSpec&, ScreenHost& h)
{
    ListRequest req;
    req.title = sceneTitle(true, h.state().activeScene());
    for (int b = 0; b < kAs1Banks; ++b)
        req.items.push_back({kAs1BankNames[b], {}, {}, b});
    req.current = as1BankOf(stored(h, "midi.bankMsb"), stored(h, "midi.bankLsb"));
    req.onChoose = [&h](int, const ListItem& it)
    {
        store(h, "midi.bankMsb", kAs1BankMsb);
        store(h, "midi.bankLsb", it.value);
    };
    return std::make_unique<ListPopup>(std::move(req));
}

std::unique_ptr<PopupWidget> makeAs1Program(const PopupSpec&, ScreenHost& h)
{
    ListRequest req;
    req.title = sceneTitle(false, h.state().activeScene());
    for (int p = 1; p <= kAs1Programs; ++p)
        req.items.push_back({as1ProgramText(p), {}, {}, p});
    const int shown = as1ProgramShown(stored(h, "midi.program"));
    req.current = shown > 0 ? shown - 1 : -1;
    req.onChoose = [&h](int, const ListItem& it) { store(h, "midi.program", it.value - 1); };
    return std::make_unique<ListPopup>(std::move(req));
}

// ---- MIDI track
constexpr std::string_view kChannels[] = {"CH.1", "CH.2",  "CH.3",  "CH.4",  "CH.5",  "CH.6",  "CH.7",  "CH.8",
                                          "CH.9", "CH.10", "CH.11", "CH.12", "CH.13", "CH.14", "CH.15", "CH.16"};

std::string_view selectChTitle(int scene0, int track0)
{
    static const auto titles = [] // rt-ok: message thread, built once
    {
        std::array<std::array<std::string, base::kTracks>, base::kScenes> t;
        for (int s = 0; s < base::kScenes; ++s)
            for (int tr = 0; tr < base::kTracks; ++tr)
            {
                char b[40];
                std::snprintf(b, sizeof b, "SELECT CH \xC2\xB7 R%02d T%02d", s + 1, tr + 1);
                t[static_cast<std::size_t>(s)][static_cast<std::size_t>(tr)] = b;
            }
        return t;
    }();
    return titles[static_cast<std::size_t>(scene0 & (base::kScenes - 1))]
                 [static_cast<std::size_t>(track0 & (base::kTracks - 1))];
}

std::unique_ptr<PopupWidget> makeSelectCh(const PopupSpec&, ScreenHost& h)
{
    const int track0 = (h.state().selectedTrack - 1) & (base::kTracks - 1);
    ListRequest req;
    req.title = selectChTitle(h.state().activeScene(), track0);
    for (int c = 0; c < base::kTracks; ++c)
        req.items.push_back({kChannels[c], {}, {}, c + 1});
    // The MIDI OUT channel is a project value per track (UTILITY's CHANNEL MAPPING (MIDI OUT)); default n = track n.
    const auto* view = h.viewAs<MidiChannelsView>("midi.outChannels");
    const int ch = view != nullptr ? view->out[static_cast<std::size_t>(track0)] : track0 + 1;
    req.current = std::clamp(ch, 1, base::kTracks) - 1;
    req.onChoose = [&h, track0](int, const ListItem& it) { h.command({"midi.outChannel", track0, it.value}); };
    return std::make_unique<ListPopup>(std::move(req));
}

// "000" … "127": the rows' values as the reference shows them (UI-293/294).
const std::vector<std::string_view>& byteOptions()
{
    static const auto table = [] // rt-ok: message thread, built once
    {
        static std::array<char[4], 128> text{};
        std::vector<std::string_view> out;
        for (int v = 0; v < 128; ++v)
        {
            std::snprintf(text[static_cast<std::size_t>(v)], 4, "%03d", v);
            out.emplace_back(text[static_cast<std::size_t>(v)]);
        }
        return out;
    }();
    return table;
}

std::unique_ptr<PopupWidget> settingFor(ScreenHost& h, bool bank)
{
    SettingRequest req;
    req.title = sceneTitle(bank, h.state().activeScene());
    static constexpr std::string_view kBank[] = {"midi.bankMsb", "midi.bankLsb"}, kProg[] = {"midi.program"};
    static constexpr std::string_view kBankLabels[] = {"BANK MSB", "BANK LSB"}, kProgLabels[] = {"PROG CHANGE"};
    const std::span<const std::string_view> keys =
        bank ? std::span<const std::string_view>(kBank) : std::span<const std::string_view>(kProg);
    for (std::size_t i = 0; i < keys.size(); ++i)
    {
        SettingRow r;
        r.label = bank ? kBankLabels[i] : kProgLabels[i];
        r.options = byteOptions(); // a long enum: push opens the nested list
        r.current = std::clamp(stored(h, keys[i]), 0, 127);
        req.rows.push_back(std::move(r));
    }
    req.onCommit = [&h, keys](int row, int option, float)
    {
        if (row >= 0 && row < static_cast<int>(keys.size())) // MID-050: sent on the next scene switch
            store(h, keys[static_cast<std::size_t>(row)], option);
    };
    return std::make_unique<SettingPopup>(std::move(req));
}
std::unique_ptr<PopupWidget> makeBankSelect(const PopupSpec&, ScreenHost& h)
{
    return settingFor(h, true);
}
std::unique_ptr<PopupWidget> makeProgChange(const PopupSpec&, ScreenHost& h)
{
    return settingFor(h, false);
}
} // namespace

// ---- PLUGIN track (PR #16's plugin.select): NONE, then the scanned instruments ("name · vendor"); a row while the
// scan runs (the list is built again when it has finished: ScanList) or finds nothing. The labels are owned by the
// request's onChoose (it lives as long as the list).
ListRequest selectPluginList(ScreenHost& h)
{
    const auto* view = h.viewAs<PluginSelectView>("plugin.select");
    auto labels = std::make_shared<std::vector<std::string>>();
    const std::size_t n = view != nullptr ? view->plugins.size() : 0;
    labels->reserve(n + 2);
    for (std::size_t i = 0; i < n; ++i)
    {
        const auto& p = view->plugins[i];
        std::string text(p.name);
        if (! p.vendor.empty())
            text.append(" \xC2\xB7 ").append(p.vendor);
        labels->push_back(std::move(text));
    }
    ListRequest req;
    req.title = "SELECT PLUGIN";
    req.items.push_back({"NONE", {}, {}, -1});
    for (std::size_t i = 0; i < n; ++i)
        req.items.push_back({(*labels)[i], {}, {}, static_cast<int>(i)});
    if (view == nullptr)
        req.items.push_back({"NO PLUG-IN HOST", {}, {}, -2, false});
    else if (view->scanning)
        req.items.push_back({"SCANNING FOR PLUG-INS\xE2\x80\xA6", {}, {}, -2, false});
    else if (n == 0)
    {
        labels->push_back("NO .CLAP PLUG-INS IN " + std::string(view->folder.empty() ? "Plugins/" : view->folder));
        req.items.push_back({labels->back(), {}, {}, -2, false});
    }
    if (view != nullptr)
        req.items.push_back({"RESCAN PLUGINS", {}, {}, -3});
    req.current = view != nullptr && view->current >= 0 ? view->current + 1 : 0;
    const int scene0 = h.state().activeScene();
    const int track0 = (h.state().selectedTrack - 1) & (base::kTracks - 1);
    req.onChoose = [&h, labels, scene0, track0](int, const ListItem& it)
    {
        if (it.value == -3)
        {
            h.command({"plugin.rescan"});
            return;
        }
        if (it.value >= -1)
            h.command({"plugin.select", scene0, track0, it.value});
    };
    return req;
}

std::unique_ptr<PopupWidget> makeSelectPlugin(const PopupSpec&, ScreenHost& h)
{
    const auto scanning = [&h]
    {
        const auto* v = h.viewAs<PluginSelectView>("plugin.select");
        return v != nullptr && v->scanning;
    };
    if (! scanning())
        return std::make_unique<ListPopup>(selectPluginList(h));
    return std::make_unique<ScanList>([&h] { return selectPluginList(h); }, scanning);
}

void registerTrackPopups(PopupRegistry& r)
{
    using K = PopupSpec::Kind;
    r.add({.kind = K::List, .id = "track.type", .title = "TRACK TYPE", .list = &kTrackTypeList});
    r.add({.kind = K::List, .id = "track.midiChannel", .title = "SELECT CH", .create = &makeSelectCh});
    r.add({.kind = K::Setting, .id = "midi.bankSelect", .title = "BANK SELECT", .create = &makeBankSelect});
    r.add({.kind = K::Setting, .id = "midi.progChange", .title = "PROG CHANGE", .create = &makeProgChange});
    r.add({.kind = K::List, .id = "as1.bankSelect", .title = "BANK SELECT", .create = &makeAs1Bank});
    r.add({.kind = K::List, .id = "as1.progChange", .title = "PROG CHANGE", .create = &makeAs1Program});
    r.add({.kind = K::List, .id = "plugin.select", .title = "SELECT PLUGIN", .create = &makeSelectPlugin});
}
} // namespace gui::popups
