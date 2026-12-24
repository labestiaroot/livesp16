#include "app/views/track/FxKeys.h"

#include "app/views/track/TrackShared.h"
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/fx/FxModel.h"
#include "fx/EffectDescriptor.h"
#include "fx/Knobs.h"
#include "model/Project.h"

#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>

namespace app::track
{
namespace
{
using Entry = FxKeys::Entry;
constexpr std::string_view kPrefixes[] = {"fx1", "fx2", "send", "master"};

struct SlotDef
{
    std::string_view prefix;
    domain::ChainTarget target;
    int busIndex;
    int unitIndex;
    std::uint8_t bit;
    int legacySlot;
};

constexpr SlotDef kSlotDefs[] = {
    {"fx1", domain::ChainTarget::Track, 0, 0, fx::kSlotInsert, 0},
    {"fx2", domain::ChainTarget::Track, 0, 1, fx::kSlotInsert, 1},
    {"send", domain::ChainTarget::Send, 0, 0, fx::kSlotSend, 2},
    {"master", domain::ChainTarget::Master, 0, 0, fx::kSlotMaster, 3},
    {"trk2", domain::ChainTarget::Track, 0, 2, fx::kSlotInsert, -1},
    {"trk3", domain::ChainTarget::Track, 0, 3, fx::kSlotInsert, -1},
    {"trk4", domain::ChainTarget::Track, 0, 4, fx::kSlotInsert, -1},
    {"trk5", domain::ChainTarget::Track, 0, 5, fx::kSlotInsert, -1},
    {"rack0", domain::ChainTarget::Rack, 0, 0, fx::kSlotInsert, -1},
    {"rack1", domain::ChainTarget::Rack, 0, 1, fx::kSlotInsert, -1},
    {"rack2", domain::ChainTarget::Rack, 0, 2, fx::kSlotInsert, -1},
    {"rack3", domain::ChainTarget::Rack, 0, 3, fx::kSlotInsert, -1},
    {"senda1", domain::ChainTarget::Send, 0, 1, fx::kSlotSend, -1},
    {"senda2", domain::ChainTarget::Send, 0, 2, fx::kSlotSend, -1},
    {"senda3", domain::ChainTarget::Send, 0, 3, fx::kSlotSend, -1},
    {"sendb0", domain::ChainTarget::Send, 1, 0, fx::kSlotSend, -1},
    {"sendb1", domain::ChainTarget::Send, 1, 1, fx::kSlotSend, -1},
    {"sendb2", domain::ChainTarget::Send, 1, 2, fx::kSlotSend, -1},
    {"sendb3", domain::ChainTarget::Send, 1, 3, fx::kSlotSend, -1},
    {"mst1", domain::ChainTarget::Master, 0, 1, fx::kSlotMaster, -1},
    {"mst2", domain::ChainTarget::Master, 0, 2, fx::kSlotMaster, -1},
    {"mst3", domain::ChainTarget::Master, 0, 3, fx::kSlotMaster, -1},
    {"mst4", domain::ChainTarget::Master, 0, 4, fx::kSlotMaster, -1},
    {"mst5", domain::ChainTarget::Master, 0, 5, fx::kSlotMaster, -1},
};

const SlotDef* findSlotDef(domain::ChainTarget target, int busIndex, int unitIndex) noexcept
{
    const int wantedBus = (target == domain::ChainTarget::Send) ? (busIndex & 1) : 0;
    for (const auto& d : kSlotDefs)
        if (d.target == target && d.busIndex == wantedBus && d.unitIndex == unitIndex)
            return &d;
    return nullptr;
}

domain::ChainAddress addressFor(const Entry& e, std::uint16_t scope, int& scene) noexcept
{
    scene = (scope >> 4) & (base::kScenes - 1);
    const int track = scope & (base::kTracks - 1);
    std::uint8_t bus = 0;
    switch (e.target)
    {
    case domain::ChainTarget::Track:
        bus = static_cast<std::uint8_t>(track);
        break;
    case domain::ChainTarget::Rack:
        bus = static_cast<std::uint8_t>(scene);
        break;
    case domain::ChainTarget::Send:
        bus = static_cast<std::uint8_t>(e.busIndex & 1);
        break;
    case domain::ChainTarget::Master:
        bus = 0;
        break;
    }
    return {e.target, bus, static_cast<std::uint8_t>(e.unitIndex)};
}

int formatKnob(const void* ctx, float v, char* buf, int size) noexcept
{
    const auto& e = *static_cast<const Entry*>(ctx);
    if (e.div)
        return fx::syncFormatter(e.def->family)(v, buf, size);
    if (e.def->format != nullptr)
        return e.def->format(v, buf, size);
    return fx::format(e.def->family, v, false, buf, size);
}

int formatOption(const void* ctx, float v, char* buf, int size) noexcept
{
    const auto& e = *static_cast<const Entry*>(ctx);
    const int i = static_cast<int>(std::lround(v));
    std::string_view label;
    if (e.opt->enumLabels.empty())
        label = i != 0 ? "ON" : "OFF";
    else if (i >= 0 && i < static_cast<int>(e.opt->enumLabels.size()))
        label = e.opt->enumLabels[static_cast<std::size_t>(i)];
    const int n =
        std::snprintf(buf, static_cast<std::size_t>(size), "%.*s", static_cast<int>(label.size()), label.data());
    return n < 0 ? 0 : (n < size ? n : size - 1);
}

model::LockSlot lockSlotOf(int slot, int k) noexcept
{
    const int first = static_cast<int>(slot == 0 ? model::LockSlot::Fx1P1 : model::LockSlot::Fx2P1);
    return static_cast<model::LockSlot>(first + k);
}

struct StackKey
{
    char buf[128]{};
    std::size_t len = 0;

    bool append(std::string_view s) noexcept
    {
        if (s.size() > sizeof(buf) - len)
            return false;
        if (! s.empty())
            std::memcpy(buf + len, s.data(), s.size());
        len += s.size();
        return true;
    }

    bool appendDot(std::string_view s) noexcept { return append(".") && append(s); }

    std::string_view view() const noexcept { return {buf, len}; }
};
} // namespace

FxKeys::FxKeys(Shared& shared) : shared_(shared)
{
    for (const auto* set : fx::effectParamSets())
    {
        if (set == nullptr || set->featureFlag == "fx.test")
            continue;
        for (const auto& slotDef : kSlotDefs)
        {
            const auto bit = slotDef.bit;
            if ((set->slotMask & bit) == 0)
                continue;
            const std::string head = std::string(slotDef.prefix) + "." + std::string(set->effect) + ".";
            for (const auto& d : set->params)
            {
                for (int div = 0; div < (fx::hasSync(d.family) ? 2 : 1); ++div)
                {
                    const fx::Grid g = div ? (d.sync.span() > 0 ? d.sync : fx::syncGrid(d.family)) : d.free;
                    const float span = static_cast<float>(g.span() > 0 ? g.span() : 1);
                    Entry e;
                    e.slot = slotDef.legacySlot;
                    e.target = slotDef.target;
                    e.busIndex = slotDef.busIndex;
                    e.unitIndex = slotDef.unitIndex;
                    e.bit = bit;
                    e.effect = set->effect;
                    e.def = &d;
                    e.div = div != 0;
                    const float def = fx::defaultFor(d, bit);
                    e.defaultValue = e.div ? fx::convertSync(def, d.family, true, 120.0) : def;
                    const bool ducker = d.family == fx::Family::DuckerAttack || d.family == fx::Family::DuckerRelease;
                    e.spec.label = e.div && ! ducker ? std::string_view("DIV") : d.label;
                    e.spec.kind = gui::ColumnSpec::Kind::Continuous;
                    e.spec.minValue = 0;
                    e.spec.maxValue = 1;
                    e.spec.lockable =
                        (slotDef.target == domain::ChainTarget::Track && slotDef.unitIndex < 2); // FX-078 / FX-094
                    e.spec.bipolar = d.bipolar && ! e.div;
                    e.spec.coarseStep =
                        static_cast<float>(fx::coarseMultiplier(g, d.family, e.defaultValue, e.div, false)) / span;
                    e.spec.fineStep = 1.0f / span;
                    e.spec.format = &formatKnob;
                    auto [it, fresh] = entries_.emplace(head + std::string(d.key) + (div ? ".div" : ""), e);
                    if (fresh)
                        it->second.spec.ctx = &it->second;
                }
            }
            for (const auto& o : set->options)
            {
                Entry e;
                e.slot = slotDef.legacySlot;
                e.target = slotDef.target;
                e.busIndex = slotDef.busIndex;
                e.unitIndex = slotDef.unitIndex;
                e.bit = bit;
                e.effect = set->effect;
                e.opt = &o;
                e.defaultValue =
                    bit == fx::kSlotSend ? o.defSend : (bit == fx::kSlotMaster ? o.defMaster : o.defInsert);
                e.spec.label = o.label;
                e.spec.kind = o.enumLabels.empty() ? gui::ColumnSpec::Kind::Bool : gui::ColumnSpec::Kind::Enum;
                e.spec.minValue = 0;
                e.spec.maxValue = o.enumLabels.empty() ? 1.0f : static_cast<float>(o.enumLabels.size() - 1);
                e.spec.format = &formatOption;
                auto [it, fresh] = entries_.emplace(head + std::string(o.key), e);
                if (fresh)
                    it->second.spec.ctx = &it->second;
            }
        }
    }
}

const Entry* FxKeys::find(std::string_view key) const
{
    const auto it = entries_.find(key);
    return it == entries_.end() ? nullptr : &it->second;
}

const gui::ColumnSpec* FxKeys::spec(std::string_view key) const
{
    const auto* e = find(key);
    return e != nullptr ? &e->spec : nullptr;
}

float FxKeys::defaultOf(std::string_view key) const
{
    const auto* e = find(key);
    return e != nullptr ? e->defaultValue : 0.0f;
}

int FxKeys::knobOf(std::string_view key) const
{
    const auto* e = find(key);
    return e != nullptr && e->def != nullptr ? e->def->k : -1;
}

std::string_view FxKeys::effectOf(std::string_view key) const
{
    const auto* e = find(key);
    return e != nullptr ? e->effect : std::string_view{};
}

int FxKeys::slotOf(std::string_view key) const
{
    const auto* e = find(key);
    return e != nullptr ? e->slot : -1;
}

int FxKeys::trackUnitOf(std::string_view key) const
{
    const auto* e = find(key);
    return e != nullptr && e->target == domain::ChainTarget::Track ? e->unitIndex : -1;
}

float FxKeys::get(std::string_view key, std::uint16_t scope) const
{
    const auto* e = find(key);
    if (e == nullptr)
        return 0;
    int scene = 0;
    const auto addr = addressFor(*e, scope, scene);
    const auto& s = e->slot >= 0 ? domain::fxSlotOf(shared_.project(), e->slot, scene, scope & (base::kTracks - 1))
                                 : domain::chainSlotOf(shared_.project(), scene, addr);
    if (engine::fxbank::effectIdOf(s.type) != e->effect)
        return e->defaultValue; // another effect holds the slot
    if (e->def != nullptr)
    {
        // k is 0–5: kKnobs is not a power of two, so it cannot be a mask (k & 5 read knob 4 as knob 2, 3 as 1).
        const int k = e->def->k;
        return k >= 0 && k < base::kKnobs ? static_cast<float>(s.params[static_cast<std::size_t>(k)]) : e->defaultValue;
    }
    return static_cast<float>(domain::fxOptionValue(s, e->opt->key));
}

void FxKeys::set(std::string_view key, std::uint16_t scope, float value)
{
    const auto* e = find(key);
    if (e == nullptr)
        return;
    int scene = 0;
    const auto addr = addressFor(*e, scope, scene);
    const int track = scope & (base::kTracks - 1);
    const auto& s = e->slot >= 0 ? domain::fxSlotOf(shared_.project(), e->slot, scene, track)
                                 : domain::chainSlotOf(shared_.project(), scene, addr);
    if (engine::fxbank::effectIdOf(s.type) != e->effect)
        return;
    if (e->slot >= 0)
    {
        if (e->def != nullptr)
            domain::setFxKnob(shared_.bus(), e->slot, scene, track, e->def->k,
                              static_cast<double>(e->spec.clamp(value)));
        else
            domain::setFxOption(shared_.bus(), e->slot, scene, track, e->opt->key,
                                static_cast<int>(std::lround(e->spec.clamp(value))));
        return;
    }
    if (e->def != nullptr)
        domain::setChainFxKnob(shared_.bus(), scene, addr, e->def->k, static_cast<double>(e->spec.clamp(value)));
    else
        domain::setChainFxOption(shared_.bus(), scene, addr, e->opt->key,
                                 static_cast<int>(std::lround(e->spec.clamp(value))));
}

bool FxKeys::lockOf(std::string_view key, std::uint16_t scope, int step, float& value) const
{
    const auto* e = find(key);
    if (e == nullptr || e->def == nullptr || (e->slot != 0 && e->slot != 1) || step < 1 ||
        step > base::kStepsPerPattern)
        return false;
    const auto& pat = shared_.project()
                          .scenes[static_cast<std::size_t>(scope >> 4 & (base::kScenes - 1))]
                          .patterns[static_cast<std::size_t>(shared_.pattern())];
    const auto* l = pat.lock(step - 1, scope & (base::kTracks - 1), lockSlotOf(e->slot, e->def->k));
    if (l == nullptr)
        return false;
    value = static_cast<float>(l->value);
    return true;
}

void FxKeys::setLock(std::string_view key, std::uint16_t scope, int step, float value)
{
    const auto* e = find(key);
    if (e == nullptr || e->def == nullptr || (e->slot != 0 && e->slot != 1) || step < 1 ||
        step > base::kStepsPerPattern || ! std::isfinite(value))
        return;
    const auto sceneIdx = base::SceneIndex{scope >> 4 & (base::kScenes - 1)};
    const auto patIdx = base::PatternIndex{shared_.pattern()};
    const auto trackIdx = base::TrackIndex{scope & (base::kTracks - 1)};
    const auto slot = lockSlotOf(e->slot, e->def->k);
    edit::SetStepLock::Lock lock{};
    lock.value = static_cast<double>(e->spec.clamp(value));
    const auto* st = shared_.ctx.state();
    const std::uint16_t heldMask = st != nullptr ? st->effectiveStepHeldMask() : std::uint16_t{0};
    if (std::popcount(heldMask) > 1 && ! shared_.bus().inGroup())
    {
        const int barOffset = (st->shownBar & 3) * (base::kStepsPerPattern / 4);
        shared_.bus().beginGroup("MULTI-STEP LOCK");
        for (int k = 0; k < base::kPads; ++k)
        {
            if (((heldMask >> k) & 1u) == 0u)
                continue;
            const edit::StepAt at{sceneIdx, patIdx, trackIdx, barOffset + k};
            shared_.bus().execute(std::make_unique<edit::SetStepLock>(at, slot, lock));
        }
        shared_.bus().endGroup();
        return;
    }
    const edit::StepAt at{sceneIdx, patIdx, trackIdx, step - 1};
    shared_.bus().execute(std::make_unique<edit::SetStepLock>(at, slot, lock));
}

std::string_view FxKeys::knobKey(int slot, const fx::EffectDescriptor& d, std::string_view param, bool sync) const
{
    (void)d;
    if (param.size() < 3 || param.substr(0, 3) != "fx.")
        return {};
    StackKey k;
    if (! k.append(kPrefixes[slot & 3]) || ! k.appendDot(param.substr(3)))
        return {};
    if (sync)
    {
        const std::size_t baseLen = k.len;
        if (k.append(".div"))
            if (const auto it = entries_.find(k.view()); it != entries_.end())
                return it->first;
        k.len = baseLen;
    }
    const auto it = entries_.find(k.view());
    return it == entries_.end() ? std::string_view{} : std::string_view(it->first);
}

std::string_view FxKeys::keyOfKnob(int slot, std::string_view effect, int k, bool sync) const
{
    std::string_view plain;
    for (const auto& [key, e] : entries_)
        if (e.slot >= 0 && e.slot == (slot & 3) && e.def != nullptr && e.def->k == k && e.effect == effect)
        {
            if (e.div == sync)
                return key;
            if (! e.div)
                plain = key;
        }
    return plain;
}

std::string_view FxKeys::keyOfChainKnob(domain::ChainTarget target, int busIndex, int unitIndex,
                                        std::string_view effect, int k, bool sync) const
{
    const int wantedBus = (target == domain::ChainTarget::Send) ? (busIndex & 1) : 0;
    std::string_view plain;
    for (const auto& [key, e] : entries_)
        if (e.target == target && e.busIndex == wantedBus && e.unitIndex == unitIndex && e.def != nullptr &&
            e.def->k == k && e.effect == effect)
        {
            if (e.div == sync)
                return key;
            if (! e.div)
                plain = key;
        }
    return plain;
}

std::string_view FxKeys::optionKey(int slot, std::string_view option) const
{
    if (option.size() < 3 || option.substr(0, 3) != "fx.")
        return {};
    StackKey k;
    if (! k.append(kPrefixes[slot & 3]) || ! k.appendDot(option.substr(3)))
        return {};
    const auto it = entries_.find(k.view());
    return it == entries_.end() ? std::string_view{} : std::string_view(it->first);
}

std::string_view FxKeys::knobKey(const domain::ChainAddress& addr, const fx::EffectDescriptor&, std::string_view param,
                                 bool sync) const
{
    if (param.size() < 3 || param.substr(0, 3) != "fx.")
        return {};
    const SlotDef* slotDef =
        findSlotDef(addr.target, static_cast<int>(addr.busIndex), static_cast<int>(addr.unitIndex));
    if (slotDef == nullptr)
        return {};
    StackKey k;
    if (! k.append(slotDef->prefix) || ! k.appendDot(param.substr(3)))
        return {};
    if (sync)
    {
        const std::size_t baseLen = k.len;
        if (k.append(".div"))
            if (const auto it = entries_.find(k.view()); it != entries_.end())
                return it->first;
        k.len = baseLen;
    }
    const auto it = entries_.find(k.view());
    return it == entries_.end() ? std::string_view{} : std::string_view(it->first);
}

std::string_view FxKeys::optionKey(const domain::ChainAddress& addr, std::string_view option) const
{
    if (option.size() < 3 || option.substr(0, 3) != "fx.")
        return {};
    const SlotDef* slotDef =
        findSlotDef(addr.target, static_cast<int>(addr.busIndex), static_cast<int>(addr.unitIndex));
    if (slotDef == nullptr)
        return {};
    StackKey k;
    if (! k.append(slotDef->prefix) || ! k.appendDot(option.substr(3)))
        return {};
    const auto it = entries_.find(k.view());
    return it == entries_.end() ? std::string_view{} : std::string_view(it->first);
}

void FxKeys::fillSlotPages(domain::ChainTarget target, int unitIndex, const fx::EffectDescriptor& d, bool sync,
                           std::array<std::string_view, base::kKnobs>& p1,
                           std::array<std::string_view, base::kKnobs>& p2, int& pageCount) const
{
    fillSlotPages(target, 0, unitIndex, d, sync, p1, p2, pageCount);
}

void FxKeys::fillSlotPages(domain::ChainTarget target, int busIndex, int unitIndex, const fx::EffectDescriptor& d,
                           bool sync, std::array<std::string_view, base::kKnobs>& p1,
                           std::array<std::string_view, base::kKnobs>& p2, int& pageCount) const
{
    p1 = {};
    p2 = {};
    pageCount = 1;
    const SlotDef* slotDef = findSlotDef(target, busIndex, unitIndex);
    if (slotDef == nullptr)
        return;

    auto lookupWithSync = [&](StackKey& k) -> std::string_view
    {
        if (sync)
        {
            const std::size_t baseLen = k.len;
            if (k.append(".div"))
                if (const auto it = entries_.find(k.view()); it != entries_.end())
                    return it->first;
            k.len = baseLen;
        }
        const auto it = entries_.find(k.view());
        return it == entries_.end() ? std::string_view{} : std::string_view(it->first);
    };

    auto lookupKnob = [&](std::string_view paramId) -> std::string_view
    {
        if (paramId.size() < 3 || paramId.substr(0, 3) != "fx.")
            return {};
        StackKey k;
        if (! k.append(slotDef->prefix) || ! k.appendDot(paramId.substr(3)))
            return {};
        return lookupWithSync(k);
    };

    auto lookupOption = [&](std::string_view optId) -> std::string_view
    {
        if (optId.size() < 3 || optId.substr(0, 3) != "fx.")
            return {};
        StackKey k;
        if (! k.append(slotDef->prefix) || ! k.appendDot(optId.substr(3)))
            return {};
        const auto it = entries_.find(k.view());
        return it == entries_.end() ? std::string_view{} : std::string_view(it->first);
    };

    for (int n = 0; n < base::kKnobs; ++n)
        p1[static_cast<std::size_t>(n)] = lookupKnob(d.params[static_cast<std::size_t>(n)]);

    int p2Idx = 0;
    const auto* set = fx::effectParams(d.id, slotDef->bit);
    if (set != nullptr)
    {
        for (std::size_t i = base::kKnobs; i < set->params.size() && p2Idx < base::kKnobs; ++i)
        {
            StackKey k;
            if (! k.append(slotDef->prefix) || ! k.appendDot(d.id) || ! k.appendDot(set->params[i].key))
                continue;
            const std::string_view resolved = lookupWithSync(k);
            if (! resolved.empty())
                p2[static_cast<std::size_t>(p2Idx++)] = resolved;
        }
    }

    if (! d.options.empty())
    {
        for (const auto opt : d.options)
        {
            if (p2Idx >= base::kKnobs)
                break;
            const auto key = lookupOption(opt);
            if (! key.empty())
                p2[static_cast<std::size_t>(p2Idx++)] = key;
        }
    }
    else if (set != nullptr)
    {
        for (const auto& opt : set->options)
        {
            if (p2Idx >= base::kKnobs)
                break;
            StackKey k;
            if (! k.append(slotDef->prefix) || ! k.appendDot(d.id) || ! k.appendDot(opt.key))
                continue;
            const auto it = entries_.find(k.view());
            if (it != entries_.end())
                p2[static_cast<std::size_t>(p2Idx++)] = it->first;
        }
    }

    if (p2Idx > 0)
        pageCount = 2;
}
} // namespace app::track
