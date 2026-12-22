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

// Project-global Prophet-6 (AFS) uses edit::SetProjectAfs directly (single-owner across Master / Rack / Track).

bool validScene(int scene) noexcept
{
    return scene >= 0 && scene < base::kScenes;
}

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

bool validAndNonSelfSidechain(int scene, const ChainAddress& addr, model::SidechainSource& sc) noexcept
{
    const auto kindVal = static_cast<std::uint8_t>(sc.kind);
    const auto tapVal = static_cast<std::uint8_t>(sc.tap);
    if (kindVal > static_cast<std::uint8_t>(model::BusKind::Master) ||
        tapVal > static_cast<std::uint8_t>(model::SidechainTap::PostInsert))
        return false;
    if (sc.rack < -1 || sc.rack >= base::kRacks)
        return false;
    const int hostRack = (addr.target == ChainTarget::Rack) ? static_cast<int>(addr.busIndex) : scene;
    switch (sc.kind)
    {
    case model::BusKind::None:
        sc.index = 0;
        sc.tap = model::SidechainTap::PostFader;
        sc.rack = -1;
        return true;
    case model::BusKind::Track:
    {
        if (static_cast<int>(sc.index) >= base::kTracks)
            return false;
        const int srcRack = (sc.rack >= 0) ? sc.rack : hostRack;
        return ! (addr.target == ChainTarget::Track && scene == srcRack && addr.busIndex == sc.index);
    }
    case model::BusKind::Rack:
        if (static_cast<int>(sc.index) >= base::kRackBuses)
            return false;
        sc.rack = -1;
        return ! (addr.target == ChainTarget::Rack && addr.busIndex == sc.index);
    case model::BusKind::Send:
        if (static_cast<int>(sc.index) >= base::kSendBuses)
            return false;
        sc.rack = -1;
        return ! (addr.target == ChainTarget::Send && addr.busIndex == sc.index);
    case model::BusKind::Master:
        sc.rack = -1;
        return sc.index == 0 && addr.target != ChainTarget::Master;
    }
    return false;
}

constexpr int kTrackNodes = base::kRacks * base::kTracks;
constexpr int kRackNodesBase = kTrackNodes;
constexpr int kSendNodesBase = kRackNodesBase + base::kRacks;
constexpr int kMasterNode = kSendNodesBase + base::kSendBuses;
constexpr int kGraphNodes = kMasterNode + 1;
constexpr int kMaxFxSlotsTotal = base::kRacks * base::kTracks * base::kTrackChainMax +
                                 base::kRacks * base::kRackChainMax + base::kSendBuses * base::kSendChainMax +
                                 base::kMasterChainMax;

constexpr int trackGraphNode(int rack, int track) noexcept
{
    return (rack >= 0 && rack < base::kRacks && track >= 0 && track < base::kTracks) ? (rack * base::kTracks + track)
                                                                                     : -1;
}

constexpr int rackGraphNode(int rack) noexcept
{
    return (rack >= 0 && rack < base::kRacks) ? (kRackNodesBase + rack) : -1;
}

constexpr int sendGraphNode(int sendBus) noexcept
{
    return (sendBus >= 0 && sendBus < base::kSendBuses) ? (kSendNodesBase + sendBus) : -1;
}

int consumerGraphNode(int scene, const ChainAddress& addr) noexcept
{
    switch (addr.target)
    {
    case ChainTarget::Track:
        return trackGraphNode(scene, static_cast<int>(addr.busIndex));
    case ChainTarget::Rack:
        return rackGraphNode(static_cast<int>(addr.busIndex));
    case ChainTarget::Send:
        return sendGraphNode(static_cast<int>(addr.busIndex));
    case ChainTarget::Master:
        return kMasterNode;
    }
    return -1;
}

int sourceGraphNode(int hostRack, const model::SidechainSource& sc) noexcept
{
    switch (sc.kind)
    {
    case model::BusKind::None:
        return -1;
    case model::BusKind::Track:
        return trackGraphNode(sc.rack >= 0 ? sc.rack : hostRack, static_cast<int>(sc.index));
    case model::BusKind::Rack:
        return rackGraphNode(static_cast<int>(sc.index));
    case model::BusKind::Send:
        return sendGraphNode(static_cast<int>(sc.index));
    case model::BusKind::Master:
        return kMasterNode;
    }
    return -1;
}

void setError(std::string* errorOut, std::string_view msg)
{
    if (errorOut != nullptr)
        *errorOut = std::string(msg);
}

void clearError(std::string* errorOut)
{
    if (errorOut != nullptr)
        errorOut->clear();
}

} // namespace

bool trackHasActiveFxChain(const model::Track& track) noexcept
{
    for (int u = 0; u < base::kTrackChainMax; ++u)
        if (track.chainSlot(u).type != model::EffectType::Off)
            return true;
    return false;
}

int activeTrackFxChainCount(const model::Project& p) noexcept
{
    int count = 0;
    for (int s = 0; s < base::kRacks; ++s)
        for (int t = 0; t < base::kTracks; ++t)
            if (trackHasActiveFxChain(p.scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)]))
                ++count;
    return count;
}

bool canActivateTrackFxChain(const model::Project& p, int scene, int track) noexcept
{
    if (scene < 0 || scene >= base::kRacks || track < 0 || track >= base::kTracks)
        return false;
    if (trackHasActiveFxChain(p.scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)]))
        return true;
    return activeTrackFxChainCount(p) < base::kMaxActiveTrackChains;
}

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
double tempoOf(const model::Project& p, int /*scene*/) noexcept
{
    return p.settings.tempo;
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

bool selectFxType(edit::CommandBus& bus, int slot, int scene, int track, model::EffectType type, std::string* errorOut)
{
    clearError(errorOut);
    if (! fxTypeAllowed(slot, type))
        return false;
    const int s = scene & (base::kScenes - 1);
    const int t = track & (base::kTracks - 1);
    if ((slot & 3) < 2 && type != model::EffectType::Off && ! canActivateTrackFxChain(bus.project(), s, t))
    {
        const std::string capStr = std::to_string(base::kMaxActiveTrackChains);
        setError(errorOut, capStr + "-track FX chain limit reached (" + capStr + "/" + capStr + " active)");
        return false;
    }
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
                    const std::string& name, const std::string& path, std::string* errorOut)
{
    clearError(errorOut);
    if (id.empty())
        return selectFxType(bus, slot, scene, track, model::EffectType::Off, errorOut);
    const auto& now = fxSlotOf(bus.project(), slot, scene, track);
    if (now.type == model::EffectType::Plugin && now.plugin.id == id)
        return false;
    const int s = scene & (base::kScenes - 1);
    const int t = track & (base::kTracks - 1);
    if ((slot & 3) < 2 && ! canActivateTrackFxChain(bus.project(), s, t))
    {
        const std::string capStr = std::to_string(base::kMaxActiveTrackChains);
        setError(errorOut, capStr + "-track FX chain limit reached (" + capStr + "/" + capStr + " active)");
        return false;
    }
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
        return (track & (base::kTracks - 1)) * base::kTrackChainMax + (slot & 1);
    case 2:
        return kSendAChainBase;
    default:
        return kMasterChainBase;
    }
}

void fxSlotOfEngine(int engineSlot, int& slot, int& track) noexcept
{
    if (engineSlot >= 0 && engineSlot < kRackChainBase)
    {
        slot = engineSlot % base::kTrackChainMax;
        track = engineSlot / base::kTrackChainMax;
        return;
    }
    slot = isSendSlot(engineSlot) ? 2 : 3;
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
    case ChainTarget::Rack:
        return fx::kSlotInsert;
    case ChainTarget::Send:
        return fx::kSlotSend;
    case ChainTarget::Master:
        return fx::kSlotMaster;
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

bool selectChainFxType(edit::CommandBus& bus, int scene, const ChainAddress& addr, model::EffectType type,
                       std::string* errorOut)
{
    clearError(errorOut);
    if (! validScene(scene) || ! isValidChainAddress(addr) || ! chainTypeAllowed(addr.target, type))
        return false;
    if (addr.target == ChainTarget::Track && type != model::EffectType::Off &&
        ! canActivateTrackFxChain(bus.project(), scene, static_cast<int>(addr.busIndex)))
    {
        const std::string capStr = std::to_string(base::kMaxActiveTrackChains);
        setError(errorOut, capStr + "-track FX chain limit reached (" + capStr + "/" + capStr + " active)");
        return false;
    }
    const auto& now = chainSlotOf(bus.project(), scene, addr);
    auto next = withFxTypeForBit(now, type, chainSlotBit(addr.target), static_cast<int>(addr.busIndex));
    return commitChain(bus, scene, addr, std::move(next), "FX TYPE", edit::Coalesce::No);
}

bool selectChainFxPlugin(edit::CommandBus& bus, int scene, const ChainAddress& addr, const std::string& id,
                         const std::string& name, const std::string& path, std::string* errorOut)
{
    clearError(errorOut);
    if (! validScene(scene) || ! isValidChainAddress(addr))
        return false;
    if (id.empty())
        return selectChainFxType(bus, scene, addr, model::EffectType::Off, errorOut);
    if (! chainTypeAllowed(addr.target, model::EffectType::Plugin))
        return false;
    const auto& now = chainSlotOf(bus.project(), scene, addr);
    if (now.type == model::EffectType::Plugin && now.plugin.id == id)
        return false;
    if (addr.target == ChainTarget::Track &&
        ! canActivateTrackFxChain(bus.project(), scene, static_cast<int>(addr.busIndex)))
    {
        const std::string capStr = std::to_string(base::kMaxActiveTrackChains);
        setError(errorOut, capStr + "-track FX chain limit reached (" + capStr + "/" + capStr + " active)");
        return false;
    }
    auto next =
        withFxTypeForBit(now, model::EffectType::Plugin, chainSlotBit(addr.target), static_cast<int>(addr.busIndex));
    if (next.type != model::EffectType::Plugin)
        return false;
    if (next.plugin.id != id)
        next.plugin = {};
    next.plugin.id = id;
    next.plugin.name = name;
    next.plugin.path = path;
    return commitChain(bus, scene, addr, std::move(next), "SELECT PLUGIN", edit::Coalesce::No, true);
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
static_assert(base::kTrackChainMax >= base::kRackChainMax && base::kTrackChainMax >= base::kSendChainMax &&
                  base::kTrackChainMax >= base::kMasterChainMax,
              "ChainArray sized by kTrackChainMax must cover all chain targets");

ChainArray readChainSlots(const model::Project& p, int scene, ChainTarget target, int busIndex, int cap) noexcept
{
    ChainArray slots{};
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
            const ChainAddress dst{target, static_cast<std::uint8_t>(busIndex), static_cast<std::uint8_t>(i)};
            g->add(std::make_unique<SetEffectSlot>(label, chainEffectValue(dst, scene), std::move(next[idx]),
                                                   edit::Coalesce::No, true));
        }
    }
    if (g->empty())
        return false;
    return bus.execute(std::move(g));
}

bool insertDevice(edit::CommandBus& bus, int scene, const ChainAddress& addr, model::EffectType type,
                  std::string* errorOut)
{
    clearError(errorOut);
    if (! validScene(scene) || ! isValidChainAddress(addr) || type == model::EffectType::Off ||
        ! chainTypeAllowed(addr.target, type))
        return false;
    if (addr.target == ChainTarget::Track &&
        ! canActivateTrackFxChain(bus.project(), scene, static_cast<int>(addr.busIndex)))
    {
        const std::string capStr = std::to_string(base::kMaxActiveTrackChains);
        setError(errorOut, capStr + "-track FX chain limit reached (" + capStr + "/" + capStr + " active)");
        return false;
    }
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
        withFxTypeForBit(model::EffectSlot{}, type, chainSlotBit(addr.target), busIdx);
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
    next[static_cast<std::size_t>(cap - 1)] = model::EffectSlot{};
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

bool wouldCreateSidechainCycle(const model::Project& p, int scene, const ChainAddress& addr,
                               model::SidechainSource source) noexcept
{
    if (! source.isActive() || ! validScene(scene) || ! isValidChainAddress(addr))
        return false;
    const int dstNode = consumerGraphNode(scene, addr);
    const int hostRack = (addr.target == ChainTarget::Rack) ? static_cast<int>(addr.busIndex) : scene;
    const int srcNode = sourceGraphNode(hostRack, source);
    if (dstNode < 0 || srcNode < 0)
        return false;
    if (dstNode == srcNode)
        return true;

    struct Edge
    {
        std::uint16_t src = 0;
        std::uint16_t dst = 0;
    };
    std::array<Edge, kMaxFxSlotsTotal> edges{};
    int edgeCount = 0;
    const auto addSlotEdge = [&](int cRack, const ChainAddress& cAddr, const model::EffectSlot& sl) noexcept
    {
        if (! sl.sidechain.isActive())
            return;
        if (cAddr == addr && (cAddr.target != ChainTarget::Track || cRack == scene))
            return;
        const int cNode = consumerGraphNode(cRack, cAddr);
        const int cHostRack = (cAddr.target == ChainTarget::Rack) ? static_cast<int>(cAddr.busIndex) : cRack;
        const int sNode = sourceGraphNode(cHostRack, sl.sidechain);
        if (cNode >= 0 && sNode >= 0 && edgeCount < kMaxFxSlotsTotal)
            edges[static_cast<std::size_t>(edgeCount++)] = {static_cast<std::uint16_t>(sNode),
                                                            static_cast<std::uint16_t>(cNode)};
    };

    for (int r = 0; r < base::kRacks; ++r)
    {
        const auto& rack = p.scenes[static_cast<std::size_t>(r)];
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto& tr = rack.tracks[static_cast<std::size_t>(t)];
            for (int u = 0; u < base::kTrackChainMax; ++u)
                addSlotEdge(r, {ChainTarget::Track, static_cast<std::uint8_t>(t), static_cast<std::uint8_t>(u)},
                            tr.chainSlot(u));
        }
        for (int u = 0; u < base::kRackChainMax; ++u)
            addSlotEdge(r, {ChainTarget::Rack, static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(u)},
                        rack.bus.chainSlot(u));
    }
    for (int u = 0; u < base::kSendChainMax; ++u)
    {
        addSlotEdge(0, {ChainTarget::Send, 0, static_cast<std::uint8_t>(u)}, p.sendChainSlot(u));
        addSlotEdge(0, {ChainTarget::Send, 1, static_cast<std::uint8_t>(u)}, p.sendBChainSlot(u));
    }
    for (int u = 0; u < base::kMasterChainMax; ++u)
        addSlotEdge(0, {ChainTarget::Master, 0, static_cast<std::uint8_t>(u)}, p.masterChainSlot(u));

    std::array<bool, kGraphNodes> visited{};
    std::array<int, kGraphNodes> stack{};
    int top = 0;
    const auto pushIfNew = [&](int node) noexcept -> bool
    {
        if (node == srcNode)
            return true;
        if (node < 0 || node >= kGraphNodes || visited[static_cast<std::size_t>(node)])
            return false;
        visited[static_cast<std::size_t>(node)] = true;
        stack[static_cast<std::size_t>(top++)] = node;
        return false;
    };

    visited[static_cast<std::size_t>(dstNode)] = true;
    stack[static_cast<std::size_t>(top++)] = dstNode;

    while (top > 0)
    {
        const int cur = stack[static_cast<std::size_t>(--top)];

        // 1. Implicit audio flow edges (Producer -> Consumer).
        if (cur < kRackNodesBase)
        {
            const int r = cur / base::kTracks;
            const int t = cur % base::kTracks;
            const auto& tr = p.scenes[static_cast<std::size_t>(r)].tracks[static_cast<std::size_t>(t)];
            if (tr.output == model::OutputAssign::Master && pushIfNew(rackGraphNode(r)))
                return true;
            if (tr.send.amount > 0 && pushIfNew(sendGraphNode(0)))
                return true;
            if (tr.send.amountB > 0 && pushIfNew(sendGraphNode(1)))
                return true;
        }
        else if (cur < kSendNodesBase)
        {
            const int r = cur - kRackNodesBase;
            const auto& bus = p.scenes[static_cast<std::size_t>(r)].bus;
            if (bus.output == model::OutputAssign::Master && pushIfNew(kMasterNode))
                return true;
            if (bus.sendA > 0 && pushIfNew(sendGraphNode(0)))
                return true;
            if (bus.sendB > 0 && pushIfNew(sendGraphNode(1)))
                return true;
        }
        else if (cur < kMasterNode)
        {
            if (p.routing.fxMode != model::FxMode::Master && pushIfNew(kMasterNode))
                return true;
        }

        // 2. Explicit active sidechain tap edges (Source -> Consumer).
        for (int i = 0; i < edgeCount; ++i)
        {
            const auto& e = edges[static_cast<std::size_t>(i)];
            if (static_cast<int>(e.src) == cur && pushIfNew(static_cast<int>(e.dst)))
                return true;
        }
    }
    return false;
}

bool setDeviceSidechain(edit::CommandBus& bus, int scene, const ChainAddress& addr, model::SidechainSource source,
                        std::string* errorOut)
{
    clearError(errorOut);
    if (! validScene(scene) || ! isValidChainAddress(addr))
    {
        setError(errorOut, "Invalid sidechain target");
        return false;
    }
    if (! validAndNonSelfSidechain(scene, addr, source))
    {
        setError(errorOut, "Sidechain cycle detected");
        return false;
    }
    if (wouldCreateSidechainCycle(bus.project(), scene, addr, source))
    {
        setError(errorOut, "Sidechain cycle detected");
        return false;
    }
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
    const auto& afs = p.settings.afs;
    if (! afs.enabled || afs.routeMode == model::AfsRouteMode::Off)
        return std::nullopt;
    if (afs.targetKind == model::AfsTargetKind::Master || afs.routeMode == model::AfsRouteMode::Master)
        return ChainAddress{ChainTarget::Master, 0, 0};
    if (afs.targetKind == model::AfsTargetKind::Rack)
    {
        if (afs.targetRack >= 0 && afs.targetRack < base::kRacks)
            return ChainAddress{ChainTarget::Rack, static_cast<std::uint8_t>(afs.targetRack), 0};
        return std::nullopt;
    }
    if (afs.targetRack == scene && afs.sendTrack >= 0 && afs.sendTrack < base::kTracks)
        return ChainAddress{ChainTarget::Track, static_cast<std::uint8_t>(afs.sendTrack), 0};
    return std::nullopt;
}

bool assignProphet6Exclusive(edit::CommandBus& bus, int scene, const ChainAddress& addr, model::AfsRouteMode mode)
{
    if (! validScene(scene) || ! isValidChainAddress(addr) || addr.target == ChainTarget::Send)
        return false;
    model::AfsSettings next = bus.project().settings.afs;
    next.enabled = true;
    if (addr.target == ChainTarget::Master)
    {
        next.targetKind = model::AfsTargetKind::Master;
        next.targetRack = 0;
        next.routeMode = model::AfsRouteMode::Master;
        next.sendTrack = -1;
    }
    else if (addr.target == ChainTarget::Rack)
    {
        next.targetKind = model::AfsTargetKind::Rack;
        next.targetRack = std::clamp(static_cast<int>(addr.busIndex), 0, base::kRacks - 1);
        next.routeMode = (mode == model::AfsRouteMode::Pre) ? model::AfsRouteMode::Pre : model::AfsRouteMode::Post;
        next.sendMode = (next.routeMode == model::AfsRouteMode::Pre) ? 0 : 1;
        next.sendTrack = -1;
    }
    else
    {
        next.targetKind = model::AfsTargetKind::Track;
        next.targetRack = std::clamp(scene, 0, base::kRacks - 1);
        next.routeMode = (mode == model::AfsRouteMode::Pre) ? model::AfsRouteMode::Pre : model::AfsRouteMode::Post;
        next.sendMode = (next.routeMode == model::AfsRouteMode::Pre) ? 0 : 1;
        next.sendTrack = std::clamp(static_cast<int>(addr.busIndex), 0, base::kTracks - 1);
    }
    auto cmd = std::make_unique<edit::SetProjectAfs>(next);
    if (cmd->value() == bus.project().settings.afs)
        return false;
    return bus.execute(std::move(cmd));
}

bool clearProphet6(edit::CommandBus& bus, int /*scene*/)
{
    const auto& cur = bus.project().settings.afs;
    if (! cur.enabled && cur.routeMode == model::AfsRouteMode::Off && cur.sendTrack == -1 &&
        cur.targetKind == model::AfsTargetKind::Master && cur.targetRack == 0)
        return false;
    model::AfsSettings next = cur;
    next.enabled = false;
    next.routeMode = model::AfsRouteMode::Off;
    next.targetKind = model::AfsTargetKind::Master;
    next.targetRack = 0;
    next.sendTrack = -1;
    auto cmd = std::make_unique<edit::SetProjectAfs>(next);
    if (cmd->value() == cur)
        return false;
    return bus.execute(std::move(cmd));
}
} // namespace domain
