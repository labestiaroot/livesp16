#include "app/ModelParamSource.h"

#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/core/Columns.h"
#include "model/Project.h"
#include "params/Params.h"

#include <memory>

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

bool ModelParamSource::lockOf(std::string_view key, std::uint16_t scope, int step, float& value) const
{
    const auto* p = params::find(key);
    if (p == nullptr)
        return fallback_ != nullptr && fallback_->lockOf(key, scope, step, value);
    if (! p->lockSlot || pattern_ == nullptr || step < 1 || step > base::kStepsPerPattern)
        return false;
    const auto s = scopeOf(*p, scope);
    if (! s.isTrack())
        return false;
    const auto& pat = bus_.project()
                          .scenes[static_cast<std::size_t>(s.scene.value())]
                          .patterns[static_cast<std::size_t>(*pattern_ & (base::kPatterns - 1))];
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
    if (! p->lockSlot || pattern_ == nullptr || step < 1 || step > base::kStepsPerPattern)
        return;
    const auto s = scopeOf(*p, scope);
    if (! s.isTrack())
        return;
    edit::StepAt at{s.scene, base::PatternIndex{*pattern_ & (base::kPatterns - 1)}, s.track, step - 1};
    edit::SetStepLock::Lock lock;
    lock.value = p->clamp(static_cast<double>(value));
    bus_.execute(std::make_unique<edit::SetStepLock>(at, *p->lockSlot, lock));
}
} // namespace app
