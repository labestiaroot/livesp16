#include "domain/FxEdits.h"

#include "domain/ModelSlots.h"
#include "edit/Command.h"
#include "edit/CommandBus.h"
#include "edit/DeepSize.h"
#include "edit/SetValue.h"
#include "engine/fx/FxModel.h"
#include "engine/fx/FxSlotState.h"
#include "fx/Knobs.h"

#include <algorithm>
#include <memory>

namespace domain
{
namespace
{
std::string_view idOf(model::EffectType t) noexcept
{
    return engine::fxbank::effectIdOf(t);
}

void applyDefaults(model::EffectSlot& s, model::EffectType type, std::uint8_t bit)
{
    s.params.fill(0.0);
    s.sync = s.lookAhead = false;
    s.type1 = s.type2 = 0;
    const auto* set = fx::effectParams(idOf(type), bit);
    if (set == nullptr)
        return;
    for (const auto& d : set->params)
        if (d.k >= 0 && d.k < base::kKnobs)
            s.params[static_cast<std::size_t>(d.k)] = static_cast<double>(fx::defaultFor(d, bit));
    for (const auto& o : set->options)
    {
        const float v = bit == fx::kSlotSend ? o.defSend : (bit == fx::kSlotMaster ? o.defMaster : o.defInsert);
        if (o.key == "type1")
            s.type1 = static_cast<int>(v);
        else if (o.key == "type2")
            s.type2 = static_cast<int>(v);
        else if (o.key == "sync")
            s.sync = v >= 0.5f;
        else if (o.key == "lookAhead")
            s.lookAhead = v >= 0.5f;
    }
}

model::EffectSettings settingsOf(const model::EffectSlot& s)
{
    model::EffectSettings e;
    e.type = s.type;
    e.type1 = s.type1;
    e.type2 = s.type2;
    e.params = s.params;
    e.sync = s.sync;
    e.lookAhead = s.lookAhead;
    e.preset = s.preset;
    return e;
}

// edit::SetValue of a whole EffectSlot that, unless the edit is about the slot's plug-in, leaves its EffectSlot::plugin
// as it is when applied, undone and redone: the host records the plug-in's state into it between edits (no undo step),
// so undoing a MIX turn or a type change must not take the plug-in back to an older state.
class SetEffectSlot final : public edit::SetValueBase
{
public:
    SetEffectSlot(std::string_view label, edit::ExchangeSlot<model::EffectSlot> slot, model::EffectSlot value,
                  edit::Coalesce coalesce, bool ofPlugin)
        : SetValueBase(&kTag, coalesce), label_(label), slot_(slot), value_(std::move(value)), ofPlugin_(ofPlugin)
    {
    }
    std::string_view label() const override { return label_; }
    void apply(model::Project& p) override
    {
        auto& now = slot_.get(p, slot_.where);
        if (ofPlugin_)
        {
            now = value_;
            return;
        }
        auto plugin = std::move(now.plugin);
        now = value_;
        now.plugin = std::move(plugin);
    }
    std::unique_ptr<edit::Command> inverse(const model::Project& before) const override
    {
        auto& now = slot_.get(const_cast<model::Project&>(before), slot_.where); // only addresses
        auto inv = std::make_unique<SetEffectSlot>(label_, slot_, now, coalesce_, ofPlugin_);
        inv->target_ = &now;
        return inv;
    }
    void collectChanges(edit::ChangeSet& c) const override { c.add(slot_.where); }
    std::size_t sizeBytes() const override { return sizeof(*this) + edit::heapBytes(value_); }

private:
    static constexpr char kTag = 0;
    std::string_view label_;
    edit::ExchangeSlot<model::EffectSlot> slot_;
    model::EffectSlot value_;
    bool ofPlugin_;
};

// `ofPlugin`: the edit sets the slot's plug-in (SELECT EFFECT PLUGIN, a state loaded) and undoes to the old one.
bool commit(edit::CommandBus& bus, int slot, int scene, int track, model::EffectSlot next, std::string_view label,
            edit::Coalesce c, bool ofPlugin = false)
{
    if (next == fxSlotOf(bus.project(), slot, scene, track))
        return false;
    bus.execute(std::make_unique<SetEffectSlot>(label, effectValue(slot, scene, track), std::move(next), c, ofPlugin));
    return true;
}

// The autosave's record of a hosted plug-in's state: no undo step (domain/PluginState's RecordState for FX slots).
class RecordFxState final : public edit::Command
{
public:
    RecordFxState(edit::ExchangeSlot<model::EffectSlot> slot, std::string id)
        : Command(edit::CommandKind::Other), slot_(slot), id_(std::move(id))
    {
    }
    std::string_view label() const override { return "PLUG-IN STATE"; }
    void apply(model::Project& p) override { slot_.get(p, slot_.where).plugin.state = id_; }
    std::unique_ptr<edit::Command> inverse(const model::Project&) const override { return nullptr; } // no undo step
    void collectChanges(edit::ChangeSet& c) const override { c.add(slot_.where); }
    std::size_t sizeBytes() const override { return sizeof(*this) + id_.capacity(); }

private:
    edit::ExchangeSlot<model::EffectSlot> slot_;
    std::string id_;
};

} // namespace

void applyFxDefaults(model::EffectSlot& s, model::EffectType type, int slot)
{
    applyDefaults(s, type, fxSlotBit(slot));
}

bool commitFxSlot(edit::CommandBus& bus, int slot, int scene, int track, model::EffectSlot next, std::string_view label)
{
    return commit(bus, slot, scene, track, std::move(next), label, edit::Coalesce::No);
}

namespace
{
double tempoOf(const model::Project& p, int scene) noexcept
{
    const auto& s = p.scenes[static_cast<std::size_t>(scene & (base::kScenes - 1))];
    return s.bpm ? *s.bpm : p.settings.tempo;
}
} // namespace

std::uint8_t fxSlotBit(int slot) noexcept
{
    return (slot & 3) < 2 ? fx::kSlotInsert : ((slot & 3) == 2 ? fx::kSlotSend : fx::kSlotMaster);
}

const model::EffectSlot& fxSlotOf(const model::Project& p, int slot, int scene, int track) noexcept
{
    return effectValue(slot, scene, track).get(const_cast<model::Project&>(p), effectValue(slot, scene, track).where);
}

bool fxTypeAllowed(int slot, model::EffectType t) noexcept
{
    if (t == model::EffectType::Off)
        return true;
    const auto id = idOf(t);
    return ! id.empty() && fx::effectParams(id, fxSlotBit(slot)) != nullptr;
}

model::EffectSlot withFxType(const model::EffectSlot& now, model::EffectType type, int slot, int track)
{
    model::EffectSlot s = now;
    if (s.type == type || ! fxTypeAllowed(slot, type))
        return s;
    auto& mem = s.memory;
    if (s.type != model::EffectType::Off) // FX-007: remember the settings this type leaves with
    {
        auto it = std::find_if(mem.begin(), mem.end(), [&](const auto& e) { return e.type == s.type; });
        if (it != mem.end())
            *it = settingsOf(s);
        else
            mem.push_back(settingsOf(s));
    }
    auto it = std::find_if(mem.begin(), mem.end(), [&](const auto& e) { return e.type == type; });
    s.preset = {}; // the new type's own preset comes back with its settings, else none
    if (type == model::EffectType::Off)
    {
        s.params.fill(0.0); // FX-091
        s.sync = s.lookAhead = false;
        s.type1 = s.type2 = 0;
    }
    else if (it != mem.end()) // FX-006: the type's last values in this slot
    {
        s.type1 = it->type1;
        s.type2 = it->type2;
        s.params = it->params;
        s.sync = it->sync;
        s.lookAhead = it->lookAhead;
        s.preset = it->preset;
        mem.erase(it);
    }
    else
    {
        applyDefaults(s, type, fxSlotBit(slot)); // FX-092
        if (type == model::EffectType::Ducker && fxSlotBit(slot) == fx::kSlotInsert)
            s.type1 = track & (base::kTracks - 1); // FX-1262: a new Ducker's SOURCE is its own track
    }
    s.type = type;
    return s;
}

bool selectFxType(edit::CommandBus& bus, int slot, int scene, int track, model::EffectType type)
{
    if (! fxTypeAllowed(slot, type))
        return false;
    return commit(bus, slot, scene, track, withFxType(fxSlotOf(bus.project(), slot, scene, track), type, slot, track),
                  "FX TYPE", edit::Coalesce::No);
}

bool setFxBypass(edit::CommandBus& bus, int slot, int scene, int track, bool on)
{
    auto next = fxSlotOf(bus.project(), slot, scene, track);
    next.bypass = on;
    return commit(bus, slot, scene, track, std::move(next), "FX BYPASS", edit::Coalesce::No);
}

bool setFxKnob(edit::CommandBus& bus, int slot, int scene, int track, int k, double value01)
{
    if (k < 0 || k >= base::kKnobs)
        return false;
    auto next = fxSlotOf(bus.project(), slot, scene, track);
    next.params[static_cast<std::size_t>(k)] = std::clamp(value01, 0.0, 1.0);
    return commit(bus, slot, scene, track, std::move(next), "FX", edit::Coalesce::Yes);
}

int fxOptionValue(const model::EffectSlot& s, std::string_view key) noexcept
{
    if (key == "type1")
        return s.type1;
    if (key == "type2")
        return s.type2;
    if (key == "sync")
        return s.sync ? 1 : 0;
    if (key == "lookAhead")
        return s.lookAhead ? 1 : 0;
    return 0;
}

bool setFxOption(edit::CommandBus& bus, int slot, int scene, int track, std::string_view key, int value)
{
    const auto& now = fxSlotOf(bus.project(), slot, scene, track);
    auto next = now;
    if (key == "type1")
        next.type1 = value;
    else if (key == "type2")
        next.type2 = value;
    else if (key == "lookAhead")
        next.lookAhead = value != 0;
    else if (key == "sync")
    {
        next.sync = value != 0;
        if (next.sync != now.sync) // FX-073: the time / rate knobs move to the other grid
            if (const auto* set = fx::effectParams(idOf(now.type), fxSlotBit(slot)))
            {
                const double bpm = tempoOf(bus.project(), scene);
                for (const auto& d : set->params)
                    if (fx::hasSync(d.family) && d.k >= 0 && d.k < base::kKnobs)
                    {
                        auto& v = next.params[static_cast<std::size_t>(d.k)];
                        v = static_cast<double>(fx::convertSync(static_cast<float>(v), d.family, next.sync, bpm));
                    }
            }
    }
    else
        return false; // the effect's own options are not in the model yet
    return commit(bus, slot, scene, track, std::move(next), "FX", edit::Coalesce::No);
}
bool selectFxPlugin(edit::CommandBus& bus, int slot, int scene, int track, const std::string& id,
                    const std::string& name, const std::string& path)
{
    if (id.empty())
        return selectFxType(bus, slot, scene, track, model::EffectType::Off);
    const auto& now = fxSlotOf(bus.project(), slot, scene, track);
    if (now.type == model::EffectType::Plugin && now.plugin.id == id)
        return false;
    auto next = withFxType(now, model::EffectType::Plugin, slot, track);
    if (next.type != model::EffectType::Plugin)
        return false;         // the slot kind cannot hold it
    if (next.plugin.id != id) // the plug-in this slot hosted before comes back with its state (FX-007's rule)
        next.plugin = {};
    next.plugin.id = id;
    next.plugin.name = name;
    next.plugin.path = path;
    return commit(bus, slot, scene, track, std::move(next), "SELECT PLUGIN", edit::Coalesce::No, true);
}

bool recordFxPluginState(edit::CommandBus& bus, int slot, int scene, int track, const std::string& stateId)
{
    const auto& now = fxSlotOf(bus.project(), slot, scene, track);
    if (now.plugin.id.empty() || now.plugin.state == stateId)
        return false;
    bus.execute(std::make_unique<RecordFxState>(effectValue(slot, scene, track), stateId));
    bus.markModified({}); // dirty without an undo step (the chunk itself came with the change)
    return true;
}

bool setFxPluginState(edit::CommandBus& bus, int slot, int scene, int track, const std::string& stateId,
                      const std::string& presetRef, std::string_view label, const model::PresetMark* mark)
{
    const auto& now = fxSlotOf(bus.project(), slot, scene, track);
    if (now.type != model::EffectType::Plugin || now.plugin.id.empty())
        return false;
    auto next = now;
    next.plugin.state = stateId;
    next.plugin.preset = presetRef;
    if (mark != nullptr)
        next.plugin.mark = *mark;
    return commit(bus, slot, scene, track, std::move(next), label, edit::Coalesce::No, true);
}

bool setFxPluginMark(edit::CommandBus& bus, int slot, int scene, int track, const model::PresetMark& mark,
                     std::string_view label)
{
    const auto& now = fxSlotOf(bus.project(), slot, scene, track);
    if (now.type != model::EffectType::Plugin || now.plugin.id.empty() || now.plugin.mark == mark)
        return false;
    return setFxPluginState(bus, slot, scene, track, now.plugin.state, now.plugin.preset, label, &mark);
}

int fxEngineSlot(int slot, int track) noexcept
{
    switch (slot & 3)
    {
    case 0:
    case 1:
        return engine::fxbank::insertSlot(track & (base::kTracks - 1), slot & 1);
    case 2:
        return engine::fxbank::kSendSlot;
    default:
        return engine::fxbank::kMasterSlot;
    }
}

void fxSlotOfEngine(int engineSlot, int& slot, int& track) noexcept
{
    if (engineSlot >= 0 && engineSlot < engine::fxbank::kInsertSlots)
    {
        slot = engineSlot % engine::fxbank::kInsertUnits;
        track = engineSlot / engine::fxbank::kInsertUnits;
        return;
    }
    slot = engineSlot == engine::fxbank::kSendSlot ? 2 : 3;
    track = 0;
}
} // namespace domain
