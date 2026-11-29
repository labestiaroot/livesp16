#include "edit/ChangeSet.h"

#include <algorithm>

namespace edit
{
void ChangeSet::merge(const ChangeSet& other)
{
    params_.insert(params_.end(), other.params_.begin(), other.params_.end());
    structural_.insert(structural_.end(), other.structural_.begin(), other.structural_.end());
}

void ChangeSet::clear() noexcept
{
    params_.clear();
    structural_.clear();
}

void ChangeSet::normalise()
{
    std::sort(params_.begin(), params_.end());
    params_.erase(std::unique(params_.begin(), params_.end()), params_.end());
    std::sort(structural_.begin(), structural_.end());
    structural_.erase(std::unique(structural_.begin(), structural_.end()), structural_.end());
}

bool ChangeSet::touches(params::ParamId id) const noexcept
{
    return std::any_of(params_.begin(), params_.end(), [id](const ParamChange& c) { return c.id == id; });
}

bool ChangeSet::touches(Structure kind) const noexcept
{
    return std::any_of(structural_.begin(), structural_.end(),
                       [kind](const StructuralChange& c) { return c.kind == kind; });
}

DirtyChunks ChangeSet::dirty() const noexcept
{
    DirtyChunks d;
    const auto scene = [&d](base::Scope s)
    {
        if (s.scene.valid())
            d.scenes.set(static_cast<std::size_t>(s.scene.value()));
        else
            d.project = true;
    };
    for (const auto& c : params_)
    {
        if (params::spec(c.id).scope == params::ParamScope::Project)
            d.project = true;
        else
            scene(c.scope);
    }
    for (const auto& c : structural_)
    {
        if (c.kind == Structure::Project)
            d.merge(DirtyChunks::all());
        else
            scene(c.scope);
    }
    return d;
}
} // namespace edit
