#include "domain/SystemSettings.h"

#include "base/Limits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/Project.h"
#include "params/Params.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace domain::system
{
namespace
{
using edit::Command;
using edit::CommandKind;
using edit::Structure;

model::MidiPortSettings& portOf(model::Project& p, bool output) noexcept
{
    return output ? p.midi.output : p.midi.input;
}
const model::MidiPortSettings& portOf(const model::Project& p, bool output) noexcept
{
    return output ? p.midi.output : p.midi.input;
}

int trackOf(int track) noexcept
{
    return std::clamp(track, 0, base::kTracks - 1);
}

int rackOf(int rack) noexcept
{
    return std::clamp(rack, 0, base::kRacks - 1);
}

int clampMidi(const MidiTarget& t, int v) noexcept
{
    switch (t.field)
    {
    case MidiField::Channel:
        return std::clamp(v, t.output ? 1 : 0, base::kMidiChannels);
    case MidiField::RackChannel:
    case MidiField::RackTrackChannel:
        return std::clamp(v, 0, base::kMidiChannels);
    case MidiField::MapMode:
    case MidiField::Clock:
    case MidiField::StartStop:
    case MidiField::NoteCc:
    case MidiField::SongPosition:
        return v != 0 ? 1 : 0;
    }
    return 0;
}

void writeMidi(model::Project& p, const MidiTarget& t, int v) noexcept
{
    auto& port = portOf(p, t.output);
    switch (t.field)
    {
    case MidiField::Clock:
        port.clock = v != 0;
        break;
    case MidiField::StartStop:
        port.startStop = v != 0;
        break;
    case MidiField::NoteCc:
        port.noteCc = v != 0;
        break;
    case MidiField::SongPosition:
        port.songPosition = v != 0;
        break;
    case MidiField::Channel:
    {
        const auto ti = static_cast<std::size_t>(trackOf(t.track));
        port.channels[ti] = v;
        port.rackTrackChannels[0][ti] = static_cast<std::uint8_t>(v);
        break;
    }
    case MidiField::MapMode:
        port.mapMode = static_cast<std::uint8_t>(v != 0 ? 1 : 0);
        break;
    case MidiField::RackChannel:
        port.rackChannels[static_cast<std::size_t>(rackOf(t.rack))] = static_cast<std::uint8_t>(v);
        break;
    case MidiField::RackTrackChannel:
    {
        const auto ri = static_cast<std::size_t>(rackOf(t.rack));
        const auto ti = static_cast<std::size_t>(trackOf(t.track));
        port.rackTrackChannels[ri][ti] = static_cast<std::uint8_t>(v);
        if (ri == 0u)
            port.channels[ti] = v;
        break;
    }
    }
}

edit::StructuralChange midiChange() noexcept
{
    return {Structure::MidiSettings, base::Scope::project(), {}};
}
edit::StructuralChange ribbonChange() noexcept
{
    return {Structure::Ribbon, base::Scope::project(), {}};
}

// The domain commands' undo labels. Merging is dispatched on the kind (edit/Command.h), and every command here is of
// kind Other: a command is recognised by the address of its label (these literals, owned by this file).
constexpr std::string_view kMidiChannelLabel = "MIDI CHANNEL", kMidiSettingLabel = "MIDI SETTING";
constexpr std::string_view kTopLabel = "TOP VALUE", kBottomLabel = "BOTTOM VALUE";
bool labelled(const Command& c, std::string_view a, std::string_view b) noexcept
{
    return c.kind() == CommandKind::Other && (c.label().data() == a.data() || c.label().data() == b.data());
}

// One MIDI switch or channel of the project (coalescing on the same target).
class SetMidi final : public Command
{
public:
    SetMidi(MidiTarget t, int value) noexcept : Command(CommandKind::Other), t_(t), value_(value) {}
    std::string_view label() const override
    {
        const bool isChan = t_.field == MidiField::Channel || t_.field == MidiField::RackChannel ||
                            t_.field == MidiField::RackTrackChannel;
        return isChan ? kMidiChannelLabel : kMidiSettingLabel;
    }
    void apply(model::Project& p) override { writeMidi(p, t_, value_); }
    std::unique_ptr<Command> inverse(const model::Project& before) const override
    {
        return std::make_unique<SetMidi>(t_, midiValue(before, t_));
    }
    bool absorbs(const Command& newer) const override
    {
        if (! labelled(newer, kMidiChannelLabel, kMidiSettingLabel))
            return false;
        const auto* o = static_cast<const SetMidi*>(&newer);
        if (o->t_.output != t_.output || o->t_.field != t_.field)
            return false;
        if (t_.field == MidiField::Channel)
            return trackOf(o->t_.track) == trackOf(t_.track);
        if (t_.field == MidiField::RackChannel)
            return rackOf(o->t_.rack) == rackOf(t_.rack);
        if (t_.field == MidiField::RackTrackChannel)
            return rackOf(o->t_.rack) == rackOf(t_.rack) && trackOf(o->t_.track) == trackOf(t_.track);
        return true;
    }
    void collectChanges(edit::ChangeSet& c) const override { c.add(midiChange()); }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    MidiTarget t_;
    int value_;
};

// BOTTOM / TOP VALUE of a ribbon place (coalescing on the same place and end).
class SetRibbonRange final : public Command
{
public:
    SetRibbonRange(int set, int place, bool top, double value) noexcept
        : Command(CommandKind::Other), set_(set), place_(place), top_(top), value_(value)
    {
    }
    std::string_view label() const override { return top_ ? kTopLabel : kBottomLabel; }
    void apply(model::Project& p) override
    {
        auto& item = p.ribbon.user[static_cast<std::size_t>(set_)][static_cast<std::size_t>(place_)];
        (top_ ? item.top : item.bottom) = value_;
    }
    std::unique_ptr<Command> inverse(const model::Project& before) const override
    {
        return std::make_unique<SetRibbonRange>(set_, place_, top_, ribbonRange(before, set_, place_, top_));
    }
    bool absorbs(const Command& newer) const override
    {
        if (! labelled(newer, kTopLabel, kBottomLabel))
            return false;
        const auto* o = static_cast<const SetRibbonRange*>(&newer);
        return o->set_ == set_ && o->place_ == place_ && o->top_ == top_;
    }
    void collectChanges(edit::ChangeSet& c) const override { c.add(ribbonChange()); }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int set_, place_;
    bool top_;
    double value_;
};

edit::ExchangeSlot<model::MidiSettings> midiSlot() noexcept
{
    return {[](model::Project& p, const edit::StructuralChange&) noexcept -> model::MidiSettings& { return p.midi; },
            midiChange()};
}
edit::ExchangeSlot<model::RibbonSettings> ribbonSlot() noexcept
{
    return {[](model::Project& p, const edit::StructuralChange&) noexcept -> model::RibbonSettings&
            { return p.ribbon; }, ribbonChange()};
}

bool validPlace(int set, int place) noexcept
{
    return set >= 0 && set < model::kRibbonUserSets && place >= 0 && place < model::kRibbonItems;
}

struct KeyRow
{
    std::string_view key;
    bool output;
    MidiField field;
};
constexpr KeyRow kMidiKeys[] = {
    {"midi.in.clock", false, MidiField::Clock},
    {"midi.in.startStop", false, MidiField::StartStop},
    {"midi.in.noteCc", false, MidiField::NoteCc},
    {"midi.in.songPosition", false, MidiField::SongPosition},
    {"midi.in.channel", false, MidiField::Channel},
    {"midi.in.mapMode", false, MidiField::MapMode},
    {"midi.in.rackChannel", false, MidiField::RackChannel},
    {"midi.in.rackTrackChannel", false, MidiField::RackTrackChannel},
    {"midi.out.clock", true, MidiField::Clock},
    {"midi.out.startStop", true, MidiField::StartStop},
    {"midi.out.noteCc", true, MidiField::NoteCc},
    {"midi.out.songPosition", true, MidiField::SongPosition},
    {"midi.out.channel", true, MidiField::Channel},
    {"midi.out.mapMode", true, MidiField::MapMode},
    {"midi.out.rackChannel", true, MidiField::RackChannel},
    {"midi.out.rackTrackChannel", true, MidiField::RackTrackChannel},
};
constexpr std::string_view kRibbonBottom = "ribbon.userBottom", kRibbonTop = "ribbon.userTop";

const KeyRow* midiKey(std::string_view key) noexcept
{
    for (const auto& r : kMidiKeys)
        if (r.key == key)
            return &r;
    return nullptr;
}
} // namespace

int midiValue(const model::Project& p, const MidiTarget& t) noexcept
{
    const auto& port = portOf(p, t.output);
    switch (t.field)
    {
    case MidiField::Clock:
        return port.clock ? 1 : 0;
    case MidiField::StartStop:
        return port.startStop ? 1 : 0;
    case MidiField::NoteCc:
        return port.noteCc ? 1 : 0;
    case MidiField::SongPosition:
        return port.songPosition ? 1 : 0;
    case MidiField::Channel:
        return port.channels[static_cast<std::size_t>(trackOf(t.track))];
    case MidiField::MapMode:
        return static_cast<int>(port.mapMode);
    case MidiField::RackChannel:
        return static_cast<int>(port.rackChannels[static_cast<std::size_t>(rackOf(t.rack))]);
    case MidiField::RackTrackChannel:
        return static_cast<int>(port.rackTrackChannels[static_cast<std::size_t>(rackOf(t.rack))]
                                                      [static_cast<std::size_t>(trackOf(t.track))]);
    }
    return 0;
}

bool setMidiValue(edit::CommandBus& bus, const MidiTarget& t, int value)
{
    const int v = clampMidi(t, value);
    if (midiValue(bus.project(), t) == v)
        return false;
    bus.execute(std::make_unique<SetMidi>(t, v));
    return true;
}

std::uint8_t midiMapMode(const model::Project& p, bool output) noexcept
{
    return portOf(p, output).mapMode != 0u ? 1u : 0u;
}

bool setMidiMapMode(edit::CommandBus& bus, bool output, std::uint8_t mode)
{
    return setMidiValue(bus, {output, MidiField::MapMode, 0, 0}, mode != 0u ? 1 : 0);
}

std::uint8_t midiRackChannel(const model::Project& p, bool output, int rack) noexcept
{
    return portOf(p, output).rackChannels[static_cast<std::size_t>(rackOf(rack))];
}

bool setMidiRackChannel(edit::CommandBus& bus, bool output, int rack, int channel)
{
    return setMidiValue(bus, {output, MidiField::RackChannel, 0, rackOf(rack)}, channel);
}

std::uint8_t midiRackTrackChannel(const model::Project& p, bool output, int rack, int track) noexcept
{
    return portOf(p, output)
        .rackTrackChannels[static_cast<std::size_t>(rackOf(rack))][static_cast<std::size_t>(trackOf(track))];
}

bool setMidiRackTrackChannel(edit::CommandBus& bus, bool output, int rack, int track, int channel)
{
    return setMidiValue(bus, {output, MidiField::RackTrackChannel, trackOf(track), rackOf(rack)}, channel);
}

bool resetMidiChannels(edit::CommandBus& bus, bool output)
{
    const auto& port = portOf(bus.project(), output);
    if (port.channels == model::kDefaultChannels && port.rackChannels == model::kDefaultRackChannels &&
        port.rackTrackChannels == model::kDefaultRackTrackChannels)
        return false;
    auto next = std::make_unique<model::MidiSettings>(bus.project().midi);
    auto& dst = output ? next->output : next->input;
    dst.channels = model::kDefaultChannels;
    dst.rackChannels = model::kDefaultRackChannels;
    dst.rackTrackChannels = model::kDefaultRackTrackChannels;
    bus.execute(edit::makeExchange("CHANNEL MAPPING RESET", midiSlot(), std::move(next)));
    return true;
}

bool resetMidiChannels(edit::CommandBus& bus, bool output, int rack)
{
    const auto& port = portOf(bus.project(), output);
    if (rack < 0)
    {
        if (port.rackChannels == model::kDefaultRackChannels)
            return false;
        auto next = std::make_unique<model::MidiSettings>(bus.project().midi);
        (output ? next->output : next->input).rackChannels = model::kDefaultRackChannels;
        bus.execute(edit::makeExchange("CHANNEL MAPPING RESET", midiSlot(), std::move(next)));
        return true;
    }
    const auto ri = static_cast<std::size_t>(rackOf(rack));
    const bool trackRowDefault = port.rackTrackChannels[ri] == model::kDefaultRackTrackChannels[ri];
    const bool legacyDefault = ri != 0u || port.channels == model::kDefaultChannels;
    if (trackRowDefault && legacyDefault)
        return false;
    auto next = std::make_unique<model::MidiSettings>(bus.project().midi);
    auto& dst = output ? next->output : next->input;
    dst.rackTrackChannels[ri] = model::kDefaultRackTrackChannels[ri];
    if (ri == 0u)
        dst.channels = model::kDefaultChannels;
    bus.execute(edit::makeExchange("CHANNEL MAPPING RESET", midiSlot(), std::move(next)));
    return true;
}

int ribbonItems(const model::Project& p, int set) noexcept
{
    if (set < 0 || set >= model::kRibbonUserSets)
        return 0;
    const auto& items = p.ribbon.user[static_cast<std::size_t>(set)];
    int n = 0;
    while (n < model::kRibbonItems && ! items[static_cast<std::size_t>(n)].target.empty())
        ++n;
    return n;
}

double ribbonRange(const model::Project& p, int set, int place, bool top) noexcept
{
    if (! validPlace(set, place))
        return top ? 1.0 : 0.0;
    const auto& item = p.ribbon.user[static_cast<std::size_t>(set)][static_cast<std::size_t>(place)];
    return top ? item.top : item.bottom;
}

bool setRibbonRange(edit::CommandBus& bus, int set, int place, bool top, double value)
{
    if (! validPlace(set, place) || place >= ribbonItems(bus.project(), set) || ! std::isfinite(value))
        return false;
    const double v = std::clamp(value, 0.0, 1.0);
    if (ribbonRange(bus.project(), set, place, top) == v)
        return false;
    bus.execute(std::make_unique<SetRibbonRange>(set, place, top, v));
    return true;
}

bool assignRibbonItem(edit::CommandBus& bus, int set, int place, const std::string& target)
{
    if (target.empty())
        return deleteRibbonItem(bus, set, place);
    if (! validPlace(set, place))
        return false;
    const int at = std::min(place, ribbonItems(bus.project(), set));
    if (at >= model::kRibbonItems)
        return false;
    auto next = std::make_unique<model::RibbonSettings>(bus.project().ribbon);
    auto& item = next->user[static_cast<std::size_t>(set)][static_cast<std::size_t>(at)];
    if (item.kind == 0 && item.target == target)
        return false;
    item = model::RibbonItem{};
    item.target = target;
    bus.execute(edit::makeExchange("ASSIGN", ribbonSlot(), std::move(next)));
    return true;
}

bool assignRibbonItem(edit::CommandBus& bus, int set, int place, const model::RibbonItem& spec)
{
    if (spec.target.empty())
        return deleteRibbonItem(bus, set, place);
    if (! validPlace(set, place))
        return false;
    if (spec.kind > 3 || spec.ccNo > 119 || spec.channel > base::kMidiChannels ||
        spec.scope >= base::kTotalFxChainSlots || ! std::isfinite(spec.top) || ! std::isfinite(spec.bottom))
        return false;
    const int at = std::min(place, ribbonItems(bus.project(), set));
    if (at >= model::kRibbonItems)
        return false;
    model::RibbonItem clean;
    clean.target = spec.target;
    clean.top = std::clamp(spec.top, 0.0, 1.0);
    clean.bottom = std::clamp(spec.bottom, 0.0, 1.0);
    clean.kind = spec.kind;
    clean.clapId = spec.clapId;
    clean.scope = spec.scope;
    clean.ccNo = spec.ccNo;
    clean.channel = spec.channel;
    clean.flags = spec.flags;
    auto next = std::make_unique<model::RibbonSettings>(bus.project().ribbon);
    auto& item = next->user[static_cast<std::size_t>(set)][static_cast<std::size_t>(at)];
    if (item.target == clean.target && item.top == clean.top && item.bottom == clean.bottom &&
        item.kind == clean.kind && item.clapId == clean.clapId && item.scope == clean.scope &&
        item.ccNo == clean.ccNo && item.channel == clean.channel && item.flags == clean.flags)
        return false;
    item = std::move(clean);
    bus.execute(edit::makeExchange("ASSIGN", ribbonSlot(), std::move(next)));
    return true;
}

bool deleteRibbonItem(edit::CommandBus& bus, int set, int place)
{
    if (! validPlace(set, place) || place >= ribbonItems(bus.project(), set))
        return false;
    auto next = std::make_unique<model::RibbonSettings>(bus.project().ribbon);
    auto& items = next->user[static_cast<std::size_t>(set)];
    std::rotate(items.begin() + place, items.begin() + place + 1, items.end()); // the later ones move up
    items.back() = model::RibbonItem{};
    bus.execute(edit::makeExchange("DELETE", ribbonSlot(), std::move(next)));
    return true;
}

bool setPitchRange(edit::CommandBus& bus, int bottomCents, int topCents)
{
    const auto* top = params::find("ribbon.pitchTop");
    const auto* bottom = params::find("ribbon.pitchBottom");
    if (top == nullptr || bottom == nullptr)
        return false;
    const auto& r = bus.project().ribbon;
    if (r.pitchTopCents == topCents && r.pitchBottomCents == bottomCents)
        return false;
    bus.beginGroup("PITCH RANGE");
    bus.execute(std::make_unique<edit::SetParam>(top->id, base::Scope::project(), topCents, edit::Coalesce::No));
    bus.execute(std::make_unique<edit::SetParam>(bottom->id, base::Scope::project(), bottomCents, edit::Coalesce::No));
    bus.endGroup();
    return true;
}

bool isProjectSetting(std::string_view key) noexcept
{
    return midiKey(key) != nullptr || key == kRibbonBottom || key == kRibbonTop;
}

std::optional<float> projectSetting(const model::Project& p, std::string_view key, unsigned scope) noexcept
{
    if (const auto* k = midiKey(key))
    {
        MidiTarget t{k->output, k->field, 0, 0};
        if (k->field == MidiField::Channel)
            t.track = static_cast<int>(scope & (base::kTracks - 1));
        else if (k->field == MidiField::RackChannel)
            t.rack = static_cast<int>(scope & (base::kRacks - 1));
        else if (k->field == MidiField::RackTrackChannel)
        {
            t.rack = static_cast<int>((scope / base::kTracks) & (base::kRacks - 1));
            t.track = static_cast<int>(scope & (base::kTracks - 1));
        }
        return static_cast<float>(midiValue(p, t));
    }
    if (key == kRibbonBottom || key == kRibbonTop)
    {
        const int set = static_cast<int>(scope / model::kRibbonItems),
                  place = static_cast<int>(scope % model::kRibbonItems);
        return static_cast<float>(ribbonRange(p, set, place, key == kRibbonTop));
    }
    return std::nullopt;
}

bool setProjectSetting(edit::CommandBus& bus, std::string_view key, unsigned scope, float value)
{
    if (const auto* k = midiKey(key))
    {
        MidiTarget t{k->output, k->field, 0, 0};
        if (k->field == MidiField::Channel)
            t.track = static_cast<int>(scope & (base::kTracks - 1));
        else if (k->field == MidiField::RackChannel)
            t.rack = static_cast<int>(scope & (base::kRacks - 1));
        else if (k->field == MidiField::RackTrackChannel)
        {
            t.rack = static_cast<int>((scope / base::kTracks) & (base::kRacks - 1));
            t.track = static_cast<int>(scope & (base::kTracks - 1));
        }
        setMidiValue(bus, t, static_cast<int>(std::lround(value)));
        return true;
    }
    if (key == kRibbonBottom || key == kRibbonTop)
    {
        const int set = static_cast<int>(scope / model::kRibbonItems),
                  place = static_cast<int>(scope % model::kRibbonItems);
        setRibbonRange(bus, set, place, key == kRibbonTop, static_cast<double>(value));
        return true;
    }
    return false;
}
} // namespace domain::system
