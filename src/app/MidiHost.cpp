#include "app/MidiHost.h"

#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "base/Log.h"
#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"
#include "engine/midi_rt/MidiStage.h"
#include "hal/Midi.h"
#include "model/Project.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace app
{
namespace
{
using engine::bridge::ControlId;
namespace mrt = engine::midi_rt;

constexpr std::string_view kSlotsPref = "midi.slots"; // the port id each slot had ("-" = none)

int intOf(const SettingsValues& s, std::string_view key, int scope = 0)
{
    return static_cast<int>(std::lround(s.get(key, static_cast<std::uint16_t>(scope))));
}

std::uint32_t bit(int slot) noexcept
{
    return slot >= 0 && slot < MidiHost::kSlots ? 1u << slot : 0u;
}

bool sameRouting(const midi::Routing& a, const midi::Routing& b, const midi::OwnOutput& oa,
                 const midi::OwnOutput& ob) noexcept
{
    return a.unitOut == b.unitOut && a.from == b.from && a.thru == b.thru && a.hardwareThru == b.hardwareThru &&
           oa.clock == ob.clock && oa.startStop == ob.startStop && oa.songPosition == ob.songPosition;
}
} // namespace

bool operator==(const MidiHost::Config& a, const MidiHost::Config& b) noexcept
{
    return a.in == b.in && a.out == b.out && a.inChannel == b.inChannel && a.outChannel == b.outChannel &&
           a.inMapMode == b.inMapMode && a.outMapMode == b.outMapMode && a.inRackChannel == b.inRackChannel &&
           a.outRackChannel == b.outRackChannel && a.inRackTrackChannel == b.inRackTrackChannel &&
           a.outRackTrackChannel == b.outRackTrackChannel && a.syncSource == b.syncSource && a.dinPort == b.dinPort &&
           a.usbPort == b.usbPort && a.clockLoss == b.clockLoss && a.clockWhileStopped == b.clockWhileStopped &&
           sameRouting(a.routing, b.routing, a.own, b.own) && a.portIn == b.portIn && a.offsetNs == b.offsetNs &&
           a.tap == b.tap && a.pdjl == b.pdjl && a.pdjlMaster == b.pdjlMaster && a.pdjlMode == b.pdjlMode &&
           a.pdjlAllowAllPlayers == b.pdjlAllowAllPlayers && a.pdjlLatencyMs == b.pdjlLatencyMs &&
           a.audioSync == b.audioSync && a.audioOffsetMs == b.audioOffsetMs && a.audioSource == b.audioSource &&
           a.outLatencyMs == b.outLatencyMs;
}

MidiHost::MidiHost(hal::MidiSystem& system, EngineHost& engine, const base::threads::ThreadMap& map,
                   SettingsValues& settings, const edit::CommandBus* bus)
    : system_(system), engine_(engine), settings_(settings), bus_(bus)
{
    auto& hub = engine_.engine().midi().hub();
    ports_ = std::make_unique<midi::PortManager>(hub, map);
    pdjl_ = std::make_unique<pdjl::ProDjLinkListener>(hub, map);
    audio_ = std::make_unique<AudioBeatSync>(engine_.engine(), map);
}

MidiHost::~MidiHost()
{
    pdjl_->stop();
    audio_->stop();
    ports_.reset(); // detaches every port: the threads end before the engine's hub goes
}

std::vector<std::string> MidiHost::portNames() const
{
    std::vector<std::string> out;
    for (const auto& s : slots_)
        out.push_back(s ? s->name : std::string{});
    while (! out.empty() && out.back().empty())
        out.pop_back();
    return out;
}

void MidiHost::frame(double nowMs)
{
    const auto change = system_.changeCount();
    if (change != lastChange_ || nowMs - lastScanMs_ >= kRescanMs)
    {
        lastChange_ = change;
        lastScanMs_ = nowMs;
        rescan();
    }
    const auto c = wanted();
    if (! applied_ || ! (*applied_ == c))
        apply(c);
}

void MidiHost::rescan()
{
    const auto list = system_.list();
    const auto listed = [&](const std::string& id)
    { return std::any_of(list.begin(), list.end(), [&](const hal::MidiPortInfo& i) { return i.id == id; }); };
    bool changed = false;
    for (int s = 0; s < kSlots; ++s)
    {
        auto& slot = slots_[static_cast<std::size_t>(s)];
        if (! slot)
            continue;
        auto* port = ports_->port(s);
        if (listed(slot->id) && (port == nullptr || ! port->lost()))
            continue;
        APP_LOG_INFO("midi", "port %d: %s gone", s + 1, slot->name.c_str());
        ports_->detach(s);
        slot.reset();
        changed = true;
    }
    auto remembered = settings_.list(kSlotsPref);
    remembered.resize(kSlots);
    std::uint32_t reserved = 0; // the fixed slots of the ports the system has (the unit's DIN and USB-B)
    for (const auto& info : list)
        reserved |= bit(info.fixedSlot);
    const auto free = [&](int s) { return ! slots_[static_cast<std::size_t>(s)].has_value(); };
    for (const auto& info : list)
    {
        if (! info.input && ! info.output)
            continue;
        if (std::any_of(slots_.begin(), slots_.end(), [&](const auto& s) { return s && s->id == info.id; }))
            continue;
        int slot = -1;
        if (info.fixedSlot >= 0 && info.fixedSlot < kSlots && free(info.fixedSlot))
            slot = info.fixedSlot;
        for (int s = 0; slot < 0 && s < kSlots; ++s)
            if (remembered[static_cast<std::size_t>(s)] == info.id && free(s) && (reserved & bit(s)) == 0)
                slot = s;
        // The lowest free slot that no other listed port remembers or owns.
        for (int s = 0; slot < 0 && s < kSlots; ++s)
        {
            const auto& r = remembered[static_cast<std::size_t>(s)];
            if (free(s) && (reserved & bit(s)) == 0 && (r.empty() || r == "-" || ! listed(r)))
                slot = s;
        }
        for (int s = 0; slot < 0 && s < kSlots; ++s)
            if (free(s) && (reserved & bit(s)) == 0)
                slot = s;
        if (slot < 0)
        {
            APP_LOG_WARN("midi", "%s: no free MIDI port slot", info.name.c_str());
            continue;
        }
        Slot s;
        s.id = info.id;
        s.name = info.name;
        s.input = info.input;
        s.output = info.output;
        s.hardwareThru = info.hardwareThru;
        slots_[static_cast<std::size_t>(slot)] = std::move(s);
        attachSlot(slot);
        changed = true;
    }
    if (changed)
        remember();
}

void MidiHost::attachSlot(int slot)
{
    if (slot < 0 || slot >= kSlots)
        return;
    auto& slotOpt = slots_[static_cast<std::size_t>(slot)];
    if (! slotOpt.has_value())
        return;
    auto& s = *slotOpt;
    s.attached = false;
    auto opened = system_.open(s.id);
    if (! opened)
    {
        APP_LOG_WARN("midi", "%s: %s (%s)", s.name.c_str(), opened.error().message.c_str(),
                     opened.error().detail.c_str());
        return;
    }
    midi::PortOptions o;
    o.input = intOf(settings_, "midi.portIn", slot) != 0;
    o.offsetNs = static_cast<std::int64_t>(intOf(settings_, "midi.portOffset", slot)) * 1'000'000;
    o.tap = (tapped_ >> slot & 1u) != 0;
    if (auto r = ports_->attach(slot, std::move(opened.value()), o); ! r)
    {
        APP_LOG_WARN("midi", "%s: %s (%s)", s.name.c_str(), r.error().message.c_str(), r.error().detail.c_str());
        return;
    }
    s.attached = true;
    APP_LOG_INFO("midi", "port %d: %s%s%s%s", slot + 1, s.name.c_str(), s.input && o.input ? " in" : "",
                 s.output ? " out" : "", o.tap ? " (controller)" : "");
}

void MidiHost::remember()
{
    auto ids = settings_.list(kSlotsPref);
    ids.resize(kSlots);
    for (int s = 0; s < kSlots; ++s)
    {
        auto& id = ids[static_cast<std::size_t>(s)];
        if (const auto& slot = slots_[static_cast<std::size_t>(s)])
            id = slot->id;
        else if (id.empty())
            id = "-"; // a lost port keeps its slot's id
    }
    while (! ids.empty() && ids.back() == "-")
        ids.pop_back();
    settings_.setList(kSlotsPref, ids);
}

MidiHost::Config MidiHost::wanted() const
{
    Config c;
    const model::MidiSettings defaults{};
    const auto& m = bus_ != nullptr ? bus_->project().midi : defaults;
    for (int k = 0; k < 2; ++k)
    {
        const auto& port = k == 0 ? m.input : m.output;
        auto& e = k == 0 ? c.in : c.out;
        e = {port.clock, port.startStop, port.noteCc, port.songPosition};
        (k == 0 ? c.inChannel : c.outChannel) = port.channels;
        (k == 0 ? c.inMapMode : c.outMapMode) = port.mapMode;
        (k == 0 ? c.inRackChannel : c.outRackChannel) = port.rackChannels;
        (k == 0 ? c.inRackTrackChannel : c.outRackTrackChannel) = port.rackTrackChannels;
    }
    // SYNC SOURCE: INTERNAL | MIDI CLOCK on SYNC PORT p | PRO DJ LINK | AUDIO IN.
    const int source = intOf(settings_, "midi.syncSource");
    const int port = std::clamp(intOf(settings_, "midi.syncPort"), 1, kSlots);
    c.pdjl = source == 2;
    c.audioSync = source == 3;
    if (source == 1)
        c.syncSource = static_cast<int>(port == 2 ? mrt::SyncSource::UsbMidi : mrt::SyncSource::DinMidi);
    else
        c.syncSource = static_cast<int>(c.pdjl        ? mrt::SyncSource::ProDjLink
                                        : c.audioSync ? mrt::SyncSource::AudioIn
                                                      : mrt::SyncSource::Internal);
    c.audioOffsetMs = intOf(settings_, "sync.audioOffset");
    c.audioSource = intOf(settings_, "sync.audioSource");
    c.dinPort = port == 2 ? 0 : port - 1; // a further port follows as "DIN"
    c.usbPort = 1;
    c.clockLoss = intOf(settings_, "midi.clockLoss");
    c.clockWhileStopped = intOf(settings_, "midi.clockWhileStopped") != 0;
    c.pdjlMaster = intOf(settings_, "pdjl.master");
    c.pdjlMode = intOf(settings_, "pdjl.syncMode");
    c.pdjlAllowAllPlayers = intOf(settings_, domain::system::kPdjlAllowAllPlayersKey) != 0;
    c.pdjlLatencyMs = std::clamp(intOf(settings_, "pdjl.latency"), 0, 1000);
    c.outLatencyMs = std::clamp(intOf(settings_, "midi.outLatency"), 0, 200);

    // MIDI OUT MODE (A.2): DIN and USB by the manual's table, the further ports carry the unit's output and merge or
    // THRU the DIN (A) or USB (B) input as their PORT MODE says.
    const auto has = [&](int s, bool output)
    {
        const auto& slot = slots_[static_cast<std::size_t>(s)];
        return slot && slot->attached && (output ? slot->output : slot->input);
    };
    std::uint32_t others = 0;
    for (int s = 2; s < kSlots; ++s)
        if (has(s, true))
            others |= bit(s);
    const auto din = static_cast<midi::DinOutMode>(std::clamp(intOf(settings_, "midi.portMode", 0), 0, 4));
    const auto usb = intOf(settings_, "midi.portMode", 1) == 1 ? midi::UsbOutMode::OutMidiIn : midi::UsbOutMode::Out;
    const auto& dinSlot = slots_[0];
    const bool hwThru = dinSlot.has_value() && dinSlot->hardwareThru;
    c.routing = midi::route(din, usb, has(0, true) ? 0 : -1, has(1, true) ? 1 : -1, hwThru, others);
    for (int s = 2; s < kSlots; ++s)
    {
        if ((others & bit(s)) == 0)
            continue;
        const int mode = std::clamp(intOf(settings_, "midi.portMode", s), 0, 4);
        const int from = mode == 1 || mode == 3 ? 0 : 1; // A = DIN IN, B = USB IN
        if (mode != 0)
            c.routing.from[static_cast<std::size_t>(s)] = bit(from);
        if (mode >= 3)
        {
            c.routing.unitOut &= ~bit(s);
            c.routing.thru |= bit(s);
        }
    }
    c.own = {c.out[0], c.out[1], c.out[3]};
    for (int s = 0; s < kSlots; ++s)
    {
        c.portIn[static_cast<std::size_t>(s)] = intOf(settings_, "midi.portIn", s) != 0;
        c.offsetNs[static_cast<std::size_t>(s)] =
            static_cast<std::int64_t>(intOf(settings_, "midi.portOffset", s)) * 1'000'000;
        c.tap[static_cast<std::size_t>(s)] = (tapped_ >> s & 1u) != 0;
    }
    return c;
}

void MidiHost::apply(const Config& c)
{
    auto& b = engine_.bridge();
    const bool all = ! applied_;
    const Config old = applied_.value_or(Config{});
    bool ok = true;
    const auto post = [&](ControlId id, float value, bool flag = false, int a = 0, int x = 0)
    {
        ok = b.control(id, value, flag, a, x) && ok;
        ++posts_;
    };
    for (int k = 0; k < 4; ++k)
    {
        const auto i = static_cast<std::size_t>(k);
        if (all || c.in[i] != old.in[i])
            post(ControlId::MidiInEnable, 0, c.in[i], k);
        if (all || c.out[i] != old.out[i])
            post(ControlId::MidiOutEnable, 0, c.out[i], k);
    }
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto i = static_cast<std::size_t>(t);
        if (all || c.inChannel[i] != old.inChannel[i])
            post(ControlId::MidiInChannel, static_cast<float>(c.inChannel[i]), false, t);
        if (all || c.outChannel[i] != old.outChannel[i])
            post(ControlId::MidiOutChannel, static_cast<float>(c.outChannel[i]), false, t);
    }
    if ((all && c.inMapMode != 0u) || (! all && c.inMapMode != old.inMapMode))
        post(ControlId::MidiInMapMode, static_cast<float>(c.inMapMode));
    if ((all && c.outMapMode != 0u) || (! all && c.outMapMode != old.outMapMode))
        post(ControlId::MidiOutMapMode, static_cast<float>(c.outMapMode));
    for (int r = 0; r < base::kRacks; ++r)
    {
        const auto ri = static_cast<std::size_t>(r);
        if ((all && c.inRackChannel[ri] != model::kDefaultRackChannels[ri]) ||
            (! all && c.inRackChannel[ri] != old.inRackChannel[ri]))
            post(ControlId::MidiInRackChannel, static_cast<float>(c.inRackChannel[ri]), false, r);
        if ((all && c.outRackChannel[ri] != model::kDefaultRackChannels[ri]) ||
            (! all && c.outRackChannel[ri] != old.outRackChannel[ri]))
            post(ControlId::MidiOutRackChannel, static_cast<float>(c.outRackChannel[ri]), false, r);
    }
    // Rack 0 track channels are already synced via MidiInChannel / MidiOutChannel above; sync Racks 1..15 here
    // (plus any explicit rack 0 OFF=0 on OUT which legacy MidiOutChannel clamps to 1).
    for (int r = 0; r < base::kRacks; ++r)
    {
        const auto ri = static_cast<std::size_t>(r);
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto ti = static_cast<std::size_t>(t);
            if (r > 0)
            {
                if ((all && c.inRackTrackChannel[ri][ti] != model::kDefaultRackTrackChannels[ri][ti]) ||
                    (! all && c.inRackTrackChannel[ri][ti] != old.inRackTrackChannel[ri][ti]))
                    post(ControlId::MidiInRackTrackChannel, static_cast<float>(c.inRackTrackChannel[ri][ti]), false, r,
                         t);
                if ((all && c.outRackTrackChannel[ri][ti] != model::kDefaultRackTrackChannels[ri][ti]) ||
                    (! all && c.outRackTrackChannel[ri][ti] != old.outRackTrackChannel[ri][ti]))
                    post(ControlId::MidiOutRackTrackChannel, static_cast<float>(c.outRackTrackChannel[ri][ti]), false,
                         r, t);
            }
            else if (c.outRackTrackChannel[0][ti] == 0u && (all || old.outRackTrackChannel[0][ti] != 0u))
            {
                post(ControlId::MidiOutRackTrackChannel, 0.0f, false, 0, t);
            }
        }
    }
    if (all || c.dinPort != old.dinPort || c.usbPort != old.usbPort)
        post(ControlId::MidiSyncPorts, 0, false, c.dinPort, c.usbPort);
    if (all || c.syncSource != old.syncSource)
        post(ControlId::MidiSyncSource, static_cast<float>(c.syncSource));
    if (all || c.clockLoss != old.clockLoss)
        post(ControlId::MidiClockLoss, static_cast<float>(c.clockLoss));
    if (all || c.clockWhileStopped != old.clockWhileStopped)
        post(ControlId::MidiClockWhileStopped, 0, c.clockWhileStopped);
    if (all || c.outLatencyMs != old.outLatencyMs)
        post(ControlId::MidiOutLatency, static_cast<float>(c.outLatencyMs));
    if (all || c.routing.unitOut != old.routing.unitOut)
        post(ControlId::MidiUnitOutPorts, static_cast<float>(c.routing.unitOut));
    if (all || ! sameRouting(c.routing, old.routing, c.own, old.own))
        ports_->setRouting(c.routing, c.own);
    // IN / CLOCK OFFSET of a port: its threads restart with the new options.
    if (! all)
        for (int s = 0; s < kSlots; ++s)
        {
            const auto i = static_cast<std::size_t>(s);
            if (slots_[i] &&
                (c.portIn[i] != old.portIn[i] || c.offsetNs[i] != old.offsetNs[i] || c.tap[i] != old.tap[i]))
                attachSlot(s);
        }
    // PRO DJ LINK: the listener runs while it is the sync source.
    pdjl_->setMaster(static_cast<pdjl::MasterChoice>(std::clamp(c.pdjlMaster, 0, 4)));
    pdjl_->setMode(static_cast<mrt::BeatGrid::Mode>(std::clamp(c.pdjlMode, 0, 2)));
    pdjl_->setAllowAllPlayers(c.pdjlAllowAllPlayers);
    pdjl_->setLatencyNs(static_cast<std::int64_t>(std::clamp(c.pdjlLatencyMs, 0, 1000)) * 1'000'000);
    if (c.pdjl && ! pdjl_->running() && (all || ! old.pdjl)) // a failed start is tried again when chosen again
    {
        if (auto r = pdjl_->start(); ! r)
            APP_LOG_WARN("sync", "PRO DJ LINK: %s (%s)", r.error().message.c_str(), r.error().detail.c_str());
        else
            APP_LOG_INFO("sync", "PRO DJ LINK: listening");
    }
    else if (! c.pdjl && pdjl_->running())
        pdjl_->stop();
    // AUDIO IN: the beat tracker's thread runs while it is the sync source. AUDIO IN SOURCE is the input tap's, which
    // AUDIO INPUT BPM hears too.
    audio_->setOffsetMs(c.audioOffsetMs);
    engine_.engine().setInputTapSource(c.audioSource);
    if (c.audioSync && ! audio_->running() && (all || ! old.audioSync))
    {
        if (auto r = audio_->start(); ! r)
            APP_LOG_WARN("sync", "AUDIO IN: %s (%s)", r.error().message.c_str(), r.error().detail.c_str());
        else
            APP_LOG_INFO("sync", "AUDIO IN: following the input's beat");
    }
    else if (! c.audioSync && audio_->running())
        audio_->stop();
    // A message the bridge could not take: everything again next frame (the messages are idempotent).
    if (ok)
        applied_ = c;
    else
        applied_.reset();
}

std::string MidiHost::describe() const
{
    std::string out;
    char line[256];
    for (int s = 0; s < kSlots; ++s)
    {
        const auto& slot = slots_[static_cast<std::size_t>(s)];
        if (! slot)
            continue;
        const auto st = ports_->stats(s);
        std::snprintf(line, sizeof line, "%d  %-28s %s%s%s  in %llu  out %llu  late %llu%s\n", s + 1,
                      slot->name.c_str(), slot->id.c_str(), slot->input ? " in" : "", slot->output ? " out" : "",
                      static_cast<unsigned long long>(st.messagesIn), static_cast<unsigned long long>(st.written),
                      static_cast<unsigned long long>(st.late), slot->attached ? "" : "  (not open)");
        out += line;
    }
    if (out.empty())
        out = "no MIDI ports\n";
    if (pdjl_->running())
    {
        std::snprintf(line, sizeof line, "PRO DJ LINK: %llu packets, master %d\n",
                      static_cast<unsigned long long>(pdjl_->packets()), pdjl_->followedMaster());
        out += line;
    }
    if (audio_->running())
    {
        static constexpr const char* kStates[] = {"searching", "locked", "holding"};
        const auto st = audio_->status();
        std::snprintf(line, sizeof line, "AUDIO IN: %s, %.2f BPM%s\n", kStates[static_cast<int>(st.state) % 3],
                      static_cast<double>(st.bpm), st.bar ? ", beat 1 marked" : "");
        out += line;
    }
    return out;
}
} // namespace app
