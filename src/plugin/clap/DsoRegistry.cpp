#include "plugin/clap/DsoRegistry.h"

#include <clap/version.h>

namespace plugin::clap
{
const void* Dso::factory(const char* id) const noexcept
{
    return entry_ != nullptr && entry_->get_factory != nullptr ? entry_->get_factory(id) : nullptr;
}

DsoRegistry::~DsoRegistry()
{
    std::lock_guard lock(mutex_);
    for (auto& [path, dso] : dsos_)
        if (dso->entry_ != nullptr && dso->entry_->deinit != nullptr)
            dso->entry_->deinit();
    dsos_.clear(); // DynLib closes
}

base::Result<Dso*> DsoRegistry::acquire(const std::string& path)
{
    std::lock_guard lock(mutex_);
    if (auto it = dsos_.find(path); it != dsos_.end())
        return it->second.get();
    if (auto it = failed_.find(path); it != failed_.end())
        return it->second;

    auto fail = [&](std::string message, std::string detail) -> base::Result<Dso*> {
        base::Error e {std::move(message), std::move(detail)};
        failed_[path] = e;
        return e;
    };
    auto lib = base::os::DynLib::open(path);
    if (! lib)
        return fail("The plug-in file does not load", lib.error().detail);
    auto dso = std::make_unique<Dso>();
    dso->path_ = path;
    dso->lib_ = std::move(lib.value());
    dso->entry_ = static_cast<const clap_plugin_entry_t*>(dso->lib_.symbol("clap_entry"));
    if (dso->entry_ == nullptr)
        return fail("Not a CLAP plug-in (no clap_entry)", path);
    if (! clap_version_is_compatible(dso->entry_->clap_version))
        return fail("The plug-in needs a newer CLAP version", path);
    if (dso->entry_->init == nullptr || dso->entry_->get_factory == nullptr || dso->entry_->deinit == nullptr)
        return fail("The plug-in's clap_entry is incomplete", path);
    if (! dso->entry_->init(path.c_str()))
        return fail("The plug-in failed to initialise", path);
    dso->factory_ = static_cast<const clap_plugin_factory_t*>(dso->entry_->get_factory(CLAP_PLUGIN_FACTORY_ID));
    if (dso->factory_ == nullptr || dso->factory_->get_plugin_count == nullptr ||
        dso->factory_->get_plugin_descriptor == nullptr || dso->factory_->create_plugin == nullptr)
    {
        dso->entry_->deinit();
        return fail("The plug-in has no plug-in factory", path);
    }
    Dso* out = dso.get();
    dsos_.emplace(path, std::move(dso));
    return out;
}

void DsoRegistry::forget(const std::string& path)
{
    std::lock_guard lock(mutex_);
    failed_.erase(path);
}

std::size_t DsoRegistry::loaded() const
{
    std::lock_guard lock(mutex_);
    return dsos_.size();
}
} // namespace plugin::clap
