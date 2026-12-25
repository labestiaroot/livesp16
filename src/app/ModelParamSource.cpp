#include "app/ModelParamSource.h"

#include "domain/Performer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "fx/Knobs.h"
#include "gui/core/Columns.h"
#include "model/Project.h"
#include "params/Params.h"

#include <array>
#include <cmath>
#include <memory>
#include <utility>

namespace app
{
namespace
{
base::Scope scopeOf(const params::ParamSpec& p, std::uint16_t gui) noexcept
{
    const base::SceneIndex scene{(gui >> 4) & (base::kScenes - 1)};
    switch (p.scope)
    {
    case params::ParamScope::Project:
        return base::Scope::project();
    case params::ParamScope::Scene:
        return base::Scope::ofScene(scene);
    case params::ParamScope::Track:
        break;
    }
    return base::Scope::ofTrack(scene, base::TrackIndex{gui & (base::kTracks - 1)});
}

bool resolveLockTarget(std::string_view key, std::uint16_t scope, base::Scope& outScope,
                       model::LockSlot& outSlot) noexcept
{
    if (const auto* p = params::find(key); p != nullptr)
    {
        if (! p->lockSlot)
            return false;
        const auto s = scopeOf(*p, scope);
        if (! s.isTrack())
            return false;
        outScope = s;
        outSlot = *p->lockSlot;
        return true;
    }
    const bool fx1 = key.starts_with("fx1.");
    const bool fx2 = key.starts_with("fx2.");
    if (! fx1 && ! fx2)
        return false;
    const std::string_view rest = key.substr(4);
    const std::size_t dot = rest.find('.');
    if (dot == std::string_view::npos || dot == 0 || dot + 1 >= rest.size())
        return false;
    const std::string_view effect = rest.substr(0, dot);
    std::string_view param = rest.substr(dot + 1);
    if (param.size() > 4 && param.ends_with(".div"))
        param.remove_suffix(4);
    const auto* set = fx::effectParams(effect, fx::kSlotInsert);
    if (set == nullptr)
        return false;
    for (const auto& d : set->params)
    {
        if (d.key == param && d.k >= 0 && d.k < base::kKnobs)
        {
            outScope = base::Scope::ofTrack(base::SceneIndex{(scope >> 4) & (base::kScenes - 1)},
                                            base::TrackIndex{scope & (base::kTracks - 1)});
            const int first = static_cast<int>(fx1 ? model::LockSlot::Fx1P1 : model::LockSlot::Fx2P1);
            outSlot = static_cast<model::LockSlot>(first + d.k);
            return true;
        }
    }
    return false;
}
} // namespace

const gui::ColumnSpec* ModelParamSource::spec(std::string_view key) const
{
    if (const auto* c = gui::columns::find(key))
        return c;
    return fallback_ != nullptr ? fallback_->spec(key) : nullptr;
}

std::uint64_t ModelParamSource::revision() const noexcept
{
    return bus_.revision();
}

float ModelParamSource::get(std::string_view key, std::uint16_t scope) const
{
    const auto* p = params::find(key);
    if (p == nullptr)
        return fallback_ != nullptr ? fallback_->get(key, scope) : 0.0f;
    const auto v = params::get(bus_.project(), p->id, scopeOf(*p, scope));
    return static_cast<float>(v ? *v : p->defaultValue);
}

void ModelParamSource::set(std::string_view key, std::uint16_t scope, float value)
{
    if (interceptor_ && interceptor_(key, scope))
        return;
    const auto* p = params::find(key);
    if (p == nullptr)
    {
        if (fallback_ != nullptr)
            fallback_->set(key, scope, value);
        return;
    }
    const auto s = scopeOf(*p, scope);
    const auto now = params::get(bus_.project(), p->id, s);
    const double v = p->clamp(static_cast<double>(value));
    if (now && *now == v)
        return; // no command for no change (an encoder at its end stop)
    bus_.execute(std::make_unique<edit::SetParam>(p->id, s, v));
}

bool ModelParamSource::resolvePatternIndex(int scene, int& outPattern) const noexcept
{
    if (patternForScene_)
    {
        outPattern = patternForScene_(scene) & (base::kPatterns - 1);
        return true;
    }
    if (pattern_ != nullptr)
    {
        outPattern = *pattern_ & (base::kPatterns - 1);
        return true;
    }
    return false;
}

bool ModelParamSource::lockOf(std::string_view key, std::uint16_t scope, int step, float& value) const
{
    const auto* p = params::find(key);
    if (p == nullptr)
        return fallback_ != nullptr && fallback_->lockOf(key, scope, step, value);
    if (! p->lockSlot || step < 1 || step > base::kStepsPerPattern)
        return false;
    const auto s = scopeOf(*p, scope);
    if (! s.isTrack())
        return false;
    int patIdx = 0;
    if (! resolvePatternIndex(s.scene.value(), patIdx))
        return false;
    const auto& pat =
        bus_.project().scenes[static_cast<std::size_t>(s.scene.value())].patterns[static_cast<std::size_t>(patIdx)];
    const auto* l = pat.lock(step - 1, s.track.value(), *p->lockSlot);
    if (l == nullptr)
        return false;
    value = static_cast<float>(l->value);
    return true;
}

void ModelParamSource::setLock(std::string_view key, std::uint16_t scope, int step, float value)
{
    const auto* p = params::find(key);
    if (p == nullptr)
    {
        if (fallback_ != nullptr)
            fallback_->setLock(key, scope, step, value);
        return;
    }
    if (! p->lockSlot || step < 1 || step > base::kStepsPerPattern)
        return;
    const auto s = scopeOf(*p, scope);
    if (! s.isTrack())
        return;
    int patIdx = 0;
    if (! resolvePatternIndex(s.scene.value(), patIdx))
        return;
    edit::StepAt at{s.scene, base::PatternIndex{patIdx}, s.track, step - 1};
    edit::SetStepLock::Lock lock;
    const auto& pat =
        bus_.project().scenes[static_cast<std::size_t>(s.scene.value())].patterns[static_cast<std::size_t>(patIdx)];
    if (const auto* existing = pat.lock(step - 1, s.track.value(), *p->lockSlot); existing != nullptr)
        lock.change = existing->change;
    lock.value = p->clamp(static_cast<double>(value));
    bus_.execute(std::make_unique<edit::SetStepLock>(at, *p->lockSlot, lock));
}

bool ModelParamSource::setLockMulti(std::string_view key, std::uint16_t scope, std::uint64_t stepMask, float value)
{
    if (key.empty() || stepMask == 0u || ! std::isfinite(value))
        return false;
    const auto* p = params::find(key);
    if (p == nullptr)
    {
        if (fallback_ == nullptr)
            return false;
        const auto* sp = fallback_->spec(key);
        if (sp == nullptr || ! sp->lockable)
            return false;
        const bool ownGroup = ! bus_.inGroup();
        if (ownGroup)
            bus_.beginGroup("MULTI-STEP LOCK");
        for (int step0 = 0; step0 < base::kStepsPerPattern; ++step0)
            if (((stepMask >> step0) & std::uint64_t{1}) != 0u)
                fallback_->setLock(key, scope, step0 + 1, value);
        if (ownGroup)
            bus_.endGroup();
        return true;
    }
    if (! p->lockSlot)
        return false;
    const auto s = scopeOf(*p, scope);
    if (! s.isTrack())
        return false;
    int patVal = 0;
    if (! resolvePatternIndex(s.scene.value(), patVal))
        return false;
    const base::PatternIndex patIdx{patVal};
    const auto& pat =
        bus_.project().scenes[static_cast<std::size_t>(s.scene.value())].patterns[static_cast<std::size_t>(patVal)];
    const double clamped = p->clamp(static_cast<double>(value));
    const bool ownGroup = ! bus_.inGroup();
    if (ownGroup)
        bus_.beginGroup("MULTI-STEP LOCK");
    bool wrote = false;
    for (int step0 = 0; step0 < base::kStepsPerPattern; ++step0)
    {
        if (((stepMask >> step0) & std::uint64_t{1}) == 0u)
            continue;
        edit::StepAt at{s.scene, patIdx, s.track, step0};
        edit::SetStepLock::Lock lock;
        if (const auto* existing = pat.lock(step0, s.track.value(), *p->lockSlot); existing != nullptr)
            lock.change = existing->change;
        lock.value = clamped;
        if (bus_.execute(std::make_unique<edit::SetStepLock>(at, *p->lockSlot, lock)))
            wrote = true;
    }
    if (ownGroup)
        bus_.endGroup();
    return wrote;
}

std::uint8_t ModelParamSource::lockModeOf(std::string_view key, std::uint16_t scope, int step) const
{
    if (key.empty() || step < 1 || step > base::kStepsPerPattern)
        return 0;
    base::Scope s{};
    model::LockSlot slot = model::LockSlot::Count_;
    if (! resolveLockTarget(key, scope, s, slot))
        return fallback_ != nullptr ? fallback_->lockModeOf(key, scope, step) : std::uint8_t{0};
    int patIdx = 0;
    if (! resolvePatternIndex(s.scene.value(), patIdx))
        return 0;
    const auto& pat =
        bus_.project().scenes[static_cast<std::size_t>(s.scene.value())].patterns[static_cast<std::size_t>(patIdx)];
    const auto* l = pat.lock(step - 1, s.track.value(), slot);
    return l != nullptr ? static_cast<std::uint8_t>(l->change) : std::uint8_t{0};
}

bool ModelParamSource::cycleLockMode(std::string_view key, std::uint16_t scope, std::uint64_t stepMask, bool allowRing,
                                     std::uint8_t* outMode)
{
    if (key.empty() || stepMask == 0u)
        return false;
    base::Scope s{};
    model::LockSlot slot = model::LockSlot::Count_;
    if (! resolveLockTarget(key, scope, s, slot))
        return fallback_ != nullptr && fallback_->cycleLockMode(key, scope, stepMask, allowRing, outMode);
    int patVal = 0;
    if (! resolvePatternIndex(s.scene.value(), patVal))
        return false;
    const base::PatternIndex patIdx{patVal};
    const auto& pat = bus_.project()
                          .scenes[static_cast<std::size_t>(s.scene.value())]
                          .patterns[static_cast<std::size_t>(patIdx.value())];
    std::array<std::pair<int, double>, base::kStepsPerPattern> locked{};
    int count = 0;
    model::LockChange firstMode = model::LockChange::Revert;
    for (int step0 = 0; step0 < base::kStepsPerPattern; ++step0)
    {
        if (((stepMask >> step0) & std::uint64_t{1}) == 0u)
            continue;
        const auto* l = pat.lock(step0, s.track.value(), slot);
        if (l == nullptr)
            continue;
        if (count == 0)
            firstMode = l->change;
        locked[static_cast<std::size_t>(count++)] = {step0, l->value};
    }
    if (count == 0)
        return false;
    const model::LockChange nextMode = domain::nextLockChange(firstMode, allowRing);
    const bool ownGroup = ! bus_.inGroup();
    if (ownGroup)
        bus_.beginGroup("LOCK MODE");
    bool wrote = false;
    for (int i = 0; i < count; ++i)
    {
        const auto& [step0, val] = locked[static_cast<std::size_t>(i)];
        const edit::StepAt at{s.scene, patIdx, s.track, step0};
        const edit::SetStepLock::Lock lock{val, nextMode};
        if (bus_.execute(std::make_unique<edit::SetStepLock>(at, slot, lock, edit::Coalesce::No)))
            wrote = true;
    }
    if (ownGroup)
        bus_.endGroup();
    if (wrote && outMode != nullptr)
        *outMode = static_cast<std::uint8_t>(nextMode);
    return wrote;
}
} // namespace app
