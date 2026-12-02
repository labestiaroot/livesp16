#include "app/PluginPresets.h"

#include "base/Log.h"

#include <algorithm>

namespace app
{
namespace
{
using plugin::clap::Instance;
using Kind = PluginPresets::Entry::Kind;

base::Result<std::unique_ptr<Instance>> freshCopy(const Instance& live)
{
    const auto& info = live.info();
    return Instance::create(live.registry(), info.path, info.id, live.role(), live.hostInfo());
}
} // namespace

std::vector<PluginPresets::Entry> PluginPresets::entries(PresetSlot& slot) const
{
    std::vector<Entry> out;
    auto* live = slot.instance();
    if (live == nullptr)
        return out;
    const auto& info = live->info();
    for (auto& name : users_.names(info.id))
    {
        Entry e;
        e.kind = Kind::User;
        e.name = std::move(name);
        out.push_back(std::move(e));
    }
    bool factory = false;
    if (live->canLoadPresets())
    {
        auto index = plugin::clap::BundledPresets::index(live->registry(), info.path, info.id);
        if (! index)
            APP_LOG_WARN("plugin", "%s: presets: %s", info.id.c_str(), index.error().message.c_str());
        else
            for (const auto& p : index.value().presets())
            {
                // A preset inside the plug-in needs its load key; each one once (PR #16).
                if (p.inPlugin() && p.loadKey.empty())
                    continue;
                Entry e;
                e.kind = Kind::Factory;
                e.name = p.name.empty() ? p.loadKey : p.name;
                e.ref = plugin::clap::presetRef(p);
                e.preset = p;
                if (std::none_of(out.begin(), out.end(), [&](const Entry& x) { return x.ref == e.ref; }))
                {
                    out.push_back(std::move(e));
                    factory = true;
                }
            }
    }
    if (! factory && ! live->params().empty())
    {
        Entry e;
        e.kind = Kind::Init;
        e.name = std::string(kInitName);
        out.push_back(std::move(e));
    }
    return out;
}

base::Result<bool> PluginPresets::save(PresetSlot& slot, const std::string& name, bool replace) const
{
    using R = base::Result<bool>;
    if (auto why = nameError(name); ! why.empty())
        return R::failure(why, name);
    auto* live = slot.instance();
    if (live == nullptr)
        return R::failure("No plug-in is loaded");
    if (! replace && users_.exists(live->info().id, name))
        return false; // asked before the state is taken (save() checks again under the folder's lock)
    auto state = live->saveSettledState();
    if (! state)
        return state.error();
    auto r = users_.save(live->info().id, name, state.value(), replace);
    if (! r || ! r.value())
        return r;
    // The slot names the preset now (with the case the file keeps: a save over another case keeps that name).
    std::string kept = name;
    for (auto& n : users_.names(live->info().id))
        if (presets::PresetFiles::sameName(n, name))
            kept = std::move(n);
    if (auto m = slot.saved(std::move(state.value()), {kept, model::PresetOrigin::User, {}, {}}, "SAVE PRESET"); ! m)
        APP_LOG_WARN("plugin", "%s: preset %s: %s", live->info().id.c_str(), kept.c_str(), m.error().message.c_str());
    return true;
}

base::Result<void> PluginPresets::remove(PresetSlot& slot, const std::string& name) const
{
    auto* live = slot.instance();
    if (live == nullptr)
        return base::Result<void>::failure("No plug-in is loaded");
    return users_.remove(live->info().id, name);
}

base::Result<bool> PluginPresets::rename(PresetSlot& slot, const std::string& from, const std::string& to) const
{
    using R = base::Result<bool>;
    if (auto why = nameError(to); ! why.empty())
        return R::failure(why, to);
    auto* live = slot.instance();
    if (live == nullptr)
        return R::failure("No plug-in is loaded");
    auto r = users_.rename(live->info().id, from, to);
    if (! r || ! r.value())
        return r;
    auto m = slot.mark();
    if (m.origin == model::PresetOrigin::User && presets::PresetFiles::sameName(m.name, from))
    {
        m.name = to;
        slot.rename(std::move(m), "RENAME PRESET");
    }
    return true;
}

bool PluginPresets::modified(PresetSlot& slot)
{
    const auto m = slot.mark();
    if (m.name.empty())
        return false;
    auto* live = slot.instance();
    return slot.stateId() != m.snapshot || (live != nullptr && live->stateDirty());
}

bool PluginPresets::current(const PresetSlot& slot, const Entry& e)
{
    const auto m = slot.mark();
    if (m.name.empty()) // a project from before the marks: the bundled preset it names
    {
        const std::string ref = slot.presetRef();
        return e.kind == Kind::Factory && ! ref.empty() && e.ref == ref;
    }
    switch (e.kind)
    {
    case Kind::User:
        return m.origin == model::PresetOrigin::User && presets::PresetFiles::sameName(m.name, e.name);
    case Kind::Factory:
        return m.origin == model::PresetOrigin::Factory && m.name == e.name;
    case Kind::Init:
        return m.origin == model::PresetOrigin::Init;
    }
    return false;
}

base::Result<void> PluginPresets::load(PresetSlot& slot, const Entry& entry) const
{
    using R = base::Result<void>;
    auto* live = slot.instance();
    if (live == nullptr)
        return R::failure("No plug-in is loaded");
    std::vector<std::byte> userState;
    if (entry.kind == Kind::User)
    {
        auto st = users_.read(live->info().id, entry.name);
        if (! st)
            return st.error();
        userState = std::move(st.value());
    }
    auto fresh = freshCopy(*live);
    if (! fresh)
        return fresh.error();
    auto& f = *fresh.value();
    std::vector<std::byte> after;
    std::string ref;
    switch (entry.kind)
    {
    case Kind::User:
        if (auto r = f.loadState(userState); ! r)
            return r;
        after = std::move(userState); // as saved (PR #16 kept the preset's state as it was)
        break;
    case Kind::Factory:
        if (auto r = plugin::clap::BundledPresets::load(f, entry.preset); ! r)
            return r;
        ref = entry.ref;
        break;
    case Kind::Init:
        break; // a new instance is at its parameters' defaults
    }
    if (entry.kind != Kind::User)
        if (auto st = f.saveState(); st) // inactive: nothing queued
            after = std::move(st.value());
    // What undo brings back: the live state with every edit still queued in it (none: a plug-in that cannot save
    // its state; undo then gives the state the project named).
    std::vector<std::byte> before;
    if (auto st = live->saveSettledState(); st)
        before = std::move(st.value());
    model::PresetMark mark;
    mark.name = entry.kind == Kind::Init ? std::string("INIT") : entry.name;
    mark.origin = entry.kind == Kind::User      ? model::PresetOrigin::User
                  : entry.kind == Kind::Factory ? model::PresetOrigin::Factory
                                                : model::PresetOrigin::Init;
    return slot.commit(std::move(before), std::move(fresh.value()), std::move(after), std::move(ref),
                       entry.kind == Kind::Init ? "INIT PRESET" : "LOAD PRESET", std::move(mark));
}
// ---- PresetSource ----
PresetSlot* PresetSource::bound(std::uint64_t token, std::string& message)
{
    auto* live = bound_ != nullptr && token == token_ ? bound_->instance() : nullptr;
    if (live == nullptr || live->info().id != pluginId_)
    {
        message = "Plugin selection changed";
        return nullptr;
    }
    return bound_.get();
}

bool PresetSource::info(gui::PresetInfo& out) const
{
    auto slot = slot_ ? slot_() : nullptr;
    auto* live = slot != nullptr ? slot->instance() : nullptr;
    if (live == nullptr)
        return false;
    std::string name = live->info().name; // the plug-in's own name (the project's is shown while it is missing)
    if (name.empty())
        name = slot->pluginName();
    for (auto& c : name)
        if (c >= 'a' && c <= 'z')
            c = static_cast<char>(c - 'a' + 'A');
    out.target = std::move(name);
    out.chip = slot->chip();
    const auto m = slot->mark();
    out.name = m.name;
    if (m.name.empty()) // a project from before the marks: the bundled preset's name, when it names one
        if (const auto ref = slot->presetRef(); ! ref.empty())
            for (const auto& e : entries_)
                if (e.kind == Kind::Factory && e.ref == ref && live->info().id == pluginId_)
                    out.name = e.name;
    out.origin = m.origin == model::PresetOrigin::User   ? gui::PresetKind::User
                 : m.origin == model::PresetOrigin::Init ? gui::PresetKind::Init
                                                         : gui::PresetKind::Factory;
    out.modified = PluginPresets::modified(*slot);
    if (out.name.empty()) // named nothing yet (a plug-in just selected): INIT, modified once its state moved
    {
        out.name = "INIT";
        out.origin = gui::PresetKind::Init;
        out.modified = ! slot->stateId().empty() || live->stateDirty();
    }
    return true;
}

bool PresetSource::list(std::vector<gui::PresetItem>& out, std::uint64_t& token)
{
    using Item = gui::PresetItem;
    out.clear();
    ++token_;
    entries_.clear();
    pluginId_.clear();
    bound_ = slot_ ? slot_() : nullptr;
    auto* live = bound_ != nullptr ? bound_->instance() : nullptr;
    if (live == nullptr)
        return false;
    pluginId_ = live->info().id;
    entries_ = library_.entries(*bound_);
    for (const auto& e : entries_)
        out.push_back({e.name,
                       e.kind == Kind::User      ? Item::Kind::User
                       : e.kind == Kind::Factory ? Item::Kind::Factory
                                                 : Item::Kind::Init,
                       PluginPresets::current(*bound_, e)});
    token = token_;
    return true;
}

PresetSource::Saved PresetSource::save(std::uint64_t token, const std::string& name, bool replace, std::string& message)
{
    auto* slot = bound(token, message);
    if (slot == nullptr)
        return Saved::Failed;
    auto r = library_.save(*slot, name, replace);
    if (! r)
    {
        message = r.error().message;
        return Saved::Failed;
    }
    return r.value() ? Saved::Done : Saved::Exists;
}

bool PresetSource::load(std::uint64_t token, std::size_t index, std::string& message)
{
    auto* slot = bound(token, message);
    if (slot == nullptr)
        return false;
    if (index >= entries_.size())
    {
        message = "Plugin selection changed";
        return false;
    }
    auto r = library_.load(*slot, entries_[index]);
    if (! r)
        message = r.error().message;
    return r.ok();
}

bool PresetSource::remove(std::uint64_t token, std::size_t index, std::string& message)
{
    auto* slot = bound(token, message);
    if (slot == nullptr)
        return false;
    if (index >= entries_.size() || entries_[index].kind != Kind::User)
    {
        message = "Only your own presets can be deleted";
        return false;
    }
    auto r = library_.remove(*slot, entries_[index].name);
    if (! r)
        message = r.error().message;
    return r.ok();
}

PresetSource::Saved PresetSource::rename(std::uint64_t token, std::size_t index, const std::string& to,
                                         std::string& message)
{
    auto* slot = bound(token, message);
    if (slot == nullptr)
        return Saved::Failed;
    if (index >= entries_.size() || entries_[index].kind != Kind::User)
    {
        message = "Only your own presets can be renamed";
        return Saved::Failed;
    }
    auto r = library_.rename(*slot, entries_[index].name, to);
    if (! r)
    {
        message = r.error().message;
        return Saved::Failed;
    }
    return r.value() ? Saved::Done : Saved::Exists;
}
} // namespace app
