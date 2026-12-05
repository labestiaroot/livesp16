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
#include <array>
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

// Scene-level Prophet-6 (AFS) override command: atomically switches single-owner hardware filter loop within a scene.
class SetSceneAfsExclusive final : public edit::Command
{
public:
    SetSceneAfsExclusive(int scene, std::optional<model::AfsSettings> afs)
        : Command(edit::CommandKind::Other), scene_(scene), afs_(std::move(afs))
    {
    }
    std::string_view label() const override { return "PROPHET-6 FILTER"; }
    void apply(model::Project& p) override { p.scenes[static_cast<std::size_t>(scene_)].afs = afs_; }
    std::unique_ptr<edit::Command> inverse(const model::Project& before) const override
    {
        return std::make_unique<SetSceneAfsExclusive>(scene_, before.scenes[static_cast<std::size_t>(scene_)].afs);
    }
    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::StructuralChange {
            edit::Structure::Effect, base::Scope::ofScene(base::SceneIndex {scene_}), {}});
    }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int scene_;
    std::optional<model::AfsSettings> afs_;
};

bool validScene(int scene) noexcept { return scene >= 0 && scene < base::kScenes; }

bool typeAllowedForBit(std::uint8_t bit, model::EffectType t) noexcept
{
    if (t == model::EffectType::Off)
        return true;
    const auto id = idOf(t);
    return ! id.empty() && fx::effectParams(id, bit) != nullptr;
}

model::EffectSlot withFxTypeForBit(const model::EffectSlot& now, model::EffectType type, std::uint8_t bit,
                                    int trackOrBus)
{
    model::EffectSlot s = now;
    if (s.type == type || ! typeAllowedForBit(bit, type))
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
        applyDefaults(s, type, bit); // FX-092
        if (type == model::EffectType::Ducker && bit == fx::kSlotInsert)
            s.type1 = trackOrBus & (base::kTracks - 1); // FX-1262: a new Ducker's SOURCE is its own track
    }
    s.type = type;
    return s;
}

bool commitChain(edit::CommandBus& bus, int scene, const ChainAddress& addr, model::EffectSlot next,
                 std::string_view label, edit::Coalesce c, bool ofPlugin = false)
{
    if (! validScene(scene) || ! isValidChainAddress(addr))
        return false;
    if (next == chainSlotOf(bus.project(), scene, addr))
        return false;
    bus.execute(std::make_unique<SetEffectSlot>(label, chainEffectValue(addr, scene), std::move(next), c, ofPlugin));
    return true;
}

bool validAndNonSelfSidechain(const ChainAddress& addr, model::SidechainSource& sc) noexcept
{
    const auto kindVal = static_cast<std::uint8_t>(sc.kind);
    const auto tapVal = static_cast<std::uint8_t>(sc.tap);
    if (kindVal > static_cast<std::uint8_t>(model::BusKind::Master) ||
        tapVal > static_cast<std::uint8_t>(model::SidechainTap::PostInsert))
        return false;
    switch (sc.kind)
    {
    case model::BusKind::None:
        sc.index = 0;
        sc.tap = model::SidechainTap::PostFader;
        return true;
    case model::BusKind::Track:
        if (static_cast<int>(sc.index) >= base::kTracks)
            return false;
        return ! (addr.target == ChainTarget::Track && addr.busIndex == sc.index);
    case model::BusKind::Rack:
        if (static_cast<int>(sc.index) >= base::kRackBuses)
            return false;
        return ! (addr.target == ChainTarget::Rack && addr.busIndex == sc.index);
    case model::BusKind::Send:
        return sc.index == 0 && addr.target != ChainTarget::Send;
    case model::BusKind::Master:
        return sc.index == 0 && addr.target != ChainTarget::Master;
    }
    return false;
}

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
    return typeAllowedForBit(fxSlotBit(slot), t);
}

model::EffectSlot withFxType(const model::EffectSlot& now, model::EffectType type, int slot, int track)
{
    return withFxTypeForBit(now, type, fxSlotBit(slot), track);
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
    slot = (engineSlot >= engine::fxbank::kSendSlotBase && engineSlot < engine::fxbank::kMasterSlotBase) ? 2 : 3;
    track = 0;
}

int fxEngineSlot(const ChainAddress& addr) noexcept
{
    return toGlobalFxSlot(addr);
}

ChainAddress fxChainAddressOfEngine(int engineSlot) noexcept
{
    return fromGlobalFxSlot(engineSlot);
}

std::uint8_t chainSlotBit(ChainTarget target) noexcept
{
    switch (target)
    {
    case ChainTarget::Track:
    case ChainTarget::Rack: return fx::kSlotInsert;
    case ChainTarget::Send: return fx::kSlotSend;
    case ChainTarget::Master: return fx::kSlotMaster;
    }
    return fx::kSlotInsert;
}

const model::EffectSlot& chainSlotOf(const model::Project& p, int scene, const ChainAddress& addr) noexcept
{
    return mutableChainSlotOf(const_cast<model::Project&>(p), scene, addr);
}

model::EffectSlot& mutableChainSlotOf(model::Project& p, int scene, const ChainAddress& addr) noexcept
{
    const auto ex = chainEffectValue(addr, scene);
    return ex.get(p, ex.where);
}

bool chainTypeAllowed(ChainTarget target, model::EffectType t) noexcept
{
    return typeAllowedForBit(chainSlotBit(target), t);
}

bool selectChainFxType(edit::CommandBus& bus, int scene, const ChainAddress& addr, model::EffectType type)
{
    if (! validScene(scene) || ! isValidChainAddress(addr) || ! chainTypeAllowed(addr.target, type))
        return false;
    const auto& now = chainSlotOf(bus.project(), scene, addr);
    auto next = withFxTypeForBit(now, type, chainSlotBit(addr.target), static_cast<int>(addr.busIndex));
    return commitChain(bus, scene, addr, std::move(next), "FX TYPE", edit::Coalesce::No);
}

bool setChainFxBypass(edit::CommandBus& bus, int scene, const ChainAddress& addr, bool on)
{
    if (! validScene(scene) || ! isValidChainAddress(addr))
        return false;
    auto next = chainSlotOf(bus.project(), scene, addr);
    next.bypass = on;
    return commitChain(bus, scene, addr, std::move(next), "FX BYPASS", edit::Coalesce::No);
}

bool setChainFxKnob(edit::CommandBus& bus, int scene, const ChainAddress& addr, int k, double value01)
{
    if (! validScene(scene) || ! isValidChainAddress(addr) || k < 0 || k >= base::kKnobs)
        return false;
    auto next = chainSlotOf(bus.project(), scene, addr);
    next.params[static_cast<std::size_t>(k)] = std::clamp(value01, 0.0, 1.0);
    return commitChain(bus, scene, addr, std::move(next), "FX", edit::Coalesce::Yes);
}

bool setChainFxOption(edit::CommandBus& bus, int scene, const ChainAddress& addr, std::string_view key, int value)
{
    if (! validScene(scene) || ! isValidChainAddress(addr))
        return false;
    const auto& now = chainSlotOf(bus.project(), scene, addr);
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
        if (next.sync != now.sync)
            if (const auto* set = fx::effectParams(idOf(now.type), chainSlotBit(addr.target)))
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
        return false;
    return commitChain(bus, scene, addr, std::move(next), "FX", edit::Coalesce::No);
}

bool recordChainFxPluginState(edit::CommandBus& bus, int scene, const ChainAddress& addr, const std::string& stateId)
{
    if (! validScene(scene) || ! isValidChainAddress(addr))
        return false;
    const auto& now = chainSlotOf(bus.project(), scene, addr);
    if (now.plugin.id.empty() || now.plugin.state == stateId)
        return false;
    bus.execute(std::make_unique<RecordFxState>(chainEffectValue(addr, scene), stateId));
    bus.markModified({});
    return true;
}

bool setChainFxPluginState(edit::CommandBus& bus, int scene, const ChainAddress& addr, const std::string& stateId,
                           const std::string& presetRef, std::string_view label, const model::PresetMark* mark)
{
    if (! validScene(scene) || ! isValidChainAddress(addr))
        return false;
    const auto& now = chainSlotOf(bus.project(), scene, addr);
    if (now.type != model::EffectType::Plugin || now.plugin.id.empty())
        return false;
    auto next = now;
    next.plugin.state = stateId;
    next.plugin.preset = presetRef;
    if (mark != nullptr)
        next.plugin.mark = *mark;
    return commitChain(bus, scene, addr, std::move(next), label, edit::Coalesce::No, true);
}

bool setChainFxPluginMark(edit::CommandBus& bus, int scene, const ChainAddress& addr, const model::PresetMark& mark,
                          std::string_view label)
{
    if (! validScene(scene) || ! isValidChainAddress(addr))
        return false;
    const auto& now = chainSlotOf(bus.project(), scene, addr);
    if (now.type != model::EffectType::Plugin || now.plugin.id.empty() || now.plugin.mark == mark)
        return false;
    return setChainFxPluginState(bus, scene, addr, now.plugin.state, now.plugin.preset, label, &mark);
}

using ChainArray = std::array<model::EffectSlot, base::kTrackChainMax>;

ChainArray readChainSlots(const model::Project& p, int scene, ChainTarget target, int busIndex, int cap) noexcept
{
    ChainArray slots {};
    for (int i = 0; i < cap; ++i)
        slots[static_cast<std::size_t>(i)] =
            chainSlotOf(p, scene, {target, static_cast<std::uint8_t>(busIndex), static_cast<std::uint8_t>(i)});
    return slots;
}

bool commitChainDiffs(edit::CommandBus& bus, int scene, ChainTarget target, int busIndex, int lo, int hi,
                      const ChainArray& cur, ChainArray& next, std::string_view label)
{
    auto g = std::make_unique<edit::CommandGroup>(std::string(label));
    for (int i = lo; i <= hi; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        if (next[idx] != cur[idx])
        {
            const ChainAddress dst {target, static_cast<std::uint8_t>(busIndex), static_cast<std::uint8_t>(i)};
            g->add(std::make_unique<SetEffectSlot>(label, chainEffectValue(dst, scene), std::move(next[idx]),
                                                   edit::Coalesce::No, true));
        }
    }
    if (g->empty())
        return false;
    return bus.execute(std::move(g));
}

bool insertDevice(edit::CommandBus& bus, int scene, const ChainAddress& addr, model::EffectType type)
{
    if (! validScene(scene) || ! isValidChainAddress(addr) || type == model::EffectType::Off ||
        ! chainTypeAllowed(addr.target, type))
        return false;
    const int cap = chainCapacity(addr.target);
    const int busIdx = static_cast<int>(addr.busIndex);
    const int unit = static_cast<int>(addr.unitIndex);
    const ChainArray cur = readChainSlots(bus.project(), scene, addr.target, busIdx, cap);
    if (cur[static_cast<std::size_t>(cap - 1)].type != model::EffectType::Off)
        return false; // chain is full: refuse without dropping the tail device
    ChainArray next = cur;
    for (int i = cap - 1; i > unit; --i)
        next[static_cast<std::size_t>(i)] = std::move(next[static_cast<std::size_t>(i - 1)]);
    next[static_cast<std::size_t>(unit)] =
        withFxTypeForBit(model::EffectSlot {}, type, chainSlotBit(addr.target), busIdx);
    return commitChainDiffs(bus, scene, addr.target, busIdx, unit, cap - 1, cur, next, "INSERT DEVICE");
}

bool removeDevice(edit::CommandBus& bus, int scene, const ChainAddress& addr)
{
    if (! validScene(scene) || ! isValidChainAddress(addr))
        return false;
    const int cap = chainCapacity(addr.target);
    const int busIdx = static_cast<int>(addr.busIndex);
    const int unit = static_cast<int>(addr.unitIndex);
    const ChainArray cur = readChainSlots(bus.project(), scene, addr.target, busIdx, cap);
    ChainArray next = cur;
    for (int i = unit; i + 1 < cap; ++i)
        next[static_cast<std::size_t>(i)] = std::move(next[static_cast<std::size_t>(i + 1)]);
    next[static_cast<std::size_t>(cap - 1)] = model::EffectSlot {};
    return commitChainDiffs(bus, scene, addr.target, busIdx, unit, cap - 1, cur, next, "REMOVE DEVICE");
}

bool moveDevice(edit::CommandBus& bus, int scene, ChainTarget target, int busIndex, int fromUnit, int toUnit)
{
    const int cap = chainCapacity(target);
    const int buses = chainBusCount(target);
    if (! validScene(scene) || busIndex < 0 || busIndex >= buses || fromUnit < 0 || fromUnit >= cap || toUnit < 0 ||
        toUnit >= cap || fromUnit == toUnit)
        return false;
    const ChainArray cur = readChainSlots(bus.project(), scene, target, busIndex, cap);
    ChainArray next = cur;
    if (fromUnit < toUnit)
        std::rotate(next.begin() + fromUnit, next.begin() + fromUnit + 1, next.begin() + toUnit + 1);
    else
        std::rotate(next.begin() + toUnit, next.begin() + fromUnit, next.begin() + fromUnit + 1);
    return commitChainDiffs(bus, scene, target, busIndex, std::min(fromUnit, toUnit), std::max(fromUnit, toUnit), cur,
                            next, "MOVE DEVICE");
}

bool setDeviceSidechain(edit::CommandBus& bus, int scene, const ChainAddress& addr, model::SidechainSource source)
{
    if (! validScene(scene) || ! isValidChainAddress(addr) || ! validAndNonSelfSidechain(addr, source))
        return false;
    auto next = chainSlotOf(bus.project(), scene, addr);
    if (next.sidechain == source)
        return false;
    next.sidechain = source;
    return commitChain(bus, scene, addr, std::move(next), "SIDECHAIN", edit::Coalesce::No);
}

std::optional<ChainAddress> prophet6Owner(const model::Project& p, int scene) noexcept
{
    if (! validScene(scene))
        return std::nullopt;
    const auto& sc = p.scenes[static_cast<std::size_t>(scene)];
    const auto& afs = sc.afs ? *sc.afs : p.settings.afs;
    if (! afs.enabled || afs.routeMode == model::AfsRouteMode::Off)
        return std::nullopt;
    if (afs.routeMode == model::AfsRouteMode::Master)
        return ChainAddress {ChainTarget::Master, 0, 0};
    if (afs.sendTrack >= 0 && afs.sendTrack < base::kTracks)
        return ChainAddress {ChainTarget::Track, static_cast<std::uint8_t>(afs.sendTrack), 0};
    return std::nullopt;
}

bool assignProphet6Exclusive(edit::CommandBus& bus, int scene, const ChainAddress& addr, model::AfsRouteMode mode)
{
    if (! validScene(scene) || ! isValidChainAddress(addr))
        return false;
    if (addr.target != ChainTarget::Track && addr.target != ChainTarget::Master)
        return false;
    const auto& sc = bus.project().scenes[static_cast<std::size_t>(scene)];
    model::AfsSettings next = sc.afs ? *sc.afs : bus.project().settings.afs;
    next.enabled = true;
    if (addr.target == ChainTarget::Master)
    {
        next.routeMode = model::AfsRouteMode::Master;
        next.sendTrack = -1;
    }
    else
    {
        next.routeMode = (mode == model::AfsRouteMode::Pre) ? model::AfsRouteMode::Pre : model::AfsRouteMode::Post;
        next.sendTrack = static_cast<int>(addr.busIndex);
    }
    if (sc.afs && *sc.afs == next)
        return false;
    return bus.execute(std::make_unique<SetSceneAfsExclusive>(scene, next));
}

bool clearProphet6(edit::CommandBus& bus, int scene)
{
    if (! validScene(scene))
        return false;
    const auto& sc = bus.project().scenes[static_cast<std::size_t>(scene)];
    const auto& cur = sc.afs ? *sc.afs : bus.project().settings.afs;
    if (! cur.enabled && cur.routeMode == model::AfsRouteMode::Off && cur.sendTrack == -1)
        return false;
    model::AfsSettings next = cur;
    next.enabled = false;
    next.routeMode = model::AfsRouteMode::Off;
    next.sendTrack = -1;
    if (sc.afs && *sc.afs == next)
        return false;
    return bus.execute(std::make_unique<SetSceneAfsExclusive>(scene, next));
}
} // namespace domain
