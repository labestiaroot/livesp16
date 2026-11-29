#include "app/views/track/FxKeys.h"

#include "app/views/track/TrackShared.h"
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/fx/FxModel.h"
#include "fx/EffectDescriptor.h"
#include "fx/Knobs.h"
#include "model/Project.h"

#include <cmath>
#include <cstdio>
#include <memory>

namespace app::track
{
namespace
{
using Entry = FxKeys::Entry;
constexpr std::string_view kPrefixes[] = {"fx1", "fx2", "send", "master"};
constexpr std::uint8_t kBits[] = {fx::kSlotInsert, fx::kSlotInsert, fx::kSlotSend, fx::kSlotMaster};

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
    const int n = std::snprintf(buf, static_cast<std::size_t>(size), "%.*s", static_cast<int>(label.size()), label.data());
    return n < 0 ? 0 : (n < size ? n : size - 1);
}

model::LockSlot lockSlotOf(int slot, int k) noexcept
{
    const int first = static_cast<int>(slot == 0 ? model::LockSlot::Fx1P1 : model::LockSlot::Fx2P1);
    return static_cast<model::LockSlot>(first + k);
}
} // namespace

FxKeys::FxKeys(Shared& shared) : shared_(shared)
{
    for (const auto* set : fx::effectParamSets())
    {
        if (set == nullptr || set->featureFlag == "fx.test")
            continue;
        for (int s = 0; s < 4; ++s)
        {
            const auto bit = kBits[s];
            if ((set->slotMask & bit) == 0)
                continue;
            const std::string head = std::string(kPrefixes[s]) + "." + std::string(set->effect) + ".";
            for (const auto& d : set->params)
            {
                for (int div = 0; div < (fx::hasSync(d.family) ? 2 : 1); ++div)
                {
                    const fx::Grid g = div ? (d.sync.span() > 0 ? d.sync : fx::syncGrid(d.family)) : d.free;
                    const float span = static_cast<float>(g.span() > 0 ? g.span() : 1);
                    Entry e;
                    e.slot = s;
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
                    e.spec.lockable = bit == fx::kSlotInsert; // FX-078 / FX-094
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
                e.slot = s;
                e.bit = bit;
                e.effect = set->effect;
                e.opt = &o;
                e.defaultValue = bit == fx::kSlotSend ? o.defSend : (bit == fx::kSlotMaster ? o.defMaster : o.defInsert);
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
    return e != nullptr ? e->effect : std::string_view {};
}

int FxKeys::slotOf(std::string_view key) const
{
    const auto* e = find(key);
    return e != nullptr ? e->slot : -1;
}

float FxKeys::get(std::string_view key, std::uint16_t scope) const
{
    const auto* e = find(key);
    if (e == nullptr)
        return 0;
    const auto& s = domain::fxSlotOf(shared_.project(), e->slot, scope >> 4 & (base::kScenes - 1),
                                     scope & (base::kTracks - 1));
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
    const int scene = scope >> 4 & (base::kScenes - 1), track = scope & (base::kTracks - 1);
    const auto& s = domain::fxSlotOf(shared_.project(), e->slot, scene, track);
    if (engine::fxbank::effectIdOf(s.type) != e->effect)
        return;
    if (e->def != nullptr)
        domain::setFxKnob(shared_.bus(), e->slot, scene, track, e->def->k, static_cast<double>(e->spec.clamp(value)));
    else
        domain::setFxOption(shared_.bus(), e->slot, scene, track, e->opt->key,
                            static_cast<int>(std::lround(e->spec.clamp(value))));
}

bool FxKeys::lockOf(std::string_view key, std::uint16_t scope, int step, float& value) const
{
    const auto* e = find(key);
    if (e == nullptr || e->def == nullptr || e->bit != fx::kSlotInsert || step < 1 || step > base::kStepsPerPattern)
        return false;
    const auto& pat = shared_.project().scenes[static_cast<std::size_t>(scope >> 4 & (base::kScenes - 1))]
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
    if (e == nullptr || e->def == nullptr || e->bit != fx::kSlotInsert || step < 1 || step > base::kStepsPerPattern)
        return;
    const edit::StepAt at {base::SceneIndex {scope >> 4 & (base::kScenes - 1)}, base::PatternIndex {shared_.pattern()},
                           base::TrackIndex {scope & (base::kTracks - 1)}, step - 1};
    edit::SetStepLock::Lock lock {};
    lock.value = static_cast<double>(e->spec.clamp(value));
    shared_.bus().execute(std::make_unique<edit::SetStepLock>(at, lockSlotOf(e->slot, e->def->k), lock));
}

std::string_view FxKeys::knobKey(int slot, const fx::EffectDescriptor& d, std::string_view param, bool sync) const
{
    if (param.substr(0, 3) != "fx.")
        return {};
    std::string k = std::string(kPrefixes[slot & 3]) + "." + std::string(param.substr(3));
    if (sync)
        if (const auto it = entries_.find(k + ".div"); it != entries_.end())
            return it->first;
    (void) d;
    const auto it = entries_.find(k);
    return it == entries_.end() ? std::string_view {} : std::string_view(it->first);
}

std::string_view FxKeys::keyOfKnob(int slot, std::string_view effect, int k, bool sync) const
{
    std::string_view plain;
    for (const auto& [key, e] : entries_)
        if (e.slot == (slot & 3) && e.def != nullptr && e.def->k == k && e.effect == effect)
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
    if (option.substr(0, 3) != "fx.")
        return {};
    const auto it = entries_.find(std::string(kPrefixes[slot & 3]) + "." + std::string(option.substr(3)));
    return it == entries_.end() ? std::string_view {} : std::string_view(it->first);
}
} // namespace app::track
